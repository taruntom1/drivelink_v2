#pragma once

/// Bounded, allocation-free pin and peripheral resource checker.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/hwcaps/board.hpp"
#include "drivelink/hwcaps/pin_set.hpp"

namespace drivelink::hwcaps {

inline constexpr size_t kMaxPinsPerInstance = 10;
inline constexpr size_t kMaxInstances = 64;
inline constexpr size_t kMaxUnitClaims = 64;
inline constexpr size_t kMaxFreqClaims = 32;
inline constexpr uint8_t kNoInstance = 0xFFU;

/// One pin claim inside a module instance or system link request.
struct PinClaimRequest {
    uint8_t pin = kNoPin; ///< kNoPin: optional/unset pin, skipped
    PinFunction fn = PinFunction::None;
    uint8_t group = kNoGroup; ///< non-zero: pins with same group share one peripheral unit
    PeripheralKind peripheral = PeripheralKind::None; ///< None: infer from fn + MCU
    uint8_t unit = kNoUnit;     ///< explicit unit (D-23), or kNoUnit if unassigned / GPIO
    uint8_t sub_unit = kNoUnit; ///< secondary unit (e.g. ESP32-S3 LEDC timer, D-70)
    uint32_t frequency_hz = 0;  ///< 0: no frequency constraint
};

struct InstanceRequest {
    uint8_t caller_index = 0;
    std::span<const PinClaimRequest> claims{};
};

struct ResolvedPin {
    uint8_t pin = kNoPin;
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t unit = kNoUnit;
    uint8_t channel = kNoChannel;
    uint8_t alt_func = kNoAltFunc;
    uint8_t sub_unit = kNoUnit;
};

enum class ConflictKind : uint8_t {
    None = 0,
    NoSuchPin = 1,         ///< pin does not exist on the MCU, or board has no MCU
    PinReserved = 2,       ///< pin is reserved (or link-only / extra-reserved)
    UnsafeAtReset = 3,     ///< output function requested on an unsafe-at-reset pin
    InputOnly = 4,         ///< output function requested on an input-only pin
    PinConflict = 5,       ///< pin claimed twice within an instance or across instances
    PinFunction = 6,       ///< pin or MCU cannot serve the requested function
    InvalidUnit = 7,       ///< unit or sub-unit outside the MCU pool range, or a sub-unit the peripheral lacks
    UnitPinMismatch = 8,   ///< fixed-AF pin supports the function, just not on the requested unit
    GroupMismatch = 9,     ///< pins in a group cannot share a single peripheral unit
    ChannelConflict = 10,  ///< two claims hit the same channel of a shared timer
    UnitBusy = 11,         ///< exclusive unit already owned, or exclusive/shared mix on one timer
    PoolExhausted = 12,    ///< no free unit left in the MCU pool (only when units are picked)
    FrequencyConflict = 13,///< shared timer or LEDC timer already locked at another frequency
    TooManyClaims = 14,    ///< instance exceeds kMaxPinsPerInstance, or the layout kMaxUnitClaims / kMaxFreqClaims
    UnitRequired = 15,     ///< `require_explicit_units`: a peripheral claim without its unit or sub-unit
    CsLimit = 16,          ///< SPI unit exceeded its hardware chip-select capacity
};

struct CheckResult {
    ConflictKind conflict = ConflictKind::None;
    uint8_t claim_index = 0;
    uint8_t pin = kNoPin;
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t unit = kNoUnit;
    uint8_t conflict_with_instance = kNoInstance;

    constexpr bool ok() const noexcept { return conflict == ConflictKind::None; }
};

struct CheckOptions {
    PinSet extra_reserved_pins{}; ///< refused like `kReserved` (e.g. the active link's pins)
    bool enforce_unsafe_at_reset = true;
    bool check_link_pins = false;
    /// Refuse a peripheral claim without its unit, or a frequency-unit pool claim
    /// (LEDC) without its sub-unit, as `UnitRequired`, instead of picking one (D-87).
    bool require_explicit_units = false;
};

namespace detail {

struct UnitClaim {
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t unit = kNoUnit;
    bool exclusive = false;
    uint16_t channel_mask = 0;
    uint32_t frequency_hz = 0;
    uint8_t owner = kNoInstance;
    uint8_t cs_count = 0;
    std::array<uint8_t, 5> channel_owners{kNoInstance, kNoInstance, kNoInstance, kNoInstance, kNoInstance};
};

struct FreqClaim {
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t sub_unit = kNoUnit;
    uint32_t frequency_hz = 0;
    uint8_t owner = kNoInstance;
};

/// The committed instances' pins, units and frequency units.
struct LayoutState {
    PinSet pins{};
    std::array<uint8_t, 256> pin_owner{};
    std::array<UnitClaim, kMaxUnitClaims> units{};
    size_t unit_count = 0;
    std::array<FreqClaim, kMaxFreqClaims> freqs{};
    size_t freq_count = 0;

    LayoutState() noexcept { pin_owner.fill(kNoInstance); }

    /// Empty the state in place (no temporary on the caller's stack).
    void clear() noexcept
    {
        pins.clear();
        pin_owner.fill(kNoInstance);
        unit_count = 0;
        freq_count = 0;
    }
};

struct LocalUnitOp {
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t unit = kNoUnit;
    uint8_t group = kNoGroup;
    bool exclusive = false;
    uint8_t channel = kNoChannel;
    uint32_t frequency_hz = 0;
    bool is_cs = false;
};

struct LocalFreqOp {
    PeripheralKind peripheral = PeripheralKind::None;
    uint8_t sub_unit = kNoUnit;
    uint32_t frequency_hz = 0;
};

/// What one instance adds to the layout state.
struct LocalDelta {
    std::array<uint8_t, kMaxPinsPerInstance> pins{};
    size_t pin_count = 0;
    std::array<LocalUnitOp, kMaxPinsPerInstance> units{};
    size_t unit_count = 0;
    std::array<LocalFreqOp, kMaxPinsPerInstance> freqs{};
    size_t freq_count = 0;

    void clear() noexcept
    {
        pin_count = 0;
        unit_count = 0;
        freq_count = 0;
    }
};

} // namespace detail

/// An incremental layout check (D-88): a layout is checked one instance at a time,
/// and only the instances the caller commits reserve their pins and units. It holds
/// about 2.3 KB, so a caller on a small task stack keeps one in setup-time storage
/// and reuses it with `reset()`. Bounded and allocation-free; not thread-safe.
class LayoutChecker {
public:
    LayoutChecker() noexcept = default;
    LayoutChecker(const LayoutChecker &) = delete;
    LayoutChecker &operator=(const LayoutChecker &) = delete;

    /// Start a new layout on `board`, forgetting every committed instance.
    void reset(const Board &board, const CheckOptions &opts = {}) noexcept;

    /// Check `req` against the committed instances. If `resolved` is non-empty and
    /// the check passes, `resolved[i]` receives the assignment for `req.claims[i]`
    /// (`kNoPin` claims stay default-initialized). A passing check stays pending
    /// until `commit()`; the next `check()` or `reset()` drops it.
    CheckResult check(const InstanceRequest &req, std::span<ResolvedPin> resolved = {}) noexcept;

    /// Reserve the pending instance's pins and units under its `caller_index`.
    /// No-op when the last check failed or was already committed.
    void commit() noexcept;

private:
    const Board *m_board = nullptr;
    CheckOptions m_opts{};
    detail::LayoutState m_state{};
    detail::LocalDelta m_delta{};
    uint8_t m_pending_owner = kNoInstance;
    bool m_pending = false;
};

/// Check a single instance on its own (bounded, allocation-free; a layout state on the stack).
/// If `resolved` is non-empty and the check passes, `resolved[i]` receives the
/// resolved assignment for `req.claims[i]` (`kNoPin` claims stay default-initialized).
CheckResult checkInstance(const Board &board, const InstanceRequest &req, const CheckOptions &opts = {},
                          std::span<ResolvedPin> resolved = {}) noexcept;

/// Check a full layout in order with a `LayoutChecker` on the stack. Failed instances
/// do not reserve pins or units against later instances.
/// @return number of instances that failed (`!out[i].ok()`).
size_t checkLayout(const Board &board, std::span<const InstanceRequest> instances, std::span<CheckResult> out,
                   const CheckOptions &opts = {}) noexcept;

/// True if `(tx_pin, rx_pin)` is a valid distinct UART link pair on `board`
/// (allowing `kLinkOnly` pins, refusing `kReserved`, `kInputOnly` on TX, `kUnsafeAtReset` on TX).
bool isValidUartLink(const Board &board, uint8_t tx_pin, uint8_t rx_pin) noexcept;

} // namespace drivelink::hwcaps
