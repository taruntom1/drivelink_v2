#pragma once

/// Bounded, allocation-free pin and peripheral resource checker.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/hwcaps/board.hpp"

namespace drivelink::hwcaps {

inline constexpr size_t kMaxPinsPerInstance = 10;
inline constexpr size_t kMaxInstances = 64;
inline constexpr size_t kMaxUnitClaims = 64;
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
    InvalidUnit = 7,       ///< explicit unit or sub-unit is outside the MCU pool range
    UnitPinMismatch = 8,   ///< fixed-AF pin supports the function, just not on the requested unit
    GroupMismatch = 9,     ///< pins in a group cannot share a single peripheral unit
    ChannelConflict = 10,  ///< two claims hit the same channel of a shared timer
    UnitBusy = 11,         ///< exclusive unit already owned, or exclusive/shared mix on one timer
    PoolExhausted = 12,    ///< no free unit left in the MCU pool
    FrequencyConflict = 13,///< shared timer or LEDC timer already locked at another frequency
    TooManyClaims = 14,    ///< instance exceeds kMaxPinsPerInstance or layout exceeds kMaxUnitClaims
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
    std::span<const uint8_t> extra_reserved_pins{};
    bool enforce_unsafe_at_reset = true;
    bool check_link_pins = false;
};

/// Check a single instance on its own (bounded, allocation-free).
/// If `resolved` is non-empty and the check passes, `resolved[i]` receives the
/// resolved assignment for `req.claims[i]` (`kNoPin` claims stay default-initialized).
CheckResult checkInstance(const Board &board, const InstanceRequest &req, const CheckOptions &opts = {},
                          std::span<ResolvedPin> resolved = {}) noexcept;

/// Check a full layout in order (bounded, allocation-free). Failed instances do not
/// reserve pins or units against later instances.
/// @return number of instances that failed (`!out[i].ok()`).
size_t checkLayout(const Board &board, std::span<const InstanceRequest> instances, std::span<CheckResult> out,
                   const CheckOptions &opts = {}) noexcept;

/// True if `(tx_pin, rx_pin)` is a valid distinct UART link pair on `board`
/// (allowing `kLinkOnly` pins, refusing `kReserved`, `kInputOnly` on TX, `kUnsafeAtReset` on TX).
bool isValidUartLink(const Board &board, uint8_t tx_pin, uint8_t rx_pin) noexcept;

} // namespace drivelink::hwcaps
