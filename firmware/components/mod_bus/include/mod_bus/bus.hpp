#pragma once

/// The bus API (aux controller design §4.3, §4.8): what a node such as
/// `link.aux` needs from the bus instance its `bus` ref names. Every bus type
/// (`bus.sim`, `bus.spi`, `bus.i2c`) implements it its own way and hands
/// it out through `Instance::queryInterface(kBusInterface)`.
///
/// An exchange writes `tx` to one node and reads `rx_len` bytes back: on SPI
/// in the same full-duplex transaction (`rx_len` equals the bytes clocked),
/// on I2C a write, a repeated start and a read. One exchange per node at a
/// time: `start()` it at the end of a tick, `poll()` it at the start of the
/// next one.
///
/// Rules:
/// - `attach` and `detach` run at start only; `start` and
///   `poll` only in the loop of the bus and its nodes (refs share a loop).
///   They follow that loop's rules: on a real-time loop neither blocks or
///   allocates; a bus on a non-real-time loop may block in `start` for a
///   bounded time (I2C), so the result is ready at the next `poll`.
/// - A queued bus copies `tx` before returning. A result's `rx` stays valid
///   until that node's next `start`.
/// - Times are `core_os::nowUs()` microseconds.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/protocol/aux_link/transfer.hpp"

#ifndef ESP_PLATFORM
namespace drivelink::hwcaps {
struct Board;
}
#endif

namespace mod_bus {

/// `Instance::queryInterface` id of `Bus`. A local API contract, not a wire value.
inline constexpr uint32_t kBusInterface = 0x42555301;

/// How the bus carries the aux link's frames (docs/protocol/aux-link.md
/// "Exchanges"). The values are the aux link's `Transport`.
enum class Framing : uint8_t {
    Spi = 1, ///< padded to L, both directions in one transaction
    I2c = 2, ///< concatenated, a write then a read
};

constexpr drivelink::protocol::aux_link::Transport transportOf(Framing framing)
{
    return static_cast<drivelink::protocol::aux_link::Transport>(framing);
}

/// The longest exchange either way.
inline constexpr size_t kMaxExchangeBytes = drivelink::protocol::aux_link::kMaxTransferBytes;

enum class ExchangeStatus : uint8_t {
    Idle,    ///< nothing started since attach
    Pending, ///< started, not finished yet
    Done,    ///< finished: `rx` holds the bytes read
    Failed,  ///< the bus failed it (no acknowledge, timeout, driver error); `rx` is empty
};

/// The node's last exchange.
struct Exchange {
    ExchangeStatus status = ExchangeStatus::Idle;
    std::span<const uint8_t> rx;
    /// When the bus started it on the wire (SPI: the CS edge; I2C: the call
    /// plus the address phase), if the bus knows (`have_start`).
    int64_t start_us = 0;
    bool have_start = false;
};

class Bus {
public:
    Bus() = default;
    Bus(const Bus &) = delete;
    Bus &operator=(const Bus &) = delete;

    virtual Framing framing() const = 0;

#ifndef ESP_PLATFORM
    /// Capability table for a synthetic aux on a native simulated bus.
    virtual const drivelink::hwcaps::Board *simulatedBoard() const { return nullptr; }
#endif

    /// Claim `node_id` on this bus. False if the bus cannot reach that id
    /// (out of its range) or another node holds it. Start only.
    virtual bool attach(uint8_t node_id) = 0;
    /// Release a node attach() claimed, when the node's own start fails
    /// after it. Start only: a node never calls its bus while it is
    /// destroyed (the core destroys instances in layout order).
    virtual void detach(uint8_t node_id) = 0;

    /// Start one exchange with an attached node. False (nothing started) if
    /// the node is not attached, its previous exchange is still pending,
    /// `tx` is empty, either length is over kMaxExchangeBytes, or the bus
    /// cannot start it now.
    virtual bool start(uint8_t node_id, std::span<const uint8_t> tx, size_t rx_len) = 0;

    /// The node's last exchange. It does not consume the result: it stays
    /// until the next start(). A node polls a `Pending` exchange again at
    /// its next tick and starts no new one until it ends, so a bus may
    /// retire a finished transaction in poll() as well as in start().
    virtual Exchange poll(uint8_t node_id) = 0;

    /// The estimated time of one exchange of `tx_bytes` written and
    /// `rx_bytes` read, in µs, from the bus's clock and fixed overheads
    /// (design §4.8).
    virtual uint32_t exchangeTimeUs(size_t tx_bytes, size_t rx_bytes) const = 0;

    /// Reserve the node's worst packed exchange in the hardware bus budget.
    /// Called during setup and by the owning loop.
    virtual void setBudget(uint8_t, size_t, size_t) {}

    /// The link checked a completed cyclic frame (independent of session
    /// sequence). Hardware I2C can use this to diagnose a failed recovery.
    /// No report for a transport failure or an ignored layout-switch reply.
    virtual void checkedReply(uint8_t, bool) {}

protected:
    ~Bus() = default;
};

} // namespace mod_bus
