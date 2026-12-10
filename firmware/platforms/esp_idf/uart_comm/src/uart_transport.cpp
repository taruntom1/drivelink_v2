#include "uart_transport.hpp"

#include <algorithm>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

namespace uart_comm {
namespace {

namespace link = drivelink::link;
const char* const TAG = "uart_comm";

class UartTransport final : public link::ByteTransport {
public:
    explicit UartTransport(uart_port_t port) : m_port(port) {}
    ~UartTransport() override
    {
        if (m_events != nullptr) {
            (void)uart_driver_delete(m_port);
        }
    }

    bool open(const UartCommConfig& config)
    {
        if (config.tx_pin < 0 || config.rx_pin < 0 || config.baud_rate <= 0) {
            ESP_LOGE(TAG, "No pins or rate for UART port %d (tx=%d rx=%d baud=%d)",
                     m_port, config.tx_pin, config.rx_pin, config.baud_rate);
            return false;
        }
        uart_config_t settings{};
        settings.baud_rate = config.baud_rate;
        settings.data_bits = UART_DATA_8_BITS;
        settings.parity = UART_PARITY_DISABLE;
        settings.stop_bits = UART_STOP_BITS_1;
        settings.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        settings.source_clk = UART_SCLK_DEFAULT;

        auto result = uart_param_config(m_port, &settings);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "Failed to configure UART port %d: %s", m_port, esp_err_to_name(result));
            return false;
        }
        result = uart_set_pin(m_port, config.tx_pin, config.rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set UART pins tx=%d rx=%d: %s", config.tx_pin, config.rx_pin,
                     esp_err_to_name(result));
            return false;
        }
        result = uart_driver_install(m_port, CONFIG_UART_COMM_RX_BUF_SIZE, CONFIG_UART_COMM_TX_BUF_SIZE,
                                     CONFIG_UART_COMM_EVENT_QUEUE_SIZE, &m_events, 0);
        if (result != ESP_OK) {
            ESP_LOGE(TAG, "Failed to install UART driver on port %d: %s", m_port, esp_err_to_name(result));
            return false;
        }
        result = uart_set_rx_timeout(m_port, CONFIG_UART_COMM_RX_TIMEOUT_SYMBOLS);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "Failed to set RX timeout on port %d: %s", m_port, esp_err_to_name(result));
        }
        return true;
    }

    link::ReceiveEvent waitForReceive(uint32_t timeout_ms) override
    {
        uart_event_t event{};
        if (xQueueReceive(m_events, &event, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
            return link::ReceiveEvent::Wake;
        }
        // Even after driver errors, buffered bytes may contain a valid frame.
        switch (event.type) {
        case UART_FIFO_OVF:
            ESP_LOGW("uart_parser", "UART FIFO overflow on port %d", m_port);
            return link::ReceiveEvent::Overflow;
        case UART_BUFFER_FULL:
            ESP_LOGW("uart_parser", "UART ring buffer full on port %d", m_port);
            return link::ReceiveEvent::Overflow;
        case UART_FRAME_ERR:
            ESP_LOGW("uart_parser", "UART frame error on port %d", m_port);
            return link::ReceiveEvent::LineError;
        case UART_PARITY_ERR:
            ESP_LOGW("uart_parser", "UART parity error on port %d", m_port);
            return link::ReceiveEvent::LineError;
        default:
            return link::ReceiveEvent::Wake;
        }
    }

    size_t read(std::span<uint8_t> bytes) override
    {
        size_t buffered = 0;
        if (uart_get_buffered_data_len(m_port, &buffered) != ESP_OK || buffered == 0) {
            return 0;
        }
        const int received = uart_read_bytes(m_port, bytes.data(), std::min(buffered, bytes.size()), 0);
        return received > 0 ? static_cast<size_t>(received) : 0;
    }

    bool write(std::span<const uint8_t> bytes) override
    {
        return uart_write_bytes(m_port, bytes.data(), bytes.size()) == static_cast<int>(bytes.size());
    }

    link::Result drain(uint32_t timeout_ms) override
    {
        const esp_err_t result = uart_wait_tx_done(m_port, pdMS_TO_TICKS(timeout_ms));
        if (result == ESP_OK) {
            return link::Result::Ok;
        }
        return result == ESP_ERR_TIMEOUT ? link::Result::Timeout : link::Result::Io;
    }

private:
    const uart_port_t m_port;
    QueueHandle_t m_events = nullptr;
};

} // namespace

std::unique_ptr<drivelink::link::Link> openLink(const UartCommConfig& config)
{
    auto transport = std::make_unique<UartTransport>(static_cast<uart_port_t>(config.port_num));
    if (!transport->open(config)) {
        return nullptr;
    }
    const link::Config settings{
        CONFIG_UART_COMM_MAX_PAYLOAD, CONFIG_UART_COMM_CMD_QUEUE_DEPTH, CONFIG_UART_COMM_RX_QUEUE_DEPTH,
        {"uart_rx", CONFIG_UART_COMM_RX_TASK_STACK, CONFIG_UART_COMM_RX_TASK_PRIO},
        {"uart_tx", CONFIG_UART_COMM_TX_TASK_STACK, CONFIG_UART_COMM_TX_TASK_PRIO},
    };
    auto result = std::make_unique<link::Link>(std::move(transport), settings);
    if (!result->isValid()) {
        return nullptr;
    }
    ESP_LOGI(TAG, "Initialized on UART%d tx=%d rx=%d baud=%d",
             config.port_num, config.tx_pin, config.rx_pin, config.baud_rate);
    return result;
}

} // namespace uart_comm
