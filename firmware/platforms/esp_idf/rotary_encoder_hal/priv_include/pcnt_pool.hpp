#pragma once

#include <cstdint>
#include "esp_err.h"
#include "driver/pulse_cnt.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace rotary_encoder_hal {
namespace detail {

/// Identifies an allocated PCNT unit configured for quadrature decoding.
/// Holds all handles needed to read counts and to tear down the unit.
struct PcntUnit {
    int slot = -1;                   ///< the unit the layout named, 0..3
    pcnt_unit_handle_t unit;         ///< PCNT unit handle
    pcnt_channel_handle_t channel_a; ///< Channel watching signal A edges
    pcnt_channel_handle_t channel_b; ///< Channel watching signal B edges
};

/// Static resource manager for PCNT hardware allocation.
/// Wraps the multi-step PCNT setup/teardown sequence for quadrature encoders.
/// The layout names each encoder's unit (D-87), an owned slot 0..3. IDF
/// picks the hardware unit, so its index may differ from the slot; with as
/// many slots as units it always has one free.
/// Thread-safe via FreeRTOS mutex (same pattern as McpwmPool).
class PcntPool {
public:
    /// Allocate the PCNT unit `slot` and configure it for quadrature decoding.
    /// Performs the full setup sequence: create unit, glitch filter,
    /// create both channels with quadrature actions, add watch points,
    /// enable accumulator, enable unit, clear count, start unit.
    /// @param slot       The unit the layout names, 0..3
    /// @param pin_a      GPIO for encoder channel A
    /// @param pin_b      GPIO for encoder channel B
    /// @param glitch_ns  Glitch filter width; 0 leaves the filter off
    /// @param out        Filled with allocated handles on success
    /// @return ESP_OK on success, ESP_ERR_INVALID_STATE if the unit is taken,
    ///         ESP_ERR_INVALID_ARG if it does not exist, or the driver error
    static esp_err_t allocate(int slot, gpio_num_t pin_a, gpio_num_t pin_b, uint32_t glitch_ns, PcntUnit &out);

    /// Release a PCNT unit. Performs the full teardown sequence:
    /// stop unit, disable unit, remove watch points, delete channels, delete unit.
    /// @param unit  The unit to release (from a previous allocate() call)
    /// @return ESP_OK on success
    static esp_err_t deallocate(const PcntUnit &unit);

private:
    PcntPool() = delete; // static-only class, no instances

    static constexpr int kMaxUnits = 4; // SOC_PCNT_UNITS_PER_GROUP on ESP32-S3

    static bool s_taken[kMaxUnits];

    static SemaphoreHandle_t poolMutex();
};

} // namespace detail
} // namespace rotary_encoder_hal
