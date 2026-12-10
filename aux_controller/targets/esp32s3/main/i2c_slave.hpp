#pragma once

// The S3 aux's I2C slave (design §5.7): register level, grown from the
// Phase 2 spike's i2c_ll_slave.cpp. The IDF slave driver v2 can't recover
// from a partial read on the S3 (its TX path stays a byte behind until the
// controller is reset), so this driver owns the controller: its own IRAM
// interrupt, the reply preloaded into the TX FIFO, and a peripheral reset
// and reconfigure after every STOP of a transfer that touched it.
//
// One exchange: the master writes the request, repeats START and reads the
// reply. The read-address match stretches SCL; the interrupt takes the
// request from the RX FIFO, tops up the TX FIFO and releases SCL. The link
// task hands the request to LinkSlave (which builds the next reply); at the
// STOP it resets the controller and preloads that reply.
//
// - **Touched:** the S3 raises transfer-complete for every STOP on the bus.
//   The reset follows a STOP only if the controller was touched since the
//   last reload: addressed (a request byte or our read-address match), a
//   byte gone from the preloaded TX FIFO (a bus clear can clock one out
//   unaddressed), or the last reload met a busy bus. Other STOPs are
//   counted and ignored, so a healthy slave never resets in front of the
//   next aux's exchange on a shared bus.
// - **Reply length:** past the reply the TX FIFO is fed zeros up to 192
//   bytes, so a master reading more gets filler, never a stretched SCL.
// - **Exchange start:** the first request byte (the RX FIFO watermark at one
//   byte) minus two byte times, checked against the read-address match;
//   otherwise the match minus the request's bit time
//   (aux_s3/exchange_start.hpp). Counted in `start_fallback`.
// - **Releasing the bus:** the reload waits for the bus to go idle without
//   blocking the link task; if it stays busy 20 ms (a line held low), or a
//   request sees no STOP for 20 ms, the controller is reset anyway, which
//   lets go of SDA and SCL, and the next STOP reloads again.
// - **Concurrency:** the interrupt is allocated on the link task's core
//   (start() runs there); their shared state is under one spinlock, and the
//   task reads the request count with the request under it. No logging and
//   no flash code in the interrupt.
// - `leftover` counts reloads whose reply the master didn't read whole (a
//   partial read, or none: an aborted exchange).

#include <array>
#include <atomic>
#include <cstdint>

#include "aux_s3/s3_board.hpp"
#include "esp_intr_alloc.h"
#include "freertos/FreeRTOS.h"
#include "hal/i2c_types.h"
#include "soc/i2c_struct.h"
#include "soc/soc_caps.h"
#include "transport.hpp"

namespace aux_s3 {

class I2cSlave final : public Transport {
public:
    static constexpr size_t kBufferBytes = 192;

    explicit I2cSlave(const I2cPins &pins) : m_pins(pins) {}
    ~I2cSlave() override;

    esp_err_t start(drivelink::aux_common::LinkSlave &slave, Wake &wake) override;
    void service(int64_t now_us) override;
    void replyChanged(int64_t now_us) override;
    std::span<const NamedCounter> counters() const override { return m_named; }

private:
    static constexpr uint32_t kFifo = SOC_I2C_FIFO_LEN;
    static constexpr int64_t kReleaseUs = 20000;

    static void isr(void *arg);
    void drainRx();
    void refillTx();
    void configure();
    void stageReply();
    void reload(int64_t now_us);

    I2cPins m_pins;
    drivelink::aux_common::LinkSlave *m_slave = nullptr;
    Wake *m_wake = nullptr;
    i2c_dev_t *m_hw = nullptr;
    intr_handle_t m_intr = nullptr;
    uint16_t m_address = 0;

    portMUX_TYPE m_lock = portMUX_INITIALIZER_UNLOCKED;

    // Interrupt state, under m_lock.
    bool m_addressed = false;   // a request byte or our read-address match since the last reload
    bool m_dirty = false;       // the last reload met a busy bus
    uint32_t m_preload_n = 0;   // bytes put in the TX FIFO at the reload
    std::array<uint8_t, kBufferBytes> m_rx{};
    uint32_t m_rx_n = 0;
    bool m_first_seen = false;
    int64_t m_t_first = 0;
    std::array<uint8_t, kBufferBytes> m_tx{};
    uint32_t m_tx_n = 0;
    uint32_t m_tx_pos = 0;
    uint32_t m_reply_n = 0; // the preloaded reply's own length (m_tx_n adds filler)

    // Interrupt to task: the request taken at the read-address match.
    std::array<uint8_t, kBufferBytes> m_req{};
    uint32_t m_req_n = 0;
    int64_t m_req_t_match = 0;
    int64_t m_req_t_first = 0;
    bool m_req_first_ok = false;
    std::atomic<uint32_t> m_req_count{0};
    std::atomic<uint32_t> m_stop_count{0};

    // Task only.
    uint32_t m_req_done = 0;
    uint32_t m_stop_done = 0;
    std::array<uint8_t, kBufferBytes> m_treq{};
    std::array<uint8_t, kBufferBytes> m_staging{};
    uint32_t m_staging_n = 0;
    bool m_awaiting_stop = false; // a request taken, its STOP not seen yet
    int64_t m_request_at = 0;
    bool m_reload_due = false;
    int64_t m_reload_since = 0;

    std::atomic<uint32_t> m_exchanges{0};
    std::atomic<uint32_t> m_empty_requests{0};
    std::atomic<uint32_t> m_start_fallbacks{0};
    std::atomic<uint32_t> m_reloads{0};
    std::atomic<uint32_t> m_timeout_reloads{0};
    std::atomic<uint32_t> m_busy_timeouts{0};
    std::atomic<uint32_t> m_leftover{0};
    std::atomic<uint32_t> m_write_only{0};
    std::atomic<uint32_t> m_other_stops{0};
    std::atomic<uint32_t> m_touched_stops{0};
    std::atomic<uint32_t> m_tx_empty{0};
    std::atomic<uint32_t> m_rx_overflow{0};
    std::array<NamedCounter, 12> m_named{{
        {"exchanges", &m_exchanges},
        {"empty_req", &m_empty_requests},
        {"start_fallback", &m_start_fallbacks},
        {"reloads", &m_reloads},
        {"timeout_reloads", &m_timeout_reloads},
        {"busy_timeouts", &m_busy_timeouts},
        {"leftover", &m_leftover},
        {"write_only", &m_write_only},
        {"other_stops", &m_other_stops},
        {"touched_stops", &m_touched_stops},
        {"tx_empty", &m_tx_empty},
        {"rx_overflow", &m_rx_overflow},
    }};
};

} // namespace aux_s3
