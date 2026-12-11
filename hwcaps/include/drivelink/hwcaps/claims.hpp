#pragma once

/// Pin claims from a module type's pin needs (D-96), for the device's layout
/// validation and the host's solver.

#include <cstddef>
#include <cstdint>
#include <span>

#include "drivelink/hwcaps/checker.hpp"

namespace drivelink::hwcaps {

/// A need's param id when it has no such param (`protocol::defs::kNoParam`).
inline constexpr uint16_t kNoParamId = 0xFFFFU;

/// True for the functions a type's frequency param sets.
constexpr bool usesFrequency(PinFunction fn) noexcept
{
    return fn == PinFunction::MotorPwm || fn == PinFunction::ServoPwm;
}

/// Write one claim per pin need into `out`, reading each param's current value
/// through `value(param_id)` (returning an integer). `Need` is any struct with
/// `param_id`, `function` (an enum with `PinFunction`'s values), `group`,
/// `unit_param_id` and `sub_unit_param_id`, such as `protocol::defs::PinNeed`.
/// An unset pin (`kNoPin`) gives a claim the checker skips; a need without a unit
/// param leaves the unit `kNoUnit`. The frequency param, if any, sets
/// `frequency_hz` on PWM claims. Bounded and allocation-free.
/// @return the number of claims written, or 0 when `out` is too small
///         (`needs.size() > out.size()`); check `needs.size()` to tell these apart.
template <typename Need, typename Value>
constexpr size_t claimsFor(std::span<const Need> needs, uint16_t frequency_param_id, Value &&value,
                           std::span<PinClaimRequest> out) noexcept
{
    if (needs.size() > out.size()) {
        return 0;
    }
    const auto u8 = [&](uint16_t id) -> uint8_t {
        return id == kNoParamId ? kNoUnit : static_cast<uint8_t>(value(id));
    };
    const uint32_t frequency_hz =
        frequency_param_id == kNoParamId ? 0U : static_cast<uint32_t>(value(frequency_param_id));
    for (size_t i = 0; i < needs.size(); ++i) {
        const Need &n = needs[i];
        PinClaimRequest &c = out[i];
        c = PinClaimRequest{};
        c.pin = static_cast<uint8_t>(value(n.param_id));
        c.fn = static_cast<PinFunction>(n.function);
        c.group = n.group;
        c.unit = u8(n.unit_param_id);
        c.sub_unit = u8(n.sub_unit_param_id);
        c.frequency_hz = usesFrequency(c.fn) ? frequency_hz : 0U;
    }
    return needs.size();
}

} // namespace drivelink::hwcaps
