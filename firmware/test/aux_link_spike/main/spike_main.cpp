// Aux link transport spike (Phase 2 of plans/aux_controller/): a console on
// UART0 that runs one SPI or I2C test at a time as master (DriveLink side) or
// slave (aux side). One command per line; every answer is one JSON line.
// Commands and wiring: README.md.

#include <cstdio>
#include <cstring>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "args.hpp"
#include "tests.hpp"

namespace spike {

void printError(const char *what, const char *detail)
{
    printf("{\"error\":\"%s\",\"detail\":\"%s\"}\n", what, detail);
}

namespace {

void printReady()
{
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    const esp_app_desc_t *desc = esp_app_get_description();
    printf("{\"ready\":1,\"app\":\"%s\",\"version\":\"%s\",\"mac\":\"%02x%02x%02x%02x%02x%02x\",\"spi_slave\":%d,"
           "\"i2c_slave\":%d}\n",
           desc->project_name, desc->version, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
           spiSlaveRunning() ? 1 : 0, i2cSlaveRunning() ? 1 : 0);
}

bool testPin(uint32_t pin)
{
    // Only the bench wiring's pins: never a strap, flash, PSRAM or USB pin.
    return pin == 4 || pin == 5 || pin == 8 || pin == 9 || pin == 10 || pin == 11 || pin == 12 || pin == 13 ||
           pin == 14;
}

/// `pin mode=out|up|down|off pin=N [level=0|1]`: drive a wiring pin or read
/// it with a pull, to check the jumpers between the boards.
void pinCommand(const Args &args)
{
    const uint32_t pin = args.u32("pin", 99);
    const char *mode = args.str("mode", "up");
    if (!testPin(pin) || spiSlaveRunning() || i2cSlaveRunning()) {
        printError("pin", "not a wiring pin, or a test is running");
        return;
    }
    const auto g = static_cast<gpio_num_t>(pin);
    gpio_reset_pin(g);
    if (strcmp(mode, "out") == 0) {
        gpio_set_direction(g, GPIO_MODE_INPUT_OUTPUT);
        gpio_set_level(g, args.u32("level", 0));
    } else if (strcmp(mode, "up") == 0) {
        gpio_set_direction(g, GPIO_MODE_INPUT);
        gpio_set_pull_mode(g, GPIO_PULLUP_ONLY);
    } else if (strcmp(mode, "down") == 0) {
        gpio_set_direction(g, GPIO_MODE_INPUT);
        gpio_set_pull_mode(g, GPIO_PULLDOWN_ONLY);
    } else if (strcmp(mode, "off") != 0) {
        printError("pin", "mode is out, up, down or off");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    printf("{\"pin\":%u,\"mode\":\"%s\",\"level\":%d}\n", static_cast<unsigned>(pin), mode, gpio_get_level(g));
    if (strcmp(mode, "off") == 0) {
        gpio_reset_pin(g);
    }
}

void dispatch(char *line)
{
    Args args;
    if (!args.parse(line)) {
        printError("args", "malformed or too many");
        return;
    }
    const char *cmd = args.cmd();
    if (cmd[0] == '\0') {
        return;
    }
    if (strcmp(cmd, "ping") == 0) {
        printReady();
    } else if (strcmp(cmd, "pin") == 0) {
        pinCommand(args);
    } else if (strcmp(cmd, "spi_master") == 0) {
        runSpiMaster(args);
    } else if (strcmp(cmd, "spi_slave") == 0) {
        startSpiSlave(args);
    } else if (strcmp(cmd, "i2c_master") == 0) {
        runI2cMaster(args);
    } else if (strcmp(cmd, "i2c_slave") == 0) {
        startI2cSlave(args);
    } else if (strcmp(cmd, "i2c_hold") == 0) {
        holdI2cLine(args);
    } else if (strcmp(cmd, "reboot") == 0) {
        // A clean start for the next test: no driver, pin or ISR state left.
        printf("{\"rebooting\":1}\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
    } else if (strcmp(cmd, "stop") == 0) {
        if (spiSlaveRunning()) {
            stopSpiSlave();
        } else if (i2cSlaveRunning()) {
            stopI2cSlave();
        } else {
            printError("stop", "nothing running");
        }
    } else {
        printError("unknown command", cmd);
    }
}

} // namespace
} // namespace spike

extern "C" void app_main(void)
{
    // A spike image may land in an OTA slot of a board with rollback on.
    esp_ota_mark_app_valid_cancel_rollback();

    // The console is UART0 (the CH343 port, 115200); read it through the driver so
    // fgets blocks instead of polling.
    fflush(stdout);
    const esp_err_t err = uart_driver_install(UART_NUM_0, 512, 0, 0, nullptr, 0);
    if (err != ESP_OK) {
        printf("{\"error\":\"uart_driver_install\",\"detail\":\"%s\"}\n", esp_err_to_name(err));
        return;
    }
    uart_vfs_dev_use_driver(UART_NUM_0);
    setvbuf(stdin, nullptr, _IONBF, 0);
    gpio_install_isr_service(ESP_INTR_FLAG_IRAM);

    spike::printReady();
    static char line[256];
    while (true) {
        if (fgets(line, sizeof(line), stdin) == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        spike::dispatch(line);
        fflush(stdout);
    }
}
