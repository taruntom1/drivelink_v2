#include "aux_test/fake_hal.hpp"

namespace aux_test {

namespace {
std::string ch(const char *op, uint8_t channel) { return std::string(op) + " " + std::to_string(channel); }
} // namespace

bool FakeHal::motorOpen(uint8_t channel, const ResolvedChannel & /*resolved*/)
{
    record(ch("motorOpen", channel));
    return !fail_open[channel];
}

void FakeHal::motorWrite(uint8_t channel, uint16_t magnitude, bool reverse)
{
    record(ch("motorWrite", channel) + " " + std::to_string(magnitude) + (reverse ? " r" : " f"));
}

void FakeHal::motorClose(uint8_t channel) { record(ch("motorClose", channel)); }

bool FakeHal::encoderOpen(uint8_t channel, const ResolvedChannel & /*resolved*/)
{
    record(ch("encoderOpen", channel));
    return !fail_open[channel] && !fail_encoder_open[channel];
}

int32_t FakeHal::encoderRead(uint8_t channel) { return counts[channel]; }

void FakeHal::encoderClose(uint8_t channel) { record(ch("encoderClose", channel)); }

bool FakeHal::servoOpen(uint8_t channel, const ResolvedChannel & /*resolved*/)
{
    record(ch("servoOpen", channel));
    return !fail_open[channel];
}

void FakeHal::servoWrite(uint8_t channel, uint16_t pulse_us)
{
    record(ch("servoWrite", channel) + " " + std::to_string(pulse_us));
}

void FakeHal::servoClose(uint8_t channel) { record(ch("servoClose", channel)); }

void FakeHal::setDriverEnable(bool on)
{
    enable = on;
    record(on ? "enable 1" : "enable 0");
}

std::vector<std::string> FakeHal::take()
{
    std::vector<std::string> out;
    out.swap(log);
    return out;
}

} // namespace aux_test
