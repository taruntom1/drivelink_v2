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
        layout.add(request.channels[i].cls);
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
            w.appendU8(c.motor.pwm_pin);
            w.appendU8(c.motor.dir_pin);
            w.appendU32Le(c.motor.pwm_freq_hz);
            break;
        case ChannelClass::Encoder:
            w.appendU8(c.encoder.pin_a);
            w.appendU8(c.encoder.pin_b);
            w.appendU8(c.encoder.pullup ? kEncoderPullup : 0U);
            w.appendU16Le(c.encoder.glitch_ns);
            break;
        case ChannelClass::Servo:
            w.appendU8(c.servo.pwm_pin);
            w.appendU16Le(c.servo.pwm_freq_hz);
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
            c.motor.pwm_pin = r.readU8();
            c.motor.dir_pin = r.readU8();
            c.motor.pwm_freq_hz = r.readU32Le();
            break;
        case ChannelClass::Encoder: {
            c.encoder.pin_a = r.readU8();
            c.encoder.pin_b = r.readU8();
            const uint8_t flags = r.readU8();
            if ((flags & ~kEncoderPullup) != 0U) {
                return false;
            }
            c.encoder.pullup = flags != 0U;
            c.encoder.glitch_ns = r.readU16Le();
            break;
        }
        case ChannelClass::Servo:
            c.servo.pwm_pin = r.readU8();
            c.servo.pwm_freq_hz = r.readU16Le();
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
