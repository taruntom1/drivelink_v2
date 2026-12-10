#include "drivelink/protocol/aux_link/session.hpp"

#include "drivelink/protocol/wire_codec.hpp"

namespace drivelink::protocol::aux_link {
namespace {

constexpr uint8_t kEncoderPullup = 0x01;

bool isMcu(uint8_t v) { return v == 1U || v == 2U; }
bool isTransport(uint8_t v) { return v == 1U || v == 2U; }
bool isProgram(uint8_t v) { return v <= 1U; }

bool capabilityValid(const Capability &c)
{
    return c.functions != 0U && (c.functions & ~pin_function::kAll) == 0U &&
           isPeripheralKind(static_cast<uint8_t>(c.peripheral));
}

bool helloValid(const Hello &h)
{
    if (h.link_version != kVersion || h.unique_id_len > kMaxUniqueIdBytes || h.pin_count > kMaxPins || h.max_channels > kMaxChannels ||
        !isMcu(static_cast<uint8_t>(h.mcu)) || !isTransport(static_cast<uint8_t>(h.transport)) ||
        !isProgram(static_cast<uint8_t>(h.program))) {
        return false;
    }
    for (size_t i = 0; i < h.pin_count; ++i) {
        const PinEntry &p = h.pins[i];
        if ((p.flags & ~pin_flag::kKnown) != 0U || p.capability_count > kMaxCapabilities) {
            return false;
        }
        for (size_t c = 0; c < p.capability_count; ++c) {
            if (!capabilityValid(p.capabilities[c])) {
                return false;
            }
        }
    }
    return true;
}

size_t helloBytes(const Hello &h)
{
    size_t n = kHelloFixedBytes + h.unique_id_len;
    for (size_t i = 0; i < h.pin_count; ++i) {
        n += pinEntryBytes(h.pins[i].capability_count);
    }
    return n;
}

/// Finish an encoder: the bytes written, or 0 if it ran out of room.
size_t finish(const wire::Writer &w) { return w.ok() ? w.size() : 0U; }

void writeMotor(wire::Writer &w, const MotorConfig &motor)
{
    w.appendU8(motor.pwm_pin);
    w.appendU8(motor.dir_pin);
    w.appendU32Le(motor.pwm_freq_hz);
}

MotorConfig readMotor(wire::Reader &r)
{
    return {r.readU8(), r.readU8(), r.readU32Le()};
}

void writeEncoder(wire::Writer &w, const EncoderConfig &encoder)
{
    w.appendU8(encoder.pin_a);
    w.appendU8(encoder.pin_b);
    w.appendU8(encoder.pullup ? kEncoderPullup : 0U);
    w.appendU16Le(encoder.glitch_ns);
}

bool readEncoder(wire::Reader &r, EncoderConfig &encoder)
{
    encoder.pin_a = r.readU8();
    encoder.pin_b = r.readU8();
    const uint8_t flags = r.readU8();
    encoder.pullup = (flags & kEncoderPullup) != 0U;
    encoder.glitch_ns = r.readU16Le();
    return r.ok() && (flags & ~kEncoderPullup) == 0U;
}

bool addressValid(const ClosedLoopAddress &address)
{
    return address.epoch != 0U && address.channel < kMaxChannels;
}

void writeAddress(wire::Writer &w, const ClosedLoopAddress &a)
{
    w.appendU16Le(a.epoch);
    w.appendU8(a.channel);
    w.appendU32Le(a.token);
}

ClosedLoopAddress readAddress(wire::Reader &r)
{
    return {r.readU16Le(), r.readU8(), r.readU32Le()};
}

void writeGains(wire::Writer &w, const ClosedLoopGains &gains)
{
    w.appendF32Le(gains.kp);
    w.appendF32Le(gains.ki);
    w.appendF32Le(gains.kd);
    w.appendF32Le(gains.d_cutoff);
}

ClosedLoopGains readGains(wire::Reader &r)
{
    return {r.readF32Le(), r.readF32Le(), r.readF32Le(), r.readF32Le()};
}

bool inRange(float value, float min, float max) { return value >= min && value <= max; }

bool gainsValid(const ClosedLoopGains &g)
{
    return inRange(g.kp, 0, 1000) && inRange(g.ki, 0, 1000) && inRange(g.kd, 0, 1000) &&
           inRange(g.d_cutoff, 0, 5000);
}

bool paramsValid(const ClosedLoopParams &p)
{
    return addressValid(p.address) && gainsValid(p.vel) && gainsValid(p.pos) &&
           inRange(p.duty_limit, 0, 1) && inRange(p.velocity_limit, 0.001F, 1000) &&
           inRange(p.motor_duty_cap, 0, 1) && inRange(p.counts_per_rev, 1, 1000000) &&
           inRange(p.gear_ratio, 0.001F, 10000) && inRange(p.velocity_cutoff, 0, 5000);
}

} // namespace

size_t encodeHello(const Hello &h, uint8_t *out, size_t capacity)
{
    if (out == nullptr || !helloValid(h) || capacity < helloBytes(h)) {
        return 0;
    }
    wire::Writer w(out, capacity);
    w.appendU8(h.link_version);
    w.appendU16Le(h.fw_major);
    w.appendU16Le(h.fw_minor);
    w.appendU16Le(h.fw_patch);
    w.appendU32Le(h.build_id);
    w.appendU8(static_cast<uint8_t>(h.mcu));
    w.appendU8(h.unique_id_len);
    w.appendBytes(h.unique_id.data(), h.unique_id_len);
    w.appendU8(static_cast<uint8_t>(h.transport));
    w.appendU8(static_cast<uint8_t>(h.program));
    w.appendU8(h.max_channels);
    w.appendU16Le(h.max_command_bytes);
    w.appendU16Le(h.max_state_bytes);
    w.appendU8(h.pin_count);
    for (size_t i = 0; i < h.pin_count; ++i) {
        const PinEntry &p = h.pins[i];
        w.appendU8(p.code);
        w.appendU8(p.flags);
        w.appendU8(p.capability_count);
        for (size_t c = 0; c < p.capability_count; ++c) {
            const Capability &cap = p.capabilities[c];
            w.appendU8(cap.functions);
            w.appendU8(static_cast<uint8_t>(cap.peripheral));
            w.appendU8(cap.unit);
            w.appendU8(cap.channel);
        }
    }
    return finish(w);
}

bool decodeHello(const uint8_t *data, size_t len, Hello &hello)
{
    wire::Reader r(data, len);
    Hello h;
    h.link_version = r.readU8();
    h.fw_major = r.readU16Le();
    h.fw_minor = r.readU16Le();
    h.fw_patch = r.readU16Le();
    h.build_id = r.readU32Le();
    h.mcu = static_cast<McuKind>(r.readU8());
    h.unique_id_len = r.readU8();
    if (!r.ok() || h.unique_id_len > kMaxUniqueIdBytes) {
        return false;
    }
    for (size_t i = 0; i < h.unique_id_len; ++i) {
        h.unique_id[i] = r.readU8();
    }
    h.transport = static_cast<Transport>(r.readU8());
    h.program = static_cast<Program>(r.readU8());
    h.max_channels = r.readU8();
    h.max_command_bytes = r.readU16Le();
    h.max_state_bytes = r.readU16Le();
    h.pin_count = r.readU8();
    if (!r.ok() || h.pin_count > kMaxPins) {
        return false;
    }
    for (size_t i = 0; i < h.pin_count; ++i) {
        PinEntry &p = h.pins[i];
        p.code = r.readU8();
        p.flags = r.readU8();
        p.capability_count = r.readU8();
        if (!r.ok() || p.capability_count > kMaxCapabilities) {
            return false;
        }
        for (size_t c = 0; c < p.capability_count; ++c) {
            Capability &cap = p.capabilities[c];
            cap.functions = r.readU8();
            cap.peripheral = static_cast<PeripheralKind>(r.readU8());
            cap.unit = r.readU8();
            cap.channel = r.readU8();
        }
    }
    if (!r.done() || !helloValid(h)) {
        return false;
    }
    hello = h;
    return true;
}

Layout layoutOf(const ConfigureRequest &request)
{
    Layout layout;
    for (size_t i = 0; i < request.count && i < kMaxChannels; ++i) {
        const ChannelConfig &c = request.channels[i];
        layout.add(c.cls, c.cls == ChannelClass::ClosedLoop ? c.telemetry : Telemetry::Basic);
    }
    return layout;
}

bool ConfigureResponse::accepted() const
{
    if (count == 0U || count > kMaxChannels) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (results[i] != ConfigResult::Ok) {
            return false;
        }
    }
    return true;
}

size_t encodeConfigureRequest(const ConfigureRequest &request, uint8_t *out, size_t capacity)
{
    if (out == nullptr || request.epoch == 0U || request.count == 0U || request.count > kMaxChannels) {
        return 0;
    }
    wire::Writer w(out, capacity);
    w.appendU16Le(request.timeout_ms);
    w.appendU16Le(request.epoch);
    w.appendU8(request.count);
    for (size_t i = 0; i < request.count; ++i) {
        const ChannelConfig &c = request.channels[i];
        w.appendU8(static_cast<uint8_t>(c.cls));
        switch (c.cls) {
        case ChannelClass::Motor:
            writeMotor(w, c.motor);
            break;
        case ChannelClass::Encoder:
            writeEncoder(w, c.encoder);
            break;
        case ChannelClass::Servo:
            w.appendU8(c.servo.pwm_pin);
            w.appendU16Le(c.servo.pwm_freq_hz);
            break;
        case ChannelClass::ClosedLoop:
            if (c.control_hz == 0U || !isTelemetry(c.telemetry)) {
                return 0;
            }
            writeMotor(w, c.motor);
            writeEncoder(w, c.encoder);
            w.appendU16Le(c.control_hz);
            w.appendU8(static_cast<uint8_t>(c.telemetry));
            break;
        default:
            return 0;
        }
    }
    return finish(w);
}

bool decodeConfigureRequest(const uint8_t *data, size_t len, ConfigureRequest &request)
{
    wire::Reader r(data, len);
    ConfigureRequest q;
    q.timeout_ms = r.readU16Le();
    q.epoch = r.readU16Le();
    q.count = r.readU8();
    if (!r.ok() || q.epoch == 0U || q.count == 0U || q.count > kMaxChannels) {
        return false;
    }
    for (size_t i = 0; i < q.count; ++i) {
        ChannelConfig &c = q.channels[i];
        const uint8_t cls = r.readU8();
        if (!r.ok() || !isChannelClass(cls)) {
            return false;
        }
        c.cls = static_cast<ChannelClass>(cls);
        switch (c.cls) {
        case ChannelClass::Motor:
            c.motor = readMotor(r);
            break;
        case ChannelClass::Encoder:
            if (!readEncoder(r, c.encoder)) {
                return false;
            }
            break;
        case ChannelClass::Servo:
            c.servo.pwm_pin = r.readU8();
            c.servo.pwm_freq_hz = r.readU16Le();
            break;
        case ChannelClass::ClosedLoop:
            c.motor = readMotor(r);
            if (!readEncoder(r, c.encoder)) {
                return false;
            }
            c.control_hz = r.readU16Le();
            c.telemetry = static_cast<Telemetry>(r.readU8());
            if (c.control_hz == 0U || !isTelemetry(c.telemetry)) {
                return false;
            }
            break;
        }
    }
    if (!r.done()) {
        return false;
    }
    request = q;
    return true;
}

size_t encodeConfigureResponse(const ConfigureResponse &response, uint8_t *out, size_t capacity)
{
    if (out == nullptr || response.count == 0U || response.count > kMaxChannels) {
        return 0;
    }
    wire::Writer w(out, capacity);
    w.appendU16Le(response.epoch);
    w.appendU8(response.count);
    for (size_t i = 0; i < response.count; ++i) {
        if (!isConfigResult(static_cast<uint8_t>(response.results[i]))) {
            return 0;
        }
        w.appendU8(static_cast<uint8_t>(response.results[i]));
    }
    return finish(w);
}

bool decodeConfigureResponse(const uint8_t *data, size_t len, ConfigureResponse &response)
{
    wire::Reader r(data, len);
    ConfigureResponse s;
    s.epoch = r.readU16Le();
    s.count = r.readU8();
    if (!r.ok() || s.count == 0U || s.count > kMaxChannels) {
        return false;
    }
    for (size_t i = 0; i < s.count; ++i) {
        const uint8_t v = r.readU8();
        if (!isConfigResult(v)) {
            return false;
        }
        s.results[i] = static_cast<ConfigResult>(v);
    }
    if (!r.done()) {
        return false;
    }
    response = s;
    return true;
}

size_t encodeClosedLoopAddress(const ClosedLoopAddress &address, uint8_t *out, size_t capacity)
{
    if (out == nullptr || capacity < kClosedLoopAddressBytes || !addressValid(address)) {
        return 0;
    }
    wire::Writer w(out, capacity);
    writeAddress(w, address);
    return finish(w);
}

bool decodeClosedLoopAddress(const uint8_t *data, size_t len, ClosedLoopAddress &address)
{
    wire::Reader r(data, len);
    const ClosedLoopAddress a = readAddress(r);
    if (!r.done() || !addressValid(a)) {
        return false;
    }
    address = a;
    return true;
}

size_t encodeClosedLoopParams(const ClosedLoopParams &params, uint8_t *out, size_t capacity)
{
    if (out == nullptr || capacity < kClosedLoopParamsBytes || !paramsValid(params)) {
        return 0;
    }
    wire::Writer w(out, capacity);
    writeAddress(w, params.address);
    writeGains(w, params.vel);
    writeGains(w, params.pos);
    w.appendF32Le(params.duty_limit);
    w.appendF32Le(params.velocity_limit);
    w.appendF32Le(params.motor_duty_cap);
    w.appendF32Le(params.counts_per_rev);
    w.appendF32Le(params.gear_ratio);
    w.appendF32Le(params.velocity_cutoff);
    w.appendU8((params.motor_invert ? 1U : 0U) | (params.encoder_invert ? 2U : 0U));
    return finish(w);
}

bool decodeClosedLoopParams(const uint8_t *data, size_t len, ClosedLoopParams &params)
{
    wire::Reader r(data, len);
    ClosedLoopParams p;
    p.address = readAddress(r);
    p.vel = readGains(r);
    p.pos = readGains(r);
    p.duty_limit = r.readF32Le();
    p.velocity_limit = r.readF32Le();
    p.motor_duty_cap = r.readF32Le();
    p.counts_per_rev = r.readF32Le();
    p.gear_ratio = r.readF32Le();
    p.velocity_cutoff = r.readF32Le();
    const uint8_t flags = r.readU8();
    p.motor_invert = (flags & 1U) != 0U;
    p.encoder_invert = (flags & 2U) != 0U;
    if (!r.done() || (flags & ~3U) != 0U || !paramsValid(p)) {
        return false;
    }
    params = p;
    return true;
}

size_t encodeStartRequest(const StartRequest &request, uint8_t *out, size_t capacity)
{
    if (out == nullptr || request.epoch == 0U) {
        return 0;
    }
    wire::Writer w(out, capacity);
    w.appendU16Le(request.epoch);
    return finish(w);
}

bool decodeStartRequest(const uint8_t *data, size_t len, StartRequest &request)
{
    wire::Reader r(data, len);
    const uint16_t epoch = r.readU16Le();
    if (!r.done() || epoch == 0U) {
        return false;
    }
    request.epoch = epoch;
    return true;
}

size_t encodeStartResponse(const StartResponse &response, uint8_t *out, size_t capacity)
{
    if (out == nullptr || static_cast<uint8_t>(response.result) > 2U) {
        return 0;
    }
    wire::Writer w(out, capacity);
    w.appendU16Le(response.epoch);
    w.appendU8(static_cast<uint8_t>(response.result));
    return finish(w);
}

bool decodeStartResponse(const uint8_t *data, size_t len, StartResponse &response)
{
    wire::Reader r(data, len);
    const uint16_t epoch = r.readU16Le();
    const uint8_t result = r.readU8();
    if (!r.done() || result > 2U) {
        return false;
    }
    response.epoch = epoch;
    response.result = static_cast<StartResult>(result);
    return true;
}

size_t encodeCounters(const Counters &c, uint8_t *out, size_t capacity)
{
    if (out == nullptr) {
        return 0;
    }
    wire::Writer w(out, capacity);
    for (uint32_t v : {c.cyclic_good, c.cyclic_crc_errors, c.cyclic_header_errors, c.cyclic_epoch_mismatches,
                       c.mailbox_good, c.mailbox_errors, c.mailbox_duplicates, c.watchdog_trips}) {
        w.appendU32Le(v);
    }
    return finish(w);
}

bool decodeCounters(const uint8_t *data, size_t len, Counters &counters)
{
    wire::Reader r(data, len);
    Counters c;
    for (uint32_t *v : {&c.cyclic_good, &c.cyclic_crc_errors, &c.cyclic_header_errors, &c.cyclic_epoch_mismatches,
                        &c.mailbox_good, &c.mailbox_errors, &c.mailbox_duplicates, &c.watchdog_trips}) {
        *v = r.readU32Le();
    }
    if (!r.done()) {
        return false;
    }
    counters = c;
    return true;
}

size_t encodeUnsupported(uint8_t request_id, uint8_t *out, size_t capacity)
{
    if (out == nullptr || capacity < 1U) {
        return 0;
    }
    out[0] = request_id;
    return 1;
}

bool decodeUnsupported(const uint8_t *data, size_t len, uint8_t &request_id)
{
    if (data == nullptr || len != 1U) {
        return false;
    }
    request_id = data[0];
    return true;
}

size_t encodeRejected(const Rejected &rejected, uint8_t *out, size_t capacity)
{
    if (out == nullptr || capacity < 2U || !isRejectReason(static_cast<uint8_t>(rejected.reason))) {
        return 0;
    }
    out[0] = rejected.request_id;
    out[1] = static_cast<uint8_t>(rejected.reason);
    return 2;
}

bool decodeRejected(const uint8_t *data, size_t len, Rejected &rejected)
{
    if (data == nullptr || len != 2U || !isRejectReason(data[1])) {
        return false;
    }
    rejected.request_id = data[0];
    rejected.reason = static_cast<RejectReason>(data[1]);
    return true;
}

} // namespace drivelink::protocol::aux_link
