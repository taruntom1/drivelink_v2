#pragma once

// The S3 aux's SPI slave (design §5.7, §5.6) on SPI2 with DMA, through
// ESP-IDF's spi_slave driver.
//
// - One transaction is queued at a time: the slave's prepared reply, copied
//   into a DMA buffer and zero-filled up to PreparedReply::rx_capacity, with
//   the same capacity for RX. So a packed transfer the aux didn't expect,
//   and the longer layout after START, are received whole; a master that
//   clocks less ends the transfer early (CS rises).
// - The exchange start is NSS falling: a GPIO interrupt on CS logs every
//   edge in a ring; the exchange that ended at the post-transaction callback
//   started at the latest edge at or before it (aux_s3/exchange_start.hpp).
// - After a transfer the link task hands the RX bytes to LinkSlave and
//   queues the next reply. The master must not clock the next exchange
//   before that (about 18 µs after CS rises plus the reply build, design
//   §5.7); an exchange with no reply queued reads zeros and is a lost cycle.
// - A reply LinkSlave rebuilds between exchanges (the watchdog latch) can't
//   replace the one already queued: the queued reply goes out once more and
//   the next one carries the change. Counted in `stale_replies`.

#include <array>
#include <atomic>
#include <cstdint>

#include "aux_s3/s3_board.hpp"
#include "driver/spi_slave.h"
#include "freertos/FreeRTOS.h"
#include "transport.hpp"

namespace aux_s3 {

class SpiSlave final : public Transport {
public:
    explicit SpiSlave(const SpiPins &pins) : m_pins(pins) {}
    ~SpiSlave() override;

    esp_err_t start(drivelink::aux_common::LinkSlave &slave, Wake &wake) override;
    void service(int64_t now_us) override;
    void replyChanged(int64_t now_us) override;
    std::span<const NamedCounter> counters() const override { return m_named; }

private:
    static constexpr size_t kBufferBytes = drivelink::aux_common::kMaxTransferBytes;
    static constexpr size_t kSlots = 2;
    static constexpr uint32_t kEdgeRing = 16;

    struct Slot {
        spi_slave_transaction_t trans{};
        uint8_t *tx = nullptr;
        uint8_t *rx = nullptr;
        volatile int64_t t_done = 0;
        SpiSlave *owner = nullptr;
    };

    static void postTrans(spi_slave_transaction_t *trans);
    static void nssIsr(void *arg);

    bool queueReply();
    void freeBuffers();
    bool exchangeStart(int64_t end_us, int64_t &start_us);

    SpiPins m_pins;
    drivelink::aux_common::LinkSlave *m_slave = nullptr;
    Wake *m_wake = nullptr;
    std::array<Slot, kSlots> m_slots{};
    uint32_t m_next_slot = 0;
    bool m_bus_ready = false;
    bool m_reply_queued = false;
    bool m_edge_attached = false;

    // NSS edges, written by the GPIO ISR (on core 0, where app_main installed
    // the GPIO interrupt service) under m_edge_lock.
    portMUX_TYPE m_edge_lock = portMUX_INITIALIZER_UNLOCKED;
    std::array<int64_t, kEdgeRing> m_edges{};
    uint32_t m_edge_count = 0;

    std::atomic<uint32_t> m_transfers{0};
    std::atomic<uint32_t> m_no_edge{0};
    std::atomic<uint32_t> m_queue_errors{0};
    std::atomic<uint32_t> m_stale_replies{0};
    std::atomic<uint32_t> m_nss_falls{0};
    std::array<NamedCounter, 5> m_named{{
        {"transfers", &m_transfers},
        {"nss_falls", &m_nss_falls},
        {"no_edge", &m_no_edge},
        {"queue_err", &m_queue_errors},
        {"stale_reply", &m_stale_replies},
    }};
};

} // namespace aux_s3
