#pragma once

/// Fake SPI / I2C bus connecting a master (conformance test driver in Phase 4b,
/// DriveLink's fake bus.spi / bus.i2c in Phase 5) to one or more aux_common
/// LinkSlave instances.
///
/// Models real transport rules from design §5.4 and §5.7:
/// - Replies are captured BEFORE delivering the request (prepared ahead).
/// - **SPI:** full-duplex, clocks `master_tx.size()` bytes; MISO clocks the
///   reply storage up to `prep.rx_capacity` (as a driver that DMAs from it
///   would; LinkSlave keeps it zero past `prep.tx.size()`), then zeros; slave
///   RX is capped at `prep.rx_capacity`. An unattached node_id clocks all
///   zeros.
/// - **I2C:** write-then-read; slave RX is capped at `prep.rx_capacity`; an
///   unattached node_id returns `BusStatus::Nack` without disturbing other
///   slaves on the bus; bytes read past `prep.tx.size()` are `0xFF` filler (a
///   real slave must send filler rather than stretch SCL); a `PartialRead`
///   returns only `byte_index` bytes while the slave still resets its next
///   reply to byte 0 on STOP. A write with `master_rx_len == 0` is a
///   write-only (aborted) exchange: the slave still handles the request.
/// - Not modelled: SCL stretching, DMA alignment, and the slave being late to
///   reload its reply (the reply is always ready).
/// - Supports one-shot (`injectNext`) and persistent (`setPersistentFault`)
///   fault injection, plus a simulated microsecond clock (`advance`,
///   `pollSlaves`).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include "drivelink/aux_common/link_slave.hpp"
#include "drivelink/aux_common/time.hpp"
#include "drivelink/protocol/aux_link/session.hpp"

namespace aux_test {

using namespace drivelink::aux_common;
namespace link = drivelink::protocol::aux_link;

enum class BusStatus : uint8_t {
    Ok = 0,
    Nack,     ///< I2C: no slave acknowledged this address (or injected NACK)
    BusStuck, ///< I2C: SDA or SCL held low
};

struct TransferResult {
    BusStatus status = BusStatus::Ok;
    std::vector<uint8_t> rx;
    TimeUs exchange_start = 0;
};

struct BusFault {
    enum class Kind : uint8_t {
        None = 0,
        CorruptRequestByte, ///< XOR `byte_index` (kLastByte = last byte) of request
        CorruptReplyByte,   ///< XOR `byte_index` (kLastByte = last byte) of reply
        DropRequest,        ///< slave receives all zeros (MOSI / SDA cut; reply still read)
        DropReply,          ///< master receives 0x00 (SPI) or 0xFF (I2C); slave still receives request
        DropBoth,           ///< transfer never reaches slave; master sees zeros (SPI) or Nack (I2C)
        TruncateRequest,    ///< slave receives at most `byte_index` bytes
        PartialRead,        ///< I2C: master receives only `byte_index` bytes (slave resets on STOP)
        Nack,               ///< I2C: address NACK; slave untouched
        StuckBus,           ///< I2C: returns BusStuck; no slave touched
        NoExchangeStart,    ///< slave receives have_start = false
    };

    static constexpr size_t kLastByte = ~size_t{0};
    static constexpr uint8_t kAnyNode = 0xFF;

    Kind kind = Kind::None;
    size_t byte_index = kLastByte;
    uint8_t xor_mask = 0xFF;
    uint8_t target_node = kAnyNode;
};

class FakeBus {
public:
    explicit FakeBus(link::Transport transport, TimeUs start_time = 1000);

    link::Transport transport() const { return m_transport; }

    /// Attach an initialized LinkSlave whose board transport matches this bus
    /// and whose node_id is not already attached.
    bool attach(LinkSlave &slave);
    bool detach(uint8_t node_id);
    void clear();

    /// Bus clock (microseconds).
    TimeUs now() const { return m_clock; }
    void setClock(TimeUs t) { m_clock = t; }
    void advance(uint32_t us) { m_clock += us; }

    /// Poll every attached slave at the current clock; returns how many had
    /// their prepared reply updated (watchdog trip).
    size_t pollSlaves();

    /// Advance the clock by `total_us` in increments of `step_us`, polling all
    /// slaves at each step.
    void advanceAndPoll(uint32_t total_us, uint32_t step_us = 1000);

    /// Delay between exchange start and slave processing / encoder sampling.
    void setProcDelayUs(uint32_t us) { m_proc_delay_us = us; }
    uint32_t procDelayUs() const { return m_proc_delay_us; }

    /// Queue a one-shot fault applied to the next matching transfer.
    void injectNext(const BusFault &fault) { m_oneshot.push_back(fault); }
    void clearOneShots() { m_oneshot.clear(); }

    /// Set or clear a persistent fault (applied until cleared).
    void setPersistentFault(const BusFault &fault) { m_persistent = fault; }
    void clearPersistentFault() { m_persistent = BusFault{}; }

    /// Execute one bus transfer to `node_id`. On SPI, `master_rx_len == 0`
    /// defaults to `master_tx.size()`.
    TransferResult transfer(uint8_t node_id, std::span<const uint8_t> master_tx, size_t master_rx_len = 0);

    uint32_t transferCount() const { return m_transfers; }

private:
    LinkSlave *findSlave(uint8_t node_id);
    BusFault takeFault(uint8_t node_id);

    link::Transport m_transport;
    TimeUs m_clock;
    uint32_t m_proc_delay_us = 50;
    std::vector<LinkSlave *> m_slaves;
    std::deque<BusFault> m_oneshot;
    BusFault m_persistent;
    uint32_t m_transfers = 0;
};

} // namespace aux_test
