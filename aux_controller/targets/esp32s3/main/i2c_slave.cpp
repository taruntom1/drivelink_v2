#include "i2c_slave.hpp"

#include <cstring>

#include "aux_s3/exchange_start.hpp"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_private/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "hal/i2c_ll.h"
#include "soc/i2c_periph.h"

namespace aux_s3 {
namespace {

const char *const TAG = "aux_i2c";
constexpr uint32_t kEvents = I2C_INTR_SLV_RXFIFO_WM | I2C_INTR_SLV_COMPLETE | I2C_INTR_STRETCH;

} // namespace

void IRAM_ATTR I2cSlave::drainRx()
{
    uint32_t n = 0;
    i2c_ll_get_rxfifo_cnt(m_hw, &n);
    if (n == 0) {
        return;
    }
    uint8_t tmp[kFifo];
    i2c_ll_read_rxfifo(m_hw, tmp, static_cast<uint8_t>(n));
    for (uint32_t i = 0; i < n; ++i) {
        if (m_rx_n < kBufferBytes) {
            m_rx[m_rx_n++] = tmp[i];
        } else {
            m_rx_overflow.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void IRAM_ATTR I2cSlave::refillTx()
{
    uint32_t space = 0;
    i2c_ll_get_txfifo_len(m_hw, &space);
    uint32_t n = m_tx_n - m_tx_pos;
    if (n > space) {
        n = space;
    }
    if (n > 0) {
        i2c_ll_write_txfifo(m_hw, m_tx.data() + m_tx_pos, static_cast<uint8_t>(n));
        m_tx_pos += n;
    }
    if (m_tx_pos >= m_tx_n) {
        i2c_ll_disable_intr_mask(m_hw, I2C_INTR_SLV_TXFIFO_WM);
    }
}

void IRAM_ATTR I2cSlave::isr(void *arg)
{
    auto *self = static_cast<I2cSlave *>(arg);
    portENTER_CRITICAL_ISR(&self->m_lock);
    i2c_dev_t *hw = self->m_hw;
    uint32_t st = 0;
    i2c_ll_get_intr_mask(hw, &st);
    i2c_ll_clear_intr_mask(hw, st);
    const int64_t now = esp_timer_get_time();
    bool notify = false;

    if ((st & I2C_INTR_SLV_RXFIFO_WM) != 0U) {
        if (!self->m_first_seen) {
            // The first request byte: the exchange started two bytes ago.
            self->m_first_seen = true;
            self->m_addressed = true;
            self->m_t_first = now;
            i2c_ll_set_rxfifo_full_thr(hw, kFifo / 2);
        }
        self->drainRx();
    }
    if ((st & I2C_INTR_STRETCH) != 0U) {
        i2c_slave_stretch_cause_t cause;
        i2c_ll_slave_get_stretch_cause(hw, &cause);
        if (cause == I2C_SLAVE_STRETCH_CAUSE_ADDRESS_MATCH) {
            // The master reads: the request is complete, and the reply's
            // first bytes are already in the TX FIFO.
            self->drainRx();
            self->m_addressed = true;
            std::memcpy(self->m_req.data(), self->m_rx.data(), self->m_rx_n);
            self->m_req_n = self->m_rx_n;
            self->m_req_t_match = now;
            self->m_req_t_first = self->m_t_first;
            self->m_req_first_ok = self->m_first_seen;
            self->m_rx_n = 0;
            self->refillTx();
            i2c_ll_slave_clear_stretch(hw);
            self->m_req_count.fetch_add(1, std::memory_order_release);
            notify = true;
        } else if (cause == I2C_SLAVE_STRETCH_CAUSE_TX_EMPTY) {
            self->m_tx_empty.fetch_add(1, std::memory_order_relaxed);
            self->refillTx();
            i2c_ll_slave_clear_stretch(hw);
        } else if (cause == I2C_SLAVE_STRETCH_CAUSE_RX_FULL) {
            self->drainRx();
            i2c_ll_slave_clear_stretch(hw);
        } else {
            i2c_ll_slave_clear_stretch(hw);
        }
    }
    if ((st & I2C_INTR_SLV_TXFIFO_WM) != 0U) {
        self->refillTx();
    }
    if ((st & I2C_INTR_SLV_COMPLETE) != 0U) {
        self->drainRx();
        uint32_t space = 0;
        i2c_ll_get_txfifo_len(hw, &space);
        const bool touched = self->m_tx_pos != self->m_preload_n || kFifo - space != self->m_preload_n;
        if (self->m_addressed || touched || self->m_dirty) {
            // Our transfer, or a fault touched the controller: reload.
            if (!self->m_addressed) {
                self->m_touched_stops.fetch_add(1, std::memory_order_relaxed);
            }
            if (i2c_ll_slave_get_read_write_status(hw) != I2C_SLAVE_READ_BY_MASTER) {
                self->m_write_only.fetch_add(1, std::memory_order_relaxed);
            }
            self->m_addressed = false;
            self->m_dirty = false;
            self->m_stop_count.fetch_add(1, std::memory_order_release);
            notify = true;
        } else {
            self->m_other_stops.fetch_add(1, std::memory_order_relaxed);
        }
    }
    portEXIT_CRITICAL_ISR(&self->m_lock);
    if (notify) {
        self->m_wake->fromIsr();
    }
}

/// A freshly reset controller as our slave, with the staged reply preloaded.
/// Called under m_lock, the controller's interrupts masked.
void I2cSlave::configure()
{
    i2c_dev_t *hw = m_hw;
    std::memcpy(m_tx.data(), m_staging.data(), kBufferBytes);
    m_tx_n = static_cast<uint32_t>(kBufferBytes); // zeros past the reply: filler, never a stretch
    m_reply_n = m_staging_n;
    i2c_ll_enable_controller_clock(hw, true);
    i2c_ll_set_source_clk(hw, I2C_CLK_SRC_DEFAULT);
    i2c_ll_set_mode(hw, I2C_BUS_MODE_SLAVE);
    i2c_ll_enable_pins_open_drain(hw, true);
    i2c_ll_enable_arbitration(hw, false);
    i2c_ll_set_data_mode(hw, I2C_DATA_MODE_MSB_FIRST, I2C_DATA_MODE_MSB_FIRST);
    i2c_ll_enable_fifo_mode(hw, true);
    i2c_ll_set_slave_addr(hw, m_address, false);
    i2c_ll_set_tout(hw, I2C_LL_MAX_TIMEOUT);
    i2c_ll_set_txfifo_empty_thr(hw, kFifo / 2);
    i2c_ll_set_rxfifo_full_thr(hw, 1); // the first byte's timestamp
    i2c_ll_set_sda_timing(hw, 10, 10);
    i2c_ll_slave_set_stretch_protect_num(hw, I2C_LL_STRETCH_PROTECT_TIME);
    i2c_ll_slave_enable_scl_stretch(hw, true);
    i2c_ll_update(hw);
    i2c_ll_txfifo_rst(hw);
    i2c_ll_rxfifo_rst(hw);
    i2c_ll_slave_clear_stretch(hw);

    m_rx_n = 0;
    m_first_seen = false;
    m_addressed = false;
    const uint32_t n = m_tx_n < kFifo ? m_tx_n : kFifo;
    i2c_ll_write_txfifo(hw, m_tx.data(), static_cast<uint8_t>(n));
    m_tx_pos = n;
    m_preload_n = n;

    i2c_ll_clear_intr_mask(hw, I2C_LL_INTR_MASK);
    const uint32_t tx_wm = m_tx_pos < m_tx_n ? static_cast<uint32_t>(I2C_INTR_SLV_TXFIFO_WM) : 0U;
    i2c_ll_enable_intr_mask(hw, kEvents | tx_wm);
}

/// The slave's prepared reply into m_staging, zeros after it (task only).
void I2cSlave::stageReply()
{
    const drivelink::aux_common::PreparedReply reply = m_slave->preparedReply();
    const size_t n = reply.tx.size() < kBufferBytes ? reply.tx.size() : kBufferBytes;
    std::memcpy(m_staging.data(), reply.tx.data(), n);
    std::memset(m_staging.data() + n, 0, kBufferBytes - n);
    m_staging_n = static_cast<uint32_t>(n);
}

esp_err_t I2cSlave::start(drivelink::aux_common::LinkSlave &slave, Wake &wake)
{
    m_slave = &slave;
    m_wake = &wake;
    m_address = slave.nodeId();
    const int port = m_pins.port;
    if (port < 0 || port >= SOC_I2C_NUM) {
        return ESP_ERR_INVALID_ARG;
    }
    const i2c_signal_conn_t &sig = i2c_periph_signal[port];
    for (uint8_t pin : {m_pins.sda, m_pins.scl}) {
        const auto pad = static_cast<gpio_num_t>(pin);
        esp_err_t err = gpio_reset_pin(pad);
        if (err == ESP_OK) {
            err = gpio_set_level(pad, 1);
        }
        if (err == ESP_OK) {
            err = gpio_set_pull_mode(pad, GPIO_PULLUP_ONLY);
        }
        if (err == ESP_OK) {
            err = gpio_set_direction(pad, GPIO_MODE_INPUT_OUTPUT_OD);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "pad %u: %s", pin, esp_err_to_name(err));
            return err;
        }
    }
    esp_rom_gpio_connect_out_signal(m_pins.sda, sig.sda_out_sig, false, false);
    esp_rom_gpio_connect_in_signal(m_pins.sda, sig.sda_in_sig, false);
    esp_rom_gpio_connect_out_signal(m_pins.scl, sig.scl_out_sig, false, false);
    esp_rom_gpio_connect_in_signal(m_pins.scl, sig.scl_in_sig, false);

    PERIPH_RCC_ATOMIC()
    {
        i2c_ll_enable_bus_clock(port, true);
        i2c_ll_reset_register(port);
    }
    m_hw = I2C_LL_GET_HW(port);
    i2c_ll_disable_intr_mask(m_hw, I2C_LL_INTR_MASK);
    const esp_err_t err = esp_intr_alloc(sig.irq, ESP_INTR_FLAG_IRAM, isr, this, &m_intr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "interrupt: %s", esp_err_to_name(err));
        return err;
    }
    stageReply();
    portENTER_CRITICAL(&m_lock);
    configure();
    portEXIT_CRITICAL(&m_lock);
    return ESP_OK;
}

I2cSlave::~I2cSlave()
{
    // The interrupt before the controller and the pins.
    if (m_hw != nullptr) {
        portENTER_CRITICAL(&m_lock);
        i2c_ll_disable_intr_mask(m_hw, I2C_LL_INTR_MASK);
        portEXIT_CRITICAL(&m_lock);
    }
    if (m_intr != nullptr) {
        (void)esp_intr_free(m_intr);
    }
    if (m_hw != nullptr) {
        PERIPH_RCC_ATOMIC()
        {
            i2c_ll_enable_bus_clock(m_pins.port, false);
        }
        (void)gpio_reset_pin(static_cast<gpio_num_t>(m_pins.sda));
        (void)gpio_reset_pin(static_cast<gpio_num_t>(m_pins.scl));
    }
}

/// Reset the controller and preload the slave's current reply.
void I2cSlave::reload(int64_t now_us)
{
    const bool busy = i2c_ll_is_bus_busy(m_hw);
    if (busy && now_us - m_reload_since < kReleaseUs) {
        return; // wait for the bus to go idle; the next wake tries again
    }
    if (busy) {
        m_busy_timeouts.fetch_add(1, std::memory_order_relaxed);
    }
    stageReply();
    portENTER_CRITICAL(&m_lock);
    // The master read less than the whole reply (a partial read, or none):
    // what left the TX FIFO is what was written to it less what is still in it.
    const uint32_t in_fifo = m_hw->sr.txfifo_cnt;
    const uint32_t sent = m_tx_pos > in_fifo ? m_tx_pos - in_fifo : 0U;
    if (sent < m_reply_n) {
        m_leftover.fetch_add(1, std::memory_order_relaxed);
    }
    i2c_ll_disable_intr_mask(m_hw, I2C_LL_INTR_MASK);
    PERIPH_RCC_ATOMIC()
    {
        i2c_ll_reset_register(m_pins.port);
    }
    configure();
    m_dirty = busy; // reload again at the next STOP, whoever it ends
    portEXIT_CRITICAL(&m_lock);
    m_reloads.fetch_add(1, std::memory_order_relaxed);
    m_reload_due = false;
    m_awaiting_stop = false;
}

void I2cSlave::service(int64_t now_us)
{
    // The count is read with the request under the lock, so a request the
    // interrupt takes meanwhile is never handed over twice.
    portENTER_CRITICAL(&m_lock);
    const uint32_t rc = m_req_count.load(std::memory_order_relaxed);
    const bool fresh = rc != m_req_done;
    uint32_t len = 0;
    I2cStartInput in;
    if (fresh) {
        m_req_done = rc;
        len = m_req_n;
        std::memcpy(m_treq.data(), m_req.data(), len);
        in.first_byte_us = m_req_t_first;
        in.have_first_byte = m_req_first_ok;
        in.match_us = m_req_t_match;
    }
    portEXIT_CRITICAL(&m_lock);
    if (fresh) {
        m_awaiting_stop = true;
        m_request_at = now_us;
        if (len == 0) {
            m_empty_requests.fetch_add(1, std::memory_order_relaxed); // a read with no request
        } else {
            m_exchanges.fetch_add(1, std::memory_order_relaxed);
            in.request_bytes = len;
            in.clock_hz = m_pins.clock_hz;
            const I2cStart start = i2cExchangeStart(in);
            if (!start.from_first_byte) {
                m_start_fallbacks.fetch_add(1, std::memory_order_relaxed);
            }
            m_slave->onTransfer({m_treq.data(), len}, linkTime(start.start_us), true, linkTime(now_us));
        }
    }
    const uint32_t sc = m_stop_count.load(std::memory_order_acquire);
    if (sc != m_stop_done) {
        m_stop_done = sc;
        if (!m_reload_due) {
            m_reload_due = true;
            m_reload_since = now_us;
        }
    } else if (m_awaiting_stop && !m_reload_due && now_us - m_request_at > kReleaseUs) {
        // A request with no STOP: reload anyway, which also lets go of the bus.
        m_timeout_reloads.fetch_add(1, std::memory_order_relaxed);
        m_reload_due = true;
        m_reload_since = now_us;
    }
    if (m_reload_due) {
        reload(now_us);
    }
}

void I2cSlave::replyChanged(int64_t now_us)
{
    // Mid-exchange the STOP's reload takes the new reply anyway; otherwise
    // reload as soon as the bus is idle.
    if (!m_awaiting_stop && !m_reload_due) {
        m_reload_due = true;
        m_reload_since = now_us;
    }
}

} // namespace aux_s3
