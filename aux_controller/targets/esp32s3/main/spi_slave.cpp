#include "spi_slave.hpp"

#include <cstring>

#include "aux_s3/exchange_start.hpp"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace aux_s3 {
namespace {

const char *const TAG = "aux_spi";
constexpr spi_host_device_t kHost = SPI2_HOST;

} // namespace

void IRAM_ATTR SpiSlave::postTrans(spi_slave_transaction_t *trans)
{
    auto *slot = static_cast<Slot *>(trans->user);
    slot->t_done = esp_timer_get_time();
    slot->owner->m_wake->fromIsr();
}

void IRAM_ATTR SpiSlave::nssIsr(void *arg)
{
    auto *self = static_cast<SpiSlave *>(arg);
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&self->m_edge_lock);
    self->m_edges[self->m_edge_count % kEdgeRing] = now;
    ++self->m_edge_count;
    portEXIT_CRITICAL_ISR(&self->m_edge_lock);
    self->m_nss_falls.fetch_add(1, std::memory_order_relaxed);
}

esp_err_t SpiSlave::start(drivelink::aux_common::LinkSlave &slave, Wake &wake)
{
    m_slave = &slave;
    m_wake = &wake;
    for (Slot &slot : m_slots) {
        slot.owner = this;
        slot.tx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, kBufferBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        slot.rx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, kBufferBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (slot.tx == nullptr || slot.rx == nullptr) {
            freeBuffers();
            ESP_LOGE(TAG, "no DMA memory");
            return ESP_ERR_NO_MEM;
        }
    }

    spi_bus_config_t bus = {};
    bus.mosi_io_num = m_pins.mosi;
    bus.miso_io_num = m_pins.miso;
    bus.sclk_io_num = m_pins.sclk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = static_cast<int>(kBufferBytes);
    bus.flags = SPICOMMON_BUSFLAG_SLAVE;
    spi_slave_interface_config_t dev = {};
    dev.spics_io_num = m_pins.cs;
    dev.queue_size = static_cast<int>(kSlots);
    dev.mode = m_pins.mode;
    dev.post_trans_cb = postTrans;
    esp_err_t err = spi_slave_initialize(kHost, &bus, &dev, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        freeBuffers();
        ESP_LOGE(TAG, "spi_slave_initialize: %s", esp_err_to_name(err));
        return err;
    }
    m_bus_ready = true;

    // A pull-up on NSS, so a floating line starts no exchange, and the
    // exchange-start interrupt on its falling edge.
    const auto cs = static_cast<gpio_num_t>(m_pins.cs);
    err = gpio_set_pull_mode(cs, GPIO_PULLUP_ONLY);
    if (err == ESP_OK) {
        err = gpio_input_enable(cs);
    }
    if (err == ESP_OK) {
        err = gpio_set_intr_type(cs, GPIO_INTR_NEGEDGE);
    }
    if (err == ESP_OK) {
        err = gpio_isr_handler_add(cs, nssIsr, this);
    }
    if (err == ESP_OK) {
        m_edge_attached = true;
        err = gpio_intr_enable(cs);
    }
    if (err == ESP_OK && !queueReply()) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NSS interrupt or first reply: %s", esp_err_to_name(err));
    }
    return err;
}

SpiSlave::~SpiSlave()
{
    if (m_edge_attached) {
        const auto cs = static_cast<gpio_num_t>(m_pins.cs);
        (void)gpio_intr_disable(cs);
        (void)gpio_isr_handler_remove(cs);
    }
    if (m_bus_ready) {
        (void)spi_slave_free(kHost);
    }
    freeBuffers();
}

void SpiSlave::freeBuffers()
{
    for (Slot &slot : m_slots) {
        heap_caps_free(slot.tx);
        heap_caps_free(slot.rx);
        slot.tx = nullptr;
        slot.rx = nullptr;
    }
}

bool SpiSlave::queueReply()
{
    const drivelink::aux_common::PreparedReply reply = m_slave->preparedReply();
    size_t len = reply.rx_capacity;
    if (len < reply.tx.size()) {
        len = reply.tx.size();
    }
    len = drivelink::protocol::aux_link::roundUp4(len);
    if (len > kBufferBytes) {
        len = kBufferBytes;
    }
    Slot &slot = m_slots[m_next_slot % kSlots];
    ++m_next_slot;
    const size_t tx_len = reply.tx.size() < len ? reply.tx.size() : len;
    std::memcpy(slot.tx, reply.tx.data(), tx_len);
    std::memset(slot.tx + tx_len, 0, kBufferBytes - tx_len);
    std::memset(slot.rx, 0, kBufferBytes);
    slot.trans = spi_slave_transaction_t{};
    slot.trans.length = len * 8U;
    slot.trans.tx_buffer = slot.tx;
    slot.trans.rx_buffer = slot.rx;
    slot.trans.user = &slot;
    slot.t_done = 0;
    if (spi_slave_queue_trans(kHost, &slot.trans, 0) != ESP_OK) {
        m_queue_errors.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    m_reply_queued = true;
    return true;
}

bool SpiSlave::exchangeStart(int64_t end_us, int64_t &start_us)
{
    std::array<int64_t, kEdgeRing> edges;
    uint32_t count = 0;
    portENTER_CRITICAL(&m_edge_lock);
    edges = m_edges;
    count = m_edge_count;
    portEXIT_CRITICAL(&m_edge_lock);
    return latestEdgeAtOrBefore(edges, count, end_us, start_us);
}

void SpiSlave::service(int64_t now_us)
{
    spi_slave_transaction_t *done = nullptr;
    while (spi_slave_get_trans_result(kHost, &done, 0) == ESP_OK && done != nullptr) {
        auto *slot = static_cast<Slot *>(done->user);
        m_reply_queued = false;
        m_transfers.fetch_add(1, std::memory_order_relaxed);
        const size_t rx_len = done->trans_len / 8U;
        int64_t start = 0;
        const bool have_start = slot->t_done != 0 && exchangeStart(slot->t_done, start);
        if (!have_start) {
            m_no_edge.fetch_add(1, std::memory_order_relaxed);
        }
        m_slave->onTransfer({slot->rx, rx_len > kBufferBytes ? kBufferBytes : rx_len}, linkTime(start), have_start,
                            linkTime(now_us));
        (void)queueReply();
        done = nullptr;
    }
    if (!m_reply_queued) {
        (void)queueReply(); // a refused queue retries on the next wake
    }
}

void SpiSlave::replyChanged(int64_t /*now_us*/)
{
    // The queued reply can't be recalled; the next one carries the change.
    m_stale_replies.fetch_add(1, std::memory_order_relaxed);
}

} // namespace aux_s3
