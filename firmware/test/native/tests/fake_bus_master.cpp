#include "fake_bus_master.hpp"

#include <algorithm>

#include "bus_master/gpio.hpp"
#include "bus_master/i2c.hpp"
#include "bus_master/spi.hpp"

namespace fake_bus_master {

SpiState spi;
I2cState i2c;

} // namespace fake_bus_master

// These definitions supply the platform symbols used by the shared bus modules.
// Each test owns one bus at a time.
namespace bus_master {
using namespace fake_bus_master;

namespace {
std::array<uint8_t, 128> device_addresses{};
}

bool validInputPin(uint8_t pin) { return pin < 49; }
bool validOutputPin(uint8_t pin) { return validInputPin(pin); }
core_os::Err invalidPinError() { return kDriverError; }
core_os::Err unavailablePortError() { return kDriverError; }
Boot0::~Boot0() = default;
core_os::Err Boot0::holdLow(uint8_t) { return core_os::kOk; }
void Boot0::reset() {}

struct SpiMaster::Slot {};

const size_t SpiMaster::kHeapBytes = 0;
SpiMaster::SpiMaster() = default;
SpiMaster::~SpiMaster() { (void)close(); }

core_os::Err SpiMaster::open(uint8_t unit, uint8_t, uint8_t, uint8_t, size_t, uint32_t hz)
{
    spi.unit = unit;
    m_actual_hz = hz;
    return core_os::kOk;
}

core_os::Err SpiMaster::add(size_t index, uint8_t, uint8_t)
{
    m_slots.at(index) = std::make_unique<Slot>();
    return core_os::kOk;
}

unsigned SpiMaster::close()
{
    if (m_actual_hz == 0) {
        return 0;
    }
    m_actual_hz = 0;
    spi.closed_pending = spi.pending;
    spi.pending = false;
    return spi.close_errors;
}

bool SpiMaster::queue(size_t index, std::span<const uint8_t>, core_os::Err &error)
{
    error = core_os::kOk;
    if (!m_slots.at(index) || spi.pending) {
        return false;
    }
    spi.pending = true;
    spi.ready = false;
    return true;
}

SpiCompletion SpiMaster::poll(size_t)
{
    ++spi.polls;
    if (!spi.ready) {
        return {};
    }
    spi.pending = false;
    return {false, core_os::kOk, kSpiReply, spi.edge_us};
}

I2cFailure i2cFailure(core_os::Err err)
{
    if (err == kAborted) {
        return I2cFailure::Aborted;
    }
    return err == kTimeout ? I2cFailure::Timeout : I2cFailure::Driver;
}

I2cMaster::~I2cMaster() { (void)close(); }

core_os::Err I2cMaster::open(uint8_t, uint8_t, uint8_t)
{
    i2c.calls.push_back({I2cOperation::Open});
    m_handle = this;
    return core_os::kOk;
}

core_os::Err I2cMaster::close()
{
    if (m_handle != nullptr) {
        i2c.calls.push_back({I2cOperation::Close});
        m_handle = nullptr;
    }
    return core_os::kOk;
}

core_os::Err I2cMaster::add(Device &device, uint8_t address, uint32_t)
{
    i2c.calls.push_back({I2cOperation::Add, address});
    device_addresses.at(address) = address;
    device.m_handle = &device_addresses.at(address);
    return core_os::kOk;
}

core_os::Err I2cMaster::remove(Device &device)
{
    if (device.ready()) {
        i2c.calls.push_back({I2cOperation::Remove, *static_cast<const uint8_t *>(device.m_handle)});
        device.m_handle = nullptr;
    }
    return core_os::kOk;
}

core_os::Err I2cMaster::transfer(const Device &device, std::span<const uint8_t>,
                                std::span<uint8_t> rx, uint16_t, int64_t *called_at_us)
{
    if (m_handle == nullptr || !device.ready()) {
        return kDriverError;
    }
    i2c.low_lines = i2c.low_after_transfer;
    if (i2c.transfer_error == core_os::kOk) {
        std::ranges::fill(rx, kI2cReplyByte);
        if (called_at_us != nullptr) {
            *called_at_us = kI2cCallUs;
        }
    }
    return i2c.transfer_error;
}

uint8_t I2cMaster::lowLines() const { return i2c.low_lines; }

I2cClearResult I2cMaster::clearLines()
{
    i2c.calls.push_back({I2cOperation::Clear});
    i2c.low_lines = i2c.clear_result.low;
    return i2c.clear_result;
}

} // namespace bus_master
