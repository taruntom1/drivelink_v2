#include "drivelink/hwcaps/checker.hpp"

#include <array>

namespace drivelink::hwcaps {

namespace {

using detail::FreqClaim;
using detail::LayoutState;
using detail::LocalDelta;
using detail::LocalFreqOp;
using detail::LocalUnitOp;
using detail::UnitClaim;

const UnitClaim *findUnit(const LayoutState &state, PeripheralKind p, uint8_t u) noexcept
{
    for (size_t i = 0; i < state.unit_count; ++i) {
        if (state.units[i].peripheral == p && state.units[i].unit == u) {
            return &state.units[i];
        }
    }
    return nullptr;
}

UnitClaim *findUnitMut(LayoutState &state, PeripheralKind p, uint8_t u) noexcept
{
    return const_cast<UnitClaim *>(findUnit(state, p, u));
}

const FreqClaim *findFreq(const LayoutState &state, PeripheralKind p, uint8_t sub) noexcept
{
    for (size_t i = 0; i < state.freq_count; ++i) {
        if (state.freqs[i].peripheral == p && state.freqs[i].sub_unit == sub) {
            return &state.freqs[i];
        }
    }
    return nullptr;
}

FreqClaim *findFreqMut(LayoutState &state, PeripheralKind p, uint8_t sub) noexcept
{
    return const_cast<FreqClaim *>(findFreq(state, p, sub));
}

bool deltaHasPin(const LocalDelta &delta, uint8_t pin) noexcept
{
    for (size_t i = 0; i < delta.pin_count; ++i) {
        if (delta.pins[i] == pin) {
            return true;
        }
    }
    return false;
}

bool isUnitExclusive(PeripheralKind pkind, PinFunction fn) noexcept
{
    if (pkind == PeripheralKind::Timer) {
        return fn == PinFunction::EncoderA || fn == PinFunction::EncoderB;
    }
    return true;
}

CheckResult fail(ConflictKind kind, size_t claim_idx, uint8_t pin, PeripheralKind p = PeripheralKind::None,
                 uint8_t unit = kNoUnit, uint8_t with_inst = kNoInstance) noexcept
{
    return CheckResult{kind, static_cast<uint8_t>(claim_idx), pin, p, unit, with_inst};
}

CheckResult checkPinBasics(const Board &board, const LayoutState &state, const LocalDelta &delta,
                           const PinClaimRequest &claim, size_t idx, uint8_t caller,
                           const CheckOptions &opts) noexcept
{
    if (claim.fn == PinFunction::None) {
        return fail(ConflictKind::PinFunction, idx, claim.pin);
    }
    const PinDesc *pin_desc = findPin(*board.mcu, claim.pin);
    if (pin_desc == nullptr) {
        return fail(ConflictKind::NoSuchPin, idx, claim.pin);
    }
    const uint8_t flags = pinFlags(board, claim.pin);
    if ((flags & pin_flag::kReserved) != 0U || opts.extra_reserved_pins.contains(claim.pin) ||
        (!opts.check_link_pins && (flags & pin_flag::kLinkOnly) != 0U)) {
        return fail(ConflictKind::PinReserved, idx, claim.pin);
    }
    if (isOutputFunction(claim.fn) && (flags & pin_flag::kInputOnly) != 0U) {
        return fail(ConflictKind::InputOnly, idx, claim.pin);
    }
    if (opts.enforce_unsafe_at_reset && isOutputFunction(claim.fn) && (flags & pin_flag::kUnsafeAtReset) != 0U) {
        return fail(ConflictKind::UnsafeAtReset, idx, claim.pin);
    }
    if (deltaHasPin(delta, claim.pin)) {
        return fail(ConflictKind::PinConflict, idx, claim.pin, PeripheralKind::None, kNoUnit, caller);
    }
    if (state.pins.contains(claim.pin)) {
        return fail(ConflictKind::PinConflict, idx, claim.pin, PeripheralKind::None, kNoUnit,
                    state.pin_owner[claim.pin]);
    }
    return {};
}

bool csLimitFits(const Mcu &mcu, const LayoutState &state, const LocalDelta &delta, PeripheralKind pkind,
                 uint8_t unit) noexcept
{
    const PeripheralPool *pool = findPool(mcu, pkind);
    if (pool == nullptr || pool->unit_cs_limits.empty() || unit < pool->first_unit) {
        return true;
    }
    const size_t slot = static_cast<size_t>(unit - pool->first_unit);
    const uint8_t limit = slot < pool->unit_cs_limits.size() ? pool->unit_cs_limits[slot] : 0U;
    if (limit == 0U) {
        return true;
    }
    uint8_t used = 0U;
    if (const UnitClaim *existing = findUnit(state, pkind, unit)) {
        used = existing->cs_count;
    }
    for (size_t i = 0; i < delta.unit_count; ++i) {
        if (delta.units[i].peripheral == pkind && delta.units[i].unit == unit && delta.units[i].is_cs) {
            ++used;
        }
    }
    return used < limit;
}

/// Number of distinct units `delta` adds to `state` when committed, and whether
/// `(pkind, unit)` is already one of them.
size_t newUnitsInDelta(const LayoutState &state, const LocalDelta &delta, PeripheralKind pkind, uint8_t unit,
                       bool &already_added) noexcept
{
    size_t added = 0;
    already_added = false;
    for (size_t i = 0; i < delta.unit_count; ++i) {
        const LocalUnitOp &op = delta.units[i];
        if (findUnit(state, op.peripheral, op.unit) != nullptr) {
            continue;
        }
        bool seen = false;
        for (size_t j = 0; j < i && !seen; ++j) {
            seen = delta.units[j].peripheral == op.peripheral && delta.units[j].unit == op.unit;
        }
        if (seen) {
            continue;
        }
        ++added;
        already_added = already_added || (op.peripheral == pkind && op.unit == unit);
    }
    return added;
}

/// Check if claiming `(pkind, unit, channel, freq, exclusive)` for `(caller, group)`
/// conflicts with existing `state` or earlier `delta` ops in the same instance.
CheckResult checkUnitAvailable(const LayoutState &state, const LocalDelta &delta, uint8_t caller, uint8_t group,
                               size_t claim_idx, uint8_t pin, PeripheralKind pkind, uint8_t unit, uint8_t channel,
                               uint32_t freq_hz, bool exclusive) noexcept
{
    // 1. Check committed layout state.
    if (const UnitClaim *existing = findUnit(state, pkind, unit)) {
        if (exclusive || existing->exclusive) {
            return fail(ConflictKind::UnitBusy, claim_idx, pin, pkind, unit, existing->owner);
        }
        // Shared timer (D-67): distinct channel and matching frequency.
        if (channel != kNoChannel && channel < existing->channel_owners.size()) {
            const uint16_t bit = static_cast<uint16_t>(1U << channel);
            if ((existing->channel_mask & bit) != 0U) {
                return fail(ConflictKind::ChannelConflict, claim_idx, pin, pkind, unit,
                            existing->channel_owners[channel]);
            }
        }
        if (existing->frequency_hz != 0U && freq_hz != 0U && existing->frequency_hz != freq_hz) {
            return fail(ConflictKind::FrequencyConflict, claim_idx, pin, pkind, unit, existing->owner);
        }
    } else {
        // commitDelta appends one entry per distinct new unit, so units this
        // instance already adds count against the limit too.
        bool already_added = false;
        const size_t added = newUnitsInDelta(state, delta, pkind, unit, already_added);
        if (!already_added && state.unit_count + added >= kMaxUnitClaims) {
            return fail(ConflictKind::TooManyClaims, claim_idx, pin, pkind, unit);
        }
    }

    // 2. Check earlier operations in this instance (`delta`).
    for (size_t i = 0; i < delta.unit_count; ++i) {
        const LocalUnitOp &op = delta.units[i];
        if (op.peripheral != pkind || op.unit != unit) {
            continue;
        }
        const bool same_group = (group != kNoGroup && op.group == group);
        if (!same_group && (exclusive || op.exclusive)) {
            return fail(ConflictKind::UnitBusy, claim_idx, pin, pkind, unit, caller);
        }
        if (pkind == PeripheralKind::Timer && channel != kNoChannel && op.channel == channel) {
            return fail(ConflictKind::ChannelConflict, claim_idx, pin, pkind, unit, caller);
        }
        if (!exclusive && !op.exclusive && op.frequency_hz != 0U && freq_hz != 0U && op.frequency_hz != freq_hz) {
            return fail(ConflictKind::FrequencyConflict, claim_idx, pin, pkind, unit, caller);
        }
    }

    return {};
}

/// Number of distinct frequency units `delta` adds to `state` when committed,
/// not counting `(pkind, sub_unit)`.
size_t newFreqsInDelta(const LayoutState &state, const LocalDelta &delta, PeripheralKind pkind,
                       uint8_t sub_unit) noexcept
{
    size_t added = 0;
    for (size_t i = 0; i < delta.freq_count; ++i) {
        const LocalFreqOp &op = delta.freqs[i];
        if ((op.peripheral == pkind && op.sub_unit == sub_unit) ||
            findFreq(state, op.peripheral, op.sub_unit) != nullptr) {
            continue;
        }
        bool seen = false;
        for (size_t j = 0; j < i && !seen; ++j) {
            seen = delta.freqs[j].peripheral == op.peripheral && delta.freqs[j].sub_unit == op.sub_unit;
        }
        if (!seen) {
            ++added;
        }
    }
    return added;
}

CheckResult checkAndRecordFreq(const LayoutState &state, LocalDelta &delta, uint8_t caller, size_t claim_idx,
                               uint8_t pin, const PeripheralPool &pool, uint8_t &sub_unit, uint32_t frequency_hz,
                               bool require_units) noexcept
{
    if (pool.freq_unit_count == 0U) {
        // Each unit owns its frequency: there is no sub-unit to name.
        return sub_unit == kNoUnit ? CheckResult{} : fail(ConflictKind::InvalidUnit, claim_idx, pin, pool.peripheral,
                                                          sub_unit);
    }
    if (sub_unit == kNoUnit && require_units) {
        return fail(ConflictKind::UnitRequired, claim_idx, pin, pool.peripheral);
    }
    const auto freqMatches = [&](uint8_t candidate, uint8_t &conflict_owner) -> bool {
        if (const FreqClaim *fc = findFreq(state, pool.peripheral, candidate)) {
            if (fc->frequency_hz != 0U && frequency_hz != 0U && fc->frequency_hz != frequency_hz) {
                conflict_owner = fc->owner;
                return false;
            }
        }
        for (size_t i = 0; i < delta.freq_count; ++i) {
            const LocalFreqOp &op = delta.freqs[i];
            if (op.peripheral == pool.peripheral && op.sub_unit == candidate && op.frequency_hz != 0U &&
                frequency_hz != 0U && op.frequency_hz != frequency_hz) {
                conflict_owner = caller;
                return false;
            }
        }
        return true;
    };

    if (sub_unit != kNoUnit) {
        if (sub_unit < pool.freq_first_unit ||
            sub_unit >= static_cast<uint8_t>(pool.freq_first_unit + pool.freq_unit_count)) {
            return fail(ConflictKind::InvalidUnit, claim_idx, pin, pool.peripheral, sub_unit);
        }
        uint8_t conflict_owner = kNoInstance;
        if (!freqMatches(sub_unit, conflict_owner)) {
            return fail(ConflictKind::FrequencyConflict, claim_idx, pin, pool.peripheral, sub_unit, conflict_owner);
        }
    } else if (frequency_hz != 0U) {
        uint8_t chosen = kNoUnit;
        // Prefer an existing frequency timer already running at `frequency_hz`.
        for (uint8_t u = pool.freq_first_unit; u < static_cast<uint8_t>(pool.freq_first_unit + pool.freq_unit_count);
             ++u) {
            if (const FreqClaim *fc = findFreq(state, pool.peripheral, u)) {
                if (fc->frequency_hz == frequency_hz) {
                    chosen = u;
                    break;
                }
            }
            for (size_t i = 0; i < delta.freq_count; ++i) {
                if (delta.freqs[i].peripheral == pool.peripheral && delta.freqs[i].sub_unit == u &&
                    delta.freqs[i].frequency_hz == frequency_hz) {
                    chosen = u;
                    break;
                }
            }
            if (chosen != kNoUnit) {
                break;
            }
        }
        if (chosen == kNoUnit) {
            for (uint8_t u = pool.freq_first_unit;
                 u < static_cast<uint8_t>(pool.freq_first_unit + pool.freq_unit_count); ++u) {
                uint8_t ignored = kNoInstance;
                if (freqMatches(u, ignored)) {
                    chosen = u;
                    break;
                }
            }
        }
        if (chosen == kNoUnit) {
            return fail(ConflictKind::FrequencyConflict, claim_idx, pin, pool.peripheral);
        }
        sub_unit = chosen;
    }

    if (sub_unit == kNoUnit) {
        return {};
    }
    if (findFreq(state, pool.peripheral, sub_unit) == nullptr &&
        state.freq_count + newFreqsInDelta(state, delta, pool.peripheral, sub_unit) >= kMaxFreqClaims) {
        return fail(ConflictKind::TooManyClaims, claim_idx, pin, pool.peripheral, sub_unit);
    }
    if (delta.freq_count >= delta.freqs.size()) {
        return fail(ConflictKind::TooManyClaims, claim_idx, pin, pool.peripheral, sub_unit);
    }
    delta.freqs[delta.freq_count++] = LocalFreqOp{pool.peripheral, sub_unit, frequency_hz};
    return {};
}

CheckResult resolvePooledClaim(const Board &board, const LayoutState &state, LocalDelta &delta,
                               const InstanceRequest &req, size_t idx, const CheckOptions &opts,
                               ResolvedPin &out) noexcept
{
    const PinClaimRequest &claim = req.claims[idx];
    const PeripheralKind pkind =
        (claim.peripheral != PeripheralKind::None) ? claim.peripheral : defaultPeripheralFor(*board.mcu, claim.fn);
    if (pkind == PeripheralKind::None) {
        return fail(ConflictKind::PinFunction, idx, claim.pin);
    }
    const PeripheralPool *pool = findPool(*board.mcu, pkind);
    if (pool == nullptr) {
        return fail(ConflictKind::PinFunction, idx, claim.pin, pkind);
    }

    if (claim.unit != kNoUnit &&
        (claim.unit < pool->first_unit || claim.unit >= static_cast<uint8_t>(pool->first_unit + pool->unit_count))) {
        return fail(ConflictKind::InvalidUnit, idx, claim.pin, pkind, claim.unit);
    }
    if (claim.unit == kNoUnit && opts.require_explicit_units) {
        return fail(ConflictKind::UnitRequired, idx, claim.pin, pkind);
    }

    // Group coherence in `delta`: same group must use same peripheral & unit.
    uint8_t group_unit = kNoUnit;
    if (claim.group != kNoGroup) {
        for (size_t i = 0; i < idx; ++i) {
            if (req.claims[i].pin == kNoPin || req.claims[i].group != claim.group) {
                continue;
            }
            const PeripheralKind other_p = (req.claims[i].peripheral != PeripheralKind::None)
                                               ? req.claims[i].peripheral
                                               : defaultPeripheralFor(*board.mcu, req.claims[i].fn);
            if (other_p != pkind) {
                return fail(ConflictKind::GroupMismatch, idx, claim.pin, pkind);
            }
        }
        for (size_t i = 0; i < delta.unit_count; ++i) {
            if (delta.units[i].group == claim.group && delta.units[i].peripheral == pkind) {
                group_unit = delta.units[i].unit;
                break;
            }
        }
        if (group_unit != kNoUnit && claim.unit != kNoUnit && claim.unit != group_unit) {
            return fail(ConflictKind::GroupMismatch, idx, claim.pin, pkind, claim.unit);
        }
    }

    uint8_t unit = (claim.unit != kNoUnit) ? claim.unit : group_unit;
    const bool excl = pool->exclusive && isUnitExclusive(pkind, claim.fn);
    const bool is_cs = (claim.fn == PinFunction::SpiCs);
    if (unit == kNoUnit) {
        for (uint8_t u = pool->first_unit; u < static_cast<uint8_t>(pool->first_unit + pool->unit_count); ++u) {
            const CheckResult probe = checkUnitAvailable(state, delta, req.caller_index, claim.group, idx, claim.pin,
                                                         pkind, u, kNoChannel, claim.frequency_hz, excl);
            if (probe.ok() && (!is_cs || csLimitFits(*board.mcu, state, delta, pkind, u))) {
                unit = u;
                break;
            }
        }
        if (unit == kNoUnit) {
            return fail(ConflictKind::PoolExhausted, idx, claim.pin, pkind);
        }
    } else {
        const CheckResult avail = checkUnitAvailable(state, delta, req.caller_index, claim.group, idx, claim.pin,
                                                     pkind, unit, kNoChannel, claim.frequency_hz, excl);
        if (!avail.ok()) {
            return avail;
        }
        if (is_cs && !csLimitFits(*board.mcu, state, delta, pkind, unit)) {
            return fail(ConflictKind::CsLimit, idx, claim.pin, pkind, unit);
        }
    }

    uint8_t sub_unit = claim.sub_unit;
    const CheckResult freq_res =
        checkAndRecordFreq(state, delta, req.caller_index, idx, claim.pin, *pool, sub_unit, claim.frequency_hz,
                           opts.require_explicit_units);
    if (!freq_res.ok()) {
        return freq_res;
    }

    if (delta.unit_count >= delta.units.size()) {
        return fail(ConflictKind::TooManyClaims, idx, claim.pin, pkind, unit);
    }
    delta.units[delta.unit_count++] =
        LocalUnitOp{pkind, unit, claim.group, excl, kNoChannel, claim.frequency_hz, is_cs};
    out = ResolvedPin{claim.pin, pkind, unit, kNoChannel, kNoAltFunc, sub_unit};
    return {};
}

CheckResult resolveFixedAfGroup(const Board &board, const LayoutState &state, LocalDelta &delta,
                                const InstanceRequest &req, uint8_t group, size_t first_idx,
                                const CheckOptions &opts, std::span<ResolvedPin> resolved) noexcept
{
    // Collect member indices belonging to this group (or just `first_idx` if ungrouped).
    std::array<size_t, kMaxPinsPerInstance> members{};
    size_t member_count = 0;
    if (group == kNoGroup) {
        members[member_count++] = first_idx;
    } else {
        for (size_t i = first_idx; i < req.claims.size(); ++i) {
            if (req.claims[i].pin != kNoPin && req.claims[i].group == group) {
                members[member_count++] = i;
            }
        }
    }

    // 1. Per-member function + explicit unit validation and common peripheral check.
    PeripheralKind common_pkind = PeripheralKind::None;
    uint8_t explicit_unit = kNoUnit;
    size_t af_anchor_pos = member_count;
    for (size_t m = 0; m < member_count; ++m) {
        const size_t idx = members[m];
        const PinClaimRequest &c = req.claims[idx];
        const PinDesc *pin = findPin(*board.mcu, c.pin);
        const PeripheralKind pkind =
            (c.peripheral != PeripheralKind::None) ? c.peripheral : defaultPeripheralFor(*board.mcu, c.fn);
        if (pkind == PeripheralKind::None ||
            (c.fn != PinFunction::SpiCs && findAltFunc(*pin, c.fn, kNoUnit, pkind) == nullptr)) {
            return fail(ConflictKind::PinFunction, idx, c.pin, pkind);
        }
        if (c.fn != PinFunction::SpiCs && af_anchor_pos == member_count) {
            af_anchor_pos = m;
        }
        if (c.sub_unit != kNoUnit) {
            // Fixed-AF peripherals have no frequency sub-units (D-70 is the S3's LEDC).
            return fail(ConflictKind::InvalidUnit, idx, c.pin, pkind, c.sub_unit);
        }
        if (common_pkind == PeripheralKind::None) {
            common_pkind = pkind;
        } else if (common_pkind != pkind) {
            return fail(ConflictKind::GroupMismatch, idx, c.pin, pkind);
        }
        if (c.unit != kNoUnit) {
            if (c.fn != PinFunction::SpiCs && findAltFunc(*pin, c.fn, c.unit, pkind) == nullptr) {
                return fail(ConflictKind::UnitPinMismatch, idx, c.pin, pkind, c.unit);
            }
            if (explicit_unit == kNoUnit) {
                explicit_unit = c.unit;
            } else if (explicit_unit != c.unit) {
                return fail(ConflictKind::GroupMismatch, idx, c.pin, pkind, c.unit);
            }
        }
    }

    if (explicit_unit == kNoUnit && opts.require_explicit_units) {
        return fail(ConflictKind::UnitRequired, members[0], req.claims[members[0]].pin, common_pkind);
    }

    // 2. Collect candidate units from the first AF-bearing member (or just `explicit_unit`).
    std::array<uint8_t, 16> candidates{};
    size_t cand_count = 0;
    if (explicit_unit != kNoUnit) {
        candidates[cand_count++] = explicit_unit;
    } else if (af_anchor_pos < member_count) {
        const size_t anchor_idx = members[af_anchor_pos];
        const PinDesc *first_pin = findPin(*board.mcu, req.claims[anchor_idx].pin);
        for (const PinAltFunc &af : first_pin->alt_funcs) {
            if (af.fn != req.claims[anchor_idx].fn || af.peripheral != common_pkind) {
                continue;
            }
            bool dup = false;
            for (size_t k = 0; k < cand_count; ++k) {
                if (candidates[k] == af.unit) {
                    dup = true;
                    break;
                }
            }
            if (!dup && cand_count < candidates.size()) {
                candidates[cand_count++] = af.unit;
            }
        }
    } else {
        return fail(ConflictKind::PinFunction, members[0], req.claims[members[0]].pin, common_pkind);
    }

    // 3. Find a candidate unit where every member resolves structurally (and for Timer, distinct channels)
    //    and passes state/delta availability.
    CheckResult first_availability_err{};
    size_t mismatch_member = members[member_count > 1 ? 1 : 0];
    bool any_structural = false;

    for (size_t c = 0; c < cand_count; ++c) {
        const uint8_t unit = candidates[c];
        std::array<const PinAltFunc *, kMaxPinsPerInstance> afs{};
        uint16_t group_ch_mask = 0;
        bool structural_ok = true;
        for (size_t m = 0; m < member_count; ++m) {
            const size_t idx = members[m];
            if (req.claims[idx].fn == PinFunction::SpiCs) {
                continue; // Software-driven CS uses any output GPIO, no hardware AF required.
            }
            const PinDesc *pin = findPin(*board.mcu, req.claims[idx].pin);
            const PinAltFunc *af = findAltFunc(*pin, req.claims[idx].fn, unit, common_pkind);
            if (af == nullptr) {
                mismatch_member = idx;
                structural_ok = false;
                break;
            }
            if (common_pkind == PeripheralKind::Timer && af->channel < 16U) {
                const uint16_t ch_bit = static_cast<uint16_t>(1U << af->channel);
                if ((group_ch_mask & ch_bit) != 0U) {
                    mismatch_member = idx;
                    structural_ok = false;
                    break;
                }
                group_ch_mask |= ch_bit;
            }
            afs[m] = af;
        }
        if (!structural_ok) {
            continue;
        }
        any_structural = true;

        // Check availability in `state` and `delta` using a scratch copy of delta's unit count.
        const size_t saved_unit_count = delta.unit_count;
        CheckResult avail_err{};
        for (size_t m = 0; m < member_count; ++m) {
            const size_t idx = members[m];
            const PinClaimRequest &claim = req.claims[idx];
            const PinAltFunc *af = afs[m];
            const uint8_t ch = af != nullptr ? af->channel : kNoChannel;
            const bool excl = isUnitExclusive(common_pkind, claim.fn);
            const bool is_cs = (claim.fn == PinFunction::SpiCs);
            avail_err = checkUnitAvailable(state, delta, req.caller_index, group, idx, claim.pin, common_pkind, unit,
                                           ch, claim.frequency_hz, excl);
            if (!avail_err.ok()) {
                break;
            }
            if (is_cs && !csLimitFits(*board.mcu, state, delta, common_pkind, unit)) {
                avail_err = fail(ConflictKind::CsLimit, idx, claim.pin, common_pkind, unit);
                break;
            }
            if (delta.unit_count >= delta.units.size()) {
                avail_err = fail(ConflictKind::TooManyClaims, idx, claim.pin, common_pkind, unit);
                break;
            }
            delta.units[delta.unit_count++] =
                LocalUnitOp{common_pkind, unit, group, excl, ch, claim.frequency_hz, is_cs};
        }

        if (avail_err.ok()) {
            if (!resolved.empty()) {
                for (size_t m = 0; m < member_count; ++m) {
                    const size_t idx = members[m];
                    const PinAltFunc *af = afs[m];
                    if (idx < resolved.size()) {
                        resolved[idx] = ResolvedPin{req.claims[idx].pin, common_pkind, unit,
                                                    af != nullptr ? af->channel : kNoChannel,
                                                    af != nullptr ? af->alt_func : kNoAltFunc, kNoUnit};
                    }
                }
            }
            return {};
        }

        delta.unit_count = saved_unit_count;
        if (first_availability_err.ok()) {
            first_availability_err = avail_err;
        }
    }

    if (!any_structural) {
        return fail(ConflictKind::GroupMismatch, mismatch_member, req.claims[mismatch_member].pin, common_pkind,
                    explicit_unit);
    }
    return first_availability_err;
}

CheckResult checkInstanceWithState(const Board &board, const LayoutState &state, const InstanceRequest &req,
                                   const CheckOptions &opts, LocalDelta &delta,
                                   std::span<ResolvedPin> resolved) noexcept
{
    if (board.mcu == nullptr) {
        return fail(ConflictKind::NoSuchPin, 0, kNoPin);
    }
    if (req.claims.size() > kMaxPinsPerInstance) {
        return fail(ConflictKind::TooManyClaims, 0, kNoPin);
    }
    for (size_t i = 0; i < resolved.size() && i < req.claims.size(); ++i) {
        resolved[i] = ResolvedPin{};
    }

    // 1. Pin existence, flags, and uniqueness across all claims of this instance.
    for (size_t i = 0; i < req.claims.size(); ++i) {
        if (req.claims[i].pin == kNoPin) {
            continue;
        }
        const CheckResult r = checkPinBasics(board, state, delta, req.claims[i], i, req.caller_index, opts);
        if (!r.ok()) {
            return r;
        }
        delta.pins[delta.pin_count++] = req.claims[i].pin;
    }

    // 2. Peripheral & group resolution.
    std::array<bool, kMaxPinsPerInstance> handled{};
    for (size_t i = 0; i < req.claims.size(); ++i) {
        const PinClaimRequest &claim = req.claims[i];
        if (claim.pin == kNoPin || handled[i]) {
            continue;
        }
        if (!isPeripheralFunction(claim.fn)) {
            handled[i] = true;
            if (i < resolved.size()) {
                resolved[i] = ResolvedPin{claim.pin, PeripheralKind::Gpio, kNoUnit, kNoChannel, kNoAltFunc, kNoUnit};
            }
            continue;
        }
        if (board.mcu->gpio_matrix) {
            handled[i] = true;
            ResolvedPin res{};
            const CheckResult r = resolvePooledClaim(board, state, delta, req, i, opts, res);
            if (!r.ok()) {
                return r;
            }
            if (i < resolved.size()) {
                resolved[i] = res;
            }
            continue;
        }

        // Fixed-AF MCU: resolve ungrouped claims singly and grouped claims jointly.
        const uint8_t grp = claim.group;
        if (grp == kNoGroup) {
            handled[i] = true;
        } else {
            for (size_t j = i; j < req.claims.size(); ++j) {
                if (req.claims[j].pin != kNoPin && req.claims[j].group == grp) {
                    handled[j] = true;
                }
            }
        }
        const CheckResult r = resolveFixedAfGroup(board, state, delta, req, grp, i, opts, resolved);
        if (!r.ok()) {
            return r;
        }
    }

    return {};
}

void commitDelta(LayoutState &state, const LocalDelta &delta, uint8_t owner) noexcept
{
    for (size_t i = 0; i < delta.pin_count; ++i) {
        state.pins.insert(delta.pins[i]);
        state.pin_owner[delta.pins[i]] = owner;
    }
    for (size_t i = 0; i < delta.unit_count; ++i) {
        const LocalUnitOp &op = delta.units[i];
        UnitClaim *u = findUnitMut(state, op.peripheral, op.unit);
        if (u == nullptr) {
            state.units[state.unit_count++] = UnitClaim{op.peripheral, op.unit, op.exclusive, 0U, op.frequency_hz,
                                                        owner};
            u = &state.units[state.unit_count - 1U];
        } else {
            u->exclusive = u->exclusive || op.exclusive;
            if (u->frequency_hz == 0U && op.frequency_hz != 0U) {
                u->frequency_hz = op.frequency_hz;
            }
        }
        if (op.is_cs) {
            ++u->cs_count;
        }
        if (op.channel != kNoChannel && op.channel < u->channel_owners.size()) {
            u->channel_mask |= static_cast<uint16_t>(1U << op.channel);
            u->channel_owners[op.channel] = owner;
        }
    }
    for (size_t i = 0; i < delta.freq_count; ++i) {
        const LocalFreqOp &fop = delta.freqs[i];
        FreqClaim *fc = findFreqMut(state, fop.peripheral, fop.sub_unit);
        if (fc == nullptr && state.freq_count < state.freqs.size()) {
            state.freqs[state.freq_count++] = FreqClaim{fop.peripheral, fop.sub_unit, fop.frequency_hz, owner};
        } else if (fc != nullptr && fc->frequency_hz == 0U && fop.frequency_hz != 0U) {
            fc->frequency_hz = fop.frequency_hz;
        }
    }
}

} // namespace

void LayoutChecker::reset(const Board &board, const CheckOptions &opts) noexcept
{
    m_board = &board;
    m_opts = opts;
    m_state.clear();
    m_delta.clear();
    m_pending = false;
}

CheckResult LayoutChecker::check(const InstanceRequest &req, std::span<ResolvedPin> resolved) noexcept
{
    m_pending = false;
    m_delta.clear();
    if (m_board == nullptr) {
        return fail(ConflictKind::NoSuchPin, 0, kNoPin);
    }
    const CheckResult res = checkInstanceWithState(*m_board, m_state, req, m_opts, m_delta, resolved);
    if (res.ok()) {
        m_pending = true;
        m_pending_owner = req.caller_index;
    }
    return res;
}

void LayoutChecker::commit() noexcept
{
    if (m_pending) {
        commitDelta(m_state, m_delta, m_pending_owner);
        m_pending = false;
    }
}

CheckResult checkInstance(const Board &board, const InstanceRequest &req, const CheckOptions &opts,
                          std::span<ResolvedPin> resolved) noexcept
{
    const LayoutState empty_state;
    LocalDelta delta;
    return checkInstanceWithState(board, empty_state, req, opts, delta, resolved);
}

size_t checkLayout(const Board &board, std::span<const InstanceRequest> instances, std::span<CheckResult> out,
                   const CheckOptions &opts) noexcept
{
    LayoutChecker checker;
    checker.reset(board, opts);
    size_t failed = 0;
    for (size_t i = 0; i < instances.size(); ++i) {
        const CheckResult res = checker.check(instances[i]);
        if (i < out.size()) {
            out[i] = res;
        }
        if (res.ok()) {
            checker.commit();
        } else {
            ++failed;
        }
    }
    return failed;
}

bool isValidUartLink(const Board &board, uint8_t tx_pin, uint8_t rx_pin) noexcept
{
    if (tx_pin == kNoPin || rx_pin == kNoPin || tx_pin == rx_pin) {
        return false;
    }
    const std::array<PinClaimRequest, 2> claims{{
        {tx_pin, PinFunction::UartTx, 1U},
        {rx_pin, PinFunction::UartRx, 1U},
    }};
    CheckOptions opts;
    opts.check_link_pins = true;
    // Allow GPIO-matrix MCUs and fixed-AF MCUs; on fixed-AF MCUs requires matching UART TX/RX pair.
    return checkInstance(board, InstanceRequest{0U, claims}, opts).ok();
}

} // namespace drivelink::hwcaps
