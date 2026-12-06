#pragma once

/// Session messages (docs/protocol/aux-link.md): the bodies of the mailbox
/// messages. DriveLink sends every request and the aux answers each with one
/// response whose id is the request's id with bit 7 set; the aux never sends
/// a message on its own. Bodies are little-endian and decoded at their exact
/// length.

#include <array>
#include <cstddef>
#include <cstdint>

#include "drivelink/protocol/aux_link/channels.hpp"
#include "drivelink/protocol/aux_link/mailbox.hpp"

namespace drivelink::protocol::aux_link {

/// Message ids. Requests are 0x01..0x7E; a response is its request | 0x80.
namespace msg {
inline constexpr uint8_t kHelloRequest = 0x01;
inline constexpr uint8_t kConfigureRequest = 0x02;
inline constexpr uint8_t kStartRequest = 0x03;
inline constexpr uint8_t kCountersRequest = 0x04;
inline constexpr uint8_t kSetClosedLoopParamsRequest = 0x05;
inline constexpr uint8_t kResetIntegratorsRequest = 0x06;
inline constexpr uint8_t kResponseBit = 0x80;
inline constexpr uint8_t kHelloResponse = kHelloRequest | kResponseBit;
inline constexpr uint8_t kConfigureResponse = kConfigureRequest | kResponseBit;
inline constexpr uint8_t kStartResponse = kStartRequest | kResponseBit;
inline constexpr uint8_t kCountersResponse = kCountersRequest | kResponseBit;
inline constexpr uint8_t kSetClosedLoopParamsResponse = kSetClosedLoopParamsRequest | kResponseBit;
inline constexpr uint8_t kResetIntegratorsResponse = kResetIntegratorsRequest | kResponseBit;
/// The answer to a request id the aux does not know. Body: that id.
inline constexpr uint8_t kUnsupported = 0xFF;
/// The answer to a known request it refuses. Body: the id and a RejectReason.
inline constexpr uint8_t kRejected = 0xFE;

constexpr bool isRequest(uint8_t id) { return id >= 0x01U && id <= 0x7EU; }
constexpr uint8_t responseTo(uint8_t request) { return static_cast<uint8_t>(request | kResponseBit); }
} // namespace msg

/// A request fails when its response has not come after this many mailbox
/// exchanges with no progress in either direction (no fragment accepted or
/// acked); DriveLink then sends it again.
inline constexpr uint32_t kRequestStallExchanges = 16;
/// Sends of one request before DriveLink gives up (LinkDown) and restarts the
/// session.
inline constexpr uint32_t kRequestAttempts = 3;

/// Bodies of HELLO and COUNTERS requests are empty.
constexpr bool decodeEmptyRequest(const uint8_t * /*data*/, size_t len) { return len == 0U; }

// ---- HELLO ---------------------------------------------------------------

enum class McuKind : uint8_t { Esp32s3 = 1, Stm32f411 = 2 };
enum class Transport : uint8_t { Spi = 1, I2c = 2 };
enum class Program : uint8_t { App = 0, Bootloader = 1 };

inline constexpr size_t kMaxUniqueIdBytes = 16;
inline constexpr size_t kMaxPins = 48;
inline constexpr size_t kMaxCapabilities = 4;

/// Pin flags.
namespace pin_flag {
inline constexpr uint8_t kUnsafeAtReset = 0x01; ///< pulled or driven at reset: refused for outputs
inline constexpr uint8_t kKnown = 0x01;
} // namespace pin_flag

/// One way a pin can serve channels: through this peripheral unit and
/// channel, for the functions in `functions` (pin_function bits).
struct Capability {
    uint8_t functions = 0;
    PeripheralKind peripheral = PeripheralKind::Gpio;
    uint8_t unit = 0;
    uint8_t channel = 0;
};

struct PinEntry {
    uint8_t code = 0; ///< STM32 `port << 4 | pin`, ESP32 the GPIO number
    uint8_t flags = 0;
    uint8_t capability_count = 0;
    std::array<Capability, kMaxCapabilities> capabilities{};
};

struct Hello {
    uint8_t link_version = kVersion;
    uint16_t fw_major = 0, fw_minor = 0, fw_patch = 0; ///< the repo VERSION
    uint32_t build_id = 0;
    McuKind mcu = McuKind::Esp32s3;
    uint8_t unique_id_len = 0;
    std::array<uint8_t, kMaxUniqueIdBytes> unique_id{};
    Transport transport = Transport::Spi;
    Program program = Program::App;
    uint8_t max_channels = 0;        ///< at most kMaxChannels
    uint16_t max_command_bytes = 0;  ///< the longest cyclic command frame it accepts
    uint16_t max_state_bytes = 0;    ///< the longest cyclic state frame it can send
    uint8_t pin_count = 0;
    std::array<PinEntry, kMaxPins> pins{};
};

/// HELLO bytes without the unique id bytes and the pins.
inline constexpr size_t kHelloFixedBytes = 21;
constexpr size_t pinEntryBytes(size_t capabilities) { return 3U + 4U * capabilities; }
inline constexpr size_t kMaxHelloBytes =
    kHelloFixedBytes + kMaxUniqueIdBytes + kMaxPins * pinEntryBytes(kMaxCapabilities); // 949
static_assert(kMaxHelloBytes <= kMaxMessageBytes, "HELLO must fit one mailbox message");

/// @return The body size, or 0 if it does not fit or `hello` breaks a limit.
size_t encodeHello(const Hello &hello, uint8_t *out, size_t capacity);
/// False (no change) on a wrong length, a limit broken, an unknown enum
/// value, reserved flag bits or an empty capability.
bool decodeHello(const uint8_t *data, size_t len, Hello &hello);

// ---- CONFIGURE ---------------------------------------------------------------

struct ConfigureRequest {
    uint16_t timeout_ms = 0; ///< the effective watchdog timeout
    uint16_t epoch = 0;      ///< the epoch START will switch to; never 0
    uint8_t count = 0;       ///< 1..kMaxChannels
    std::array<ChannelConfig, kMaxChannels> channels{};
};

/// The cyclic layout a CONFIGURE gives.
Layout layoutOf(const ConfigureRequest &request);

/// Per-channel CONFIGURE answers. Wire values; never renumber.
enum class ConfigResult : uint8_t {
    Ok = 0,
    UnknownClass = 1,      ///< the aux does not serve this class
    NoSuchPin = 2,         ///< a pin is not in its pin table
    PinFunction = 3,       ///< a pin cannot serve this function
    PinConflict = 4,       ///< a pin is used twice, or by the transport
    PeripheralBusy = 5,    ///< no free peripheral unit for it
    FrequencyConflict = 6, ///< its timer's other channels run at another frequency
    UnsafePin = 7,         ///< an output on a pin that is unsafe at reset
    OutOfRange = 8,        ///< a parameter its hardware cannot do
    TooManyChannels = 9,   ///< more channels than it serves
};

constexpr bool isConfigResult(uint8_t value) { return value <= 9U; }

struct ConfigureResponse {
    uint16_t epoch = 0; ///< the request's epoch
    uint8_t count = 0;  ///< the request's channel count
    std::array<ConfigResult, kMaxChannels> results{};
    /// Every channel Ok: the aux holds the new configuration for START.
    bool accepted() const;
};

inline constexpr size_t kMaxConfigureBytes = 5 + kMaxChannels * (1U + configBodyBytes(ChannelClass::ClosedLoop));
static_assert(kMaxConfigureBytes <= kMaxMessageBytes);

size_t encodeConfigureRequest(const ConfigureRequest &request, uint8_t *out, size_t capacity);
/// False on a wrong length, epoch 0, a count of 0 or past kMaxChannels, an
/// unknown class (it gives no record length) or reserved encoder flag bits.
bool decodeConfigureRequest(const uint8_t *data, size_t len, ConfigureRequest &request);
size_t encodeConfigureResponse(const ConfigureResponse &response, uint8_t *out, size_t capacity);
bool decodeConfigureResponse(const uint8_t *data, size_t len, ConfigureResponse &response);

// ---- Closed-loop mailboxes --------------------------------------------------

/// Reset request body and successful response body for either operation.
/// The response echoes the address, including the request's opaque token.
struct ClosedLoopAddress {
    uint16_t epoch = 0;
    uint8_t channel = 0;
    uint32_t token = 0;
    bool operator==(const ClosedLoopAddress &) const = default;
};

struct ClosedLoopGains {
    float kp = 0;
    float ki = 0;
    float kd = 0;
    float d_cutoff = 0;
    bool operator==(const ClosedLoopGains &) const = default;
};

/// One complete parameter snapshot for the control tick to apply atomically.
struct ClosedLoopParams {
    ClosedLoopAddress address;
    ClosedLoopGains vel;
    ClosedLoopGains pos;
    float duty_limit = 0;
    float velocity_limit = 0;
    float motor_duty_cap = 0;
    float counts_per_rev = 0;
    float gear_ratio = 0;
    float velocity_cutoff = 0;
    bool motor_invert = false;
    bool encoder_invert = false;
    bool operator==(const ClosedLoopParams &) const = default;
};

inline constexpr size_t kClosedLoopAddressBytes = 7;
inline constexpr size_t kClosedLoopParamsBytes = kClosedLoopAddressBytes + 14U * 4U + 1U;

size_t encodeClosedLoopAddress(const ClosedLoopAddress &address, uint8_t *out, size_t capacity);
bool decodeClosedLoopAddress(const uint8_t *data, size_t len, ClosedLoopAddress &address);
size_t encodeClosedLoopParams(const ClosedLoopParams &params, uint8_t *out, size_t capacity);
bool decodeClosedLoopParams(const uint8_t *data, size_t len, ClosedLoopParams &params);

// ---- START -----------------------------------------------------------------

struct StartRequest {
    uint16_t epoch = 0; ///< never 0
};

enum class StartResult : uint8_t {
    Ok = 0,
    NotConfigured = 1, ///< no accepted CONFIGURE
    EpochMismatch = 2, ///< the accepted CONFIGURE had another epoch
};

struct StartResponse {
    uint16_t epoch = 0;
    StartResult result = StartResult::Ok;
};

size_t encodeStartRequest(const StartRequest &request, uint8_t *out, size_t capacity);
bool decodeStartRequest(const uint8_t *data, size_t len, StartRequest &request);
size_t encodeStartResponse(const StartResponse &response, uint8_t *out, size_t capacity);
bool decodeStartResponse(const uint8_t *data, size_t len, StartResponse &response);

// ---- COUNTERS and UNSUPPORTED ------------------------------------------------

/// The aux's own link counters since its boot.
struct Counters {
    uint32_t cyclic_good = 0;
    uint32_t cyclic_crc_errors = 0;
    uint32_t cyclic_header_errors = 0; ///< short, version, kind, node id or malformed
    uint32_t cyclic_epoch_mismatches = 0;
    uint32_t mailbox_good = 0;
    uint32_t mailbox_errors = 0;
    uint32_t mailbox_duplicates = 0;
    uint32_t watchdog_trips = 0;
};

inline constexpr size_t kCountersBytes = 32;

size_t encodeCounters(const Counters &counters, uint8_t *out, size_t capacity);
bool decodeCounters(const uint8_t *data, size_t len, Counters &counters);

size_t encodeUnsupported(uint8_t request_id, uint8_t *out, size_t capacity);
bool decodeUnsupported(const uint8_t *data, size_t len, uint8_t &request_id);

/// Why the aux refused a known request. Wire values; never renumber.
enum class RejectReason : uint8_t {
    Malformed = 1,  ///< the body does not decode
    WrongState = 2, ///< not now (for example CONFIGURE while running the bootloader)
};

constexpr bool isRejectReason(uint8_t value) { return value == 1U || value == 2U; }

struct Rejected {
    uint8_t request_id = 0;
    RejectReason reason = RejectReason::Malformed;
};

size_t encodeRejected(const Rejected &rejected, uint8_t *out, size_t capacity);
bool decodeRejected(const uint8_t *data, size_t len, Rejected &rejected);

} // namespace drivelink::protocol::aux_link
