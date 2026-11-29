#include "mod_flysky_receiver/module.hpp"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sdkconfig.h"

namespace mod_flysky_receiver {
namespace {

constexpr int kRxBufferBytes = 512;
constexpr UBaseType_t kEventSlots = 16;

class UartSource final : public ByteSource {
public:
    UartSource(uart_port_t port, gpio_num_t rx_pin) : m_port(port), m_rx_pin(rx_pin) {}

    ~UartSource() override
    {
        if (m_events) {
            const esp_err_t err = uart_driver_delete(m_port);
            if (err != ESP_OK) { ESP_LOGW("flysky", "UART close: %s", esp_err_to_name(err)); }
        }
        if (m_pin_configured) {
            const esp_err_t err = gpio_reset_pin(m_rx_pin);
            if (err != ESP_OK) { ESP_LOGW("flysky", "RX pin reset: %s", esp_err_to_name(err)); }
        }
    }

    esp_err_t start()
    {
        QueueHandle_t events = nullptr;
        esp_err_t err = uart_driver_install(m_port, kRxBufferBytes, 0, kEventSlots, &events, 0);
        if (err != ESP_OK) { return err; }
        m_events = events;

        uart_config_t config{};
        config.baud_rate = 115200;
        config.data_bits = UART_DATA_8_BITS;
        config.parity = UART_PARITY_DISABLE;
        config.stop_bits = UART_STOP_BITS_1;
        config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        config.source_clk = UART_SCLK_DEFAULT;
        err = uart_param_config(m_port, &config);
        if (err != ESP_OK) { return err; }

        gpio_config_t pin{};
        pin.pin_bit_mask = uint64_t{1} << m_rx_pin;
        pin.mode = GPIO_MODE_INPUT;
        pin.pull_up_en = GPIO_PULLUP_ENABLE;
        err = gpio_config(&pin);
        if (err != ESP_OK) { return err; }
        m_pin_configured = true;
        return uart_set_pin(m_port, UART_PIN_NO_CHANGE, m_rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }

    ReadResult read(std::span<uint8_t> bytes) override
    {
        bool lost = takeRxEvents();
        size_t buffered = 0;
        if (uart_get_buffered_data_len(m_port, &buffered) != ESP_OK) {
            m_discard = true;
            return {.lost = true};
        }
        lost = lost || buffered > bytes.size();
        const int count = uart_read_bytes(m_port, bytes.data(), bytes.size(), 0);
        lost = takeRxEvents() || lost || count < 0;
        if (lost || m_discard) {
            // A short zero-timeout read drains the buffered input. Resume on
            // a later tick after a drain with no further loss indications.
            m_discard = lost || static_cast<size_t>(count) == bytes.size();
            return {.lost = lost};
        }
        return {.size = static_cast<size_t>(count)};
    }

private:
    bool takeRxEvents()
    {
        const UBaseType_t pending = uxQueueMessagesWaiting(m_events);
        bool lost = false;
        for (UBaseType_t i = 0; i < pending; ++i) {
            // A full event queue may have dropped an overflow notification.
            lost = lost || uxQueueMessagesWaiting(m_events) == kEventSlots;
            uart_event_t event{};
            if (xQueueReceive(m_events, &event, 0) != pdTRUE) { break; }
            lost = lost || event.type != UART_DATA;
        }
        return lost || uxQueueMessagesWaiting(m_events) == kEventSlots;
    }

    const uart_port_t m_port;
    const gpio_num_t m_rx_pin;
    QueueHandle_t m_events = nullptr;
    bool m_pin_configured = false;
    bool m_discard = false;
};
} // namespace

std::unique_ptr<ByteSource> openByteSource(uint8_t port, uint8_t rx_pin, core_os::Err &err)
{
    if (port >= UART_NUM_MAX || port == CONFIG_UART_COMM_PORT_NUM ||
        uart_is_driver_installed(static_cast<uart_port_t>(port))) {
        err = ESP_ERR_INVALID_STATE;
        return nullptr;
    }
#ifdef CONFIG_ESP_CONSOLE_UART
    if (port == CONFIG_ESP_CONSOLE_UART_NUM) {
        err = ESP_ERR_INVALID_STATE;
        return nullptr;
    }
#endif
#ifdef CONFIG_ESP_CONSOLE_UART_CUSTOM
    // IDF uses the UART0 pins for -1. The core reserves those pins already.
    if (rx_pin == static_cast<uint8_t>(CONFIG_ESP_CONSOLE_UART_RX_GPIO) ||
        rx_pin == static_cast<uint8_t>(CONFIG_ESP_CONSOLE_UART_TX_GPIO)) {
        err = ESP_ERR_INVALID_ARG;
        return nullptr;
    }
#endif
    auto source = std::make_unique<UartSource>(static_cast<uart_port_t>(port), static_cast<gpio_num_t>(rx_pin));
    err = source->start();
    if (err != ESP_OK) { return nullptr; }
    return source;
}

} // namespace mod_flysky_receiver
