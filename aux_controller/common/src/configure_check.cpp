#include "drivelink/aux_common/configure_check.hpp"

namespace drivelink::aux_common {

namespace {

using link::ChannelClass;
using link::ConfigResult;
namespace fn = link::pin_function;

constexpr size_t kMaxPinsPerChannel = 4;
constexpr size_t kMaxUses = link::kMaxChannels * kMaxPinsPerChannel;

/// A fixed unit (or one of its channels) taken by an accepted record.
struct FixedUse {
    link::PeripheralKind kind = link::PeripheralKind::Gpio;
    uint8_t unit = 0;
    uint8_t channel = 0;
    uint32_t freq_hz = 0; ///< 0: no frequency (an encoder)
    bool whole = false;   ///< the record took the whole unit
};

struct PoolUse {
    uint8_t units = 0;
    uint8_t slots = 0;
    std::array<uint32_t, link::kMaxChannels> slot_freq{};
};

/// What the accepted records hold so far. Copied per record, so a refused
/// record takes nothing.
struct Allocation {
    std::array<uint8_t, kMaxUses> pins{};
    size_t pin_count = 0;
    std::array<FixedUse, kMaxUses> fixed{};
    size_t fixed_count = 0;
    std::array<PoolUse, kMaxPools> pools{};

    bool pinUsed(uint8_t pin) const
    {
        for (size_t i = 0; i < pin_count; ++i) {
            if (pins[i] == pin) {
                return true;
            }
        }
        return false;
    }

    void usePin(uint8_t pin) { pins[pin_count++] = pin; }

    void useFixed(const FixedUse &use) { fixed[fixed_count++] = use; }
};

enum class Fit : uint8_t { Ok, Busy, Frequency };

size_t poolIndex(const Board &board, link::PeripheralKind kind)
{
    for (size_t i = 0; i < board.pools.size(); ++i) {
        if (board.pools[i].kind == kind) {
            return i;
        }
    }
    return board.pools.size();
}

/// Take a PWM channel through `cap` at `freq_hz`, or say why not.
Fit takePwm(const Board &board, const link::Capability &cap, uint32_t freq_hz, Allocation &alloc, Resource &out)
{
    if (cap.unit != link::kAnyUnit) {
        for (size_t i = 0; i < alloc.fixed_count; ++i) {
            const FixedUse &use = alloc.fixed[i];
            if (use.kind != cap.peripheral || use.unit != cap.unit) {
                continue;
            }
            if (use.whole || use.channel == cap.channel) {
                return Fit::Busy;
            }
        }
        for (size_t i = 0; i < alloc.fixed_count; ++i) {
            const FixedUse &use = alloc.fixed[i];
            if (use.kind == cap.peripheral && use.unit == cap.unit && use.freq_hz != freq_hz) {
                return Fit::Frequency; // a unit's channels share its frequency
            }
        }
        alloc.useFixed({cap.peripheral, cap.unit, cap.channel, freq_hz, false});
        out = {cap.peripheral, cap.unit, cap.channel, kNoUnit, false};
        return Fit::Ok;
    }

    const size_t p = poolIndex(board, cap.peripheral);
    if (p >= board.pools.size()) {
        return Fit::Busy; // checkBoard refuses this
    }
    const PeripheralPool &pool = board.pools[p];
    PoolUse &use = alloc.pools[p];
    if (use.units >= pool.units) {
        return Fit::Busy;
    }
    uint8_t slot = kNoUnit;
    if (pool.frequencies != 0U) {
        for (uint8_t s = 0; s < use.slots; ++s) {
            if (use.slot_freq[s] == freq_hz) {
                slot = s;
            }
        }
        if (slot == kNoUnit) {
            if (use.slots >= pool.frequencies || use.slots >= use.slot_freq.size()) {
                return Fit::Frequency;
            }
            slot = use.slots++;
            use.slot_freq[slot] = freq_hz;
        }
    }
    out = {cap.peripheral, use.units++, cap.channel, slot, true};
    return Fit::Ok;
}

/// Take the PWM pin through the first capability that fits.
ConfigResult resolvePwm(const Board &board, const link::PinEntry &pin, uint8_t function, uint32_t freq_hz,
                        Allocation &alloc, Resource &out)
{
    bool frequency = false;
    for (size_t c = 0; c < pin.capability_count; ++c) {
        const link::Capability &cap = pin.capabilities[c];
        if ((cap.functions & function) == 0U) {
            continue;
        }
        switch (takePwm(board, cap, freq_hz, alloc, out)) {
        case Fit::Ok:
            return ConfigResult::Ok;
        case Fit::Frequency:
            frequency = true;
            break;
        case Fit::Busy:
            break;
        }
    }
    return frequency ? ConfigResult::FrequencyConflict : ConfigResult::PeripheralBusy;
}

bool fixedUnitFree(const Allocation &alloc, link::PeripheralKind kind, uint8_t unit)
{
    for (size_t i = 0; i < alloc.fixed_count; ++i) {
        if (alloc.fixed[i].kind == kind && alloc.fixed[i].unit == unit) {
            return false;
        }
    }
    return true;
}

/// Take one unit for both encoder pins: a whole fixed unit both pins name,
/// or one pool unit of a kind both pins offer. PinFunction when the two
/// pins can never share a unit (a property of the board), PeripheralBusy
/// when they could but every such unit is taken.
ConfigResult resolveEncoder(const Board &board, const link::PinEntry &a, const link::PinEntry &b, Allocation &alloc,
                            std::span<Resource, 2> pins)
{
    bool pair = false;
    for (size_t i = 0; i < a.capability_count; ++i) {
        const link::Capability &ca = a.capabilities[i];
        if ((ca.functions & fn::kEncoderA) == 0U) {
            continue;
        }
        for (size_t j = 0; j < b.capability_count; ++j) {
            const link::Capability &cb = b.capabilities[j];
            if ((cb.functions & fn::kEncoderB) == 0U || cb.peripheral != ca.peripheral || cb.unit != ca.unit) {
                continue;
            }
            pair = true;
            if (ca.unit != link::kAnyUnit) {
                if (!fixedUnitFree(alloc, ca.peripheral, ca.unit)) {
                    continue;
                }
                alloc.useFixed({ca.peripheral, ca.unit, ca.channel, 0, true});
                pins[0] = {ca.peripheral, ca.unit, ca.channel, kNoUnit, false};
                pins[1] = {cb.peripheral, cb.unit, cb.channel, kNoUnit, false};
                return ConfigResult::Ok;
            }
            const size_t p = poolIndex(board, ca.peripheral);
            if (p >= board.pools.size() || alloc.pools[p].units >= board.pools[p].units) {
                continue;
            }
            const uint8_t unit = alloc.pools[p].units++;
            pins[0] = {ca.peripheral, unit, ca.channel, kNoUnit, true};
            pins[1] = {cb.peripheral, unit, cb.channel, kNoUnit, true};
            return ConfigResult::Ok;
        }
    }
    return pair ? ConfigResult::PeripheralBusy : ConfigResult::PinFunction;
}

bool hasFunction(const link::PinEntry &pin, uint8_t function)
{
    for (size_t c = 0; c < pin.capability_count; ++c) {
        if ((pin.capabilities[c].functions & function) != 0U) {
            return true;
        }
    }
    return false;
}

bool boardServes(const Board &board, uint8_t function)
{
    for (const link::PinEntry &pin : board.pins) {
        if (hasFunction(pin, function)) {
            return true;
        }
    }
    return false;
}

/// The pins of a record with the function each serves and whether it is an
/// output.
struct PinUse {
    uint8_t pin = 0;
    uint8_t function = 0;
    bool output = false;
};

size_t pinsOf(const link::ChannelConfig &cfg, std::array<PinUse, kMaxPinsPerChannel> &out)
{
    switch (cfg.cls) {
    case ChannelClass::Motor:
        out[0] = {cfg.motor.pwm_pin, fn::kMotorPwm, true};
        out[1] = {cfg.motor.dir_pin, fn::kMotorDir, true};
        return 2;
    case ChannelClass::Encoder:
        out[0] = {cfg.encoder.pin_a, fn::kEncoderA, false};
        out[1] = {cfg.encoder.pin_b, fn::kEncoderB, false};
        return 2;
    case ChannelClass::Servo:
        out[0] = {cfg.servo.pwm_pin, fn::kServoPwm, true};
        return 1;
    case ChannelClass::ClosedLoop:
        out = {{{cfg.motor.pwm_pin, fn::kMotorPwm, true}, {cfg.motor.dir_pin, fn::kMotorDir, true},
                {cfg.encoder.pin_a, fn::kEncoderA, false}, {cfg.encoder.pin_b, fn::kEncoderB, false}}};
        return out.size();
    }
    return 0;
}

bool inLimits(const Limits &limits, const link::ChannelConfig &cfg)
{
    const bool motor_freq_ok = cfg.motor.pwm_freq_hz >= limits.motor_freq_min_hz &&
                               cfg.motor.pwm_freq_hz <= limits.motor_freq_max_hz && cfg.motor.pwm_freq_hz != 0U;
    switch (cfg.cls) {
    case ChannelClass::Motor:
        return motor_freq_ok;
    case ChannelClass::Servo:
        return cfg.servo.pwm_freq_hz >= limits.servo_freq_min_hz && cfg.servo.pwm_freq_hz <= limits.servo_freq_max_hz &&
               cfg.servo.pwm_freq_hz != 0U;
    case ChannelClass::Encoder:
        return cfg.encoder.glitch_ns <= limits.glitch_max_ns;
    case ChannelClass::ClosedLoop:
        return motor_freq_ok && cfg.encoder.glitch_ns <= limits.glitch_max_ns && cfg.control_hz != 0U &&
               cfg.control_hz >= limits.control_min_hz && cfg.control_hz <= limits.control_max_hz;
    }
    return false;
}

ConfigResult checkRecord(const Board &board, size_t index, const link::ChannelConfig &cfg, Allocation &alloc,
                         ResolvedChannel &out)
{
    if (index >= board.max_channels) {
        return ConfigResult::TooManyChannels;
    }
    std::array<PinUse, kMaxPinsPerChannel> uses{};
    const size_t count = pinsOf(cfg, uses);
    if (count == 0 || !boardServes(board, uses[0].function) ||
        (cfg.cls == ChannelClass::ClosedLoop && board.limits.control_max_hz == 0U)) {
        return ConfigResult::UnknownClass;
    }

    std::array<const link::PinEntry *, kMaxPinsPerChannel> entries{};
    for (size_t i = 0; i < count; ++i) {
        const uint8_t pin = uses[i].pin;
        if (isReservedPin(board, pin)) {
            return ConfigResult::PinConflict;
        }
        entries[i] = findPin(board, pin);
        if (entries[i] == nullptr) {
            return ConfigResult::NoSuchPin;
        }
        if (alloc.pinUsed(pin)) {
            return ConfigResult::PinConflict;
        }
        alloc.usePin(pin); // This record owns only its trial allocation until accepted.
    }
    for (size_t i = 0; i < count; ++i) {
        if (uses[i].output && (entries[i]->flags & link::pin_flag::kUnsafeAtReset) != 0U) {
            return ConfigResult::UnsafePin;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (!hasFunction(*entries[i], uses[i].function)) {
            return ConfigResult::PinFunction;
        }
    }
    if (!inLimits(board.limits, cfg)) {
        return ConfigResult::OutOfRange;
    }

    out.config = cfg;
    out.pins = {};
    ConfigResult result = ConfigResult::Ok;
    switch (cfg.cls) {
    case ChannelClass::Motor:
    case ChannelClass::ClosedLoop:
        result = resolvePwm(board, *entries[0], fn::kMotorPwm, cfg.motor.pwm_freq_hz, alloc, out.pins[0]);
        if (result == ConfigResult::Ok && cfg.cls == ChannelClass::ClosedLoop) {
            result = resolveEncoder(board, *entries[2], *entries[3], alloc, std::span{out.pins}.last<2>());
        }
        break;
    case ChannelClass::Servo:
        result = resolvePwm(board, *entries[0], fn::kServoPwm, cfg.servo.pwm_freq_hz, alloc, out.pins[0]);
        break;
    case ChannelClass::Encoder:
        result = resolveEncoder(board, *entries[0], *entries[1], alloc, std::span{out.pins}.first<2>());
        break;
    }
    return result;
}

} // namespace

link::Layout Plan::layout() const
{
    link::Layout layout;
    for (size_t i = 0; i < count; ++i) {
        const auto &cfg = channels[i].config;
        layout.add(cfg.cls, cfg.cls == ChannelClass::ClosedLoop ? cfg.telemetry : link::Telemetry::Basic);
    }
    return layout;
}

link::ConfigureResponse checkConfigure(const Board &board, const link::ConfigureRequest &request, Plan &plan)
{
    link::ConfigureResponse response;
    response.epoch = request.epoch;
    response.count = request.count;
    plan = Plan{};
    plan.epoch = request.epoch;
    plan.timeout_ms = request.timeout_ms;
    plan.count = request.count;

    Allocation alloc;
    const size_t count = request.count <= link::kMaxChannels ? request.count : link::kMaxChannels;
    for (size_t i = 0; i < count; ++i) {
        Allocation trial = alloc;
        response.results[i] = checkRecord(board, i, request.channels[i], trial, plan.channels[i]);
        if (response.results[i] == ConfigResult::Ok) {
            alloc = trial;
        }
    }
    return response;
}

void checkFrameLimits(const link::ConfigureRequest &request, const FrameLimits &limits,
                      link::ConfigureResponse &response)
{
    size_t command = link::kEmptyCyclicFrameBytes;
    size_t state = link::kEmptyCyclicFrameBytes;
    bool over = false;
    const size_t count = request.count <= link::kMaxChannels ? request.count : link::kMaxChannels;
    for (size_t i = 0; i < count; ++i) {
        const auto &cfg = request.channels[i];
        command += link::commandFieldBytes(cfg.cls);
        state += link::stateFieldBytes(cfg.cls, cfg.telemetry);
        over = over || command > limits.command_bytes || state > limits.state_bytes;
        if (over && response.results[i] == ConfigResult::Ok) {
            response.results[i] = ConfigResult::TooManyChannels;
        }
    }
}

} // namespace drivelink::aux_common
