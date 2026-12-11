#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>

#include "core_os/types.hpp"

namespace bus_master {

struct SpiCompletion {
    // A pending transfer still owns its descriptor even if error is nonzero.
    bool pending = true;
    core_os::Err error = core_os::kOk;
    std::span<const uint8_t> rx;
    std::optional<int64_t> start_us;
};

class SpiMaster {
public:
    static constexpr size_t kSlots = 4;
    static const size_t kHeapBytes; // platform heap allowance, excluding the object itself

    SpiMaster();
    ~SpiMaster();
    SpiMaster(const SpiMaster &) = delete;
    SpiMaster &operator=(const SpiMaster &) = delete;

    /// Open SPI unit `unit` as the layout names it (D-87; on the S3 2 or 3,
    /// SPI2 or SPI3) with `slots` chip selects. On the device: ESP_ERR_INVALID_ARG
    /// for no such unit or more chip selects than it has, ESP_ERR_INVALID_STATE
    /// when the unit is taken.
    core_os::Err open(uint8_t unit, uint8_t sclk, uint8_t mosi, uint8_t miso, size_t slots, uint32_t hz);
    core_os::Err add(size_t index, uint8_t pin, uint8_t mode);
    unsigned close(); // count driver errors during teardown
    uint32_t actualHz() const { return m_actual_hz; }

    // Copy into DMA storage and queue without waiting. A busy queue returns
    // false with no error. poll() is nonblocking and RX lives until requeue.
    bool queue(size_t index, std::span<const uint8_t> tx, core_os::Err &error);
    SpiCompletion poll(size_t index);

private:
    struct Slot;
    bool releaseSlot(size_t index);

    std::array<std::unique_ptr<Slot>, kSlots> m_slots;
    int m_host = -1;
    uint32_t m_clock_hz = 0;
    uint32_t m_actual_hz = 0;
    bool m_have_isr_service = false;
};

} // namespace bus_master
