#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/core_config.hpp"
#include "core/status.hpp"
#include "drivelink/hwcaps/checker.hpp"
#include "drivelink/protocol/defs.hpp"

namespace core {

namespace defs = drivelink::protocol::defs;

/// One entry of a layout, as validation and the wiring order see it. The
/// pending layout and the boot path each build these over their own storage.
struct LayoutEntry {
    const defs::TypeDesc *desc; ///< nullptr when the type is not registered
    uint8_t type_id;
    uint8_t instance;
    uint8_t loop;
    const char *label;      ///< NUL-terminated, never null
    const uint32_t *values; ///< param value bits by item index of `desc` (the pins and the wiring are read here)
};

/// What validation checks against.
struct ValidationConfig {
    const drivelink::hwcaps::Board *board; ///< a pin must be one of its module pins
    drivelink::hwcaps::PinSet closed_pins;                    ///< and not one of these (the link's)
    size_t max_instances;       ///< the layout's capacity
    size_t max_loops = 4;
    size_t link_values = 32;     ///< distinct values per ordered pair of different loops
    /// The pin and unit checker (D-88), owned by the core and reset by each
    /// `validateLayout`; never null there.
    drivelink::hwcaps::LayoutChecker *checker = nullptr;
};

/// The limits of a core built from `config` (normalized first), checked with `checker`.
ValidationConfig validationConfig(const CoreConfig &config, drivelink::hwcaps::LayoutChecker &checker);

inline constexpr size_t kNoEntry = static_cast<size_t>(-1);

/// The index of entry (type, instance) in `entries` (the first one), or kNoEntry.
size_t findEntry(std::span<const LayoutEntry> entries, uint8_t type_id, uint8_t instance);

/// One wiring link of an entry: a `ref` param with a non-zero value.
struct RefLink {
    size_t item;        ///< the ref param's item index
    size_t target;      ///< the entry it names, or kNoEntry
    bool ticks_after;   ///< `RefTicksAfter`: the target ticks after the entry
    uint32_t value;     ///< the raw value
};

/// The wiring links of entry `i` (configure time: it allocates).
std::vector<RefLink> refLinks(std::span<const LayoutEntry> entries, size_t i);
std::vector<RefLink> sourceLinks(std::span<const LayoutEntry> entries, size_t i);
uint8_t signalLoop(const LayoutEntry &entry);

/// Validate a whole layout. `out[i]` (`out` at least as long as `entries`)
/// receives entry i's status: Ok, or the first check it failed.
///
/// Pass 1 checks each entry in order:
///   - the type is registered (`NotFound` / `UnknownType`)
///   - there is room: index below `max_instances` (`NoMemory` / `Capacity`)
///   - (type, instance) is not used by an earlier entry (`Exists`)
///   - the loop is one the type allows, or on single-core MCUs `Core1` is
///     refused (`LoopMismatch` / `LoopCoreUnavailable`)
///   - the label is non-empty, at most 16 characters (`BadLabel`) and not used
///     by an earlier entry (`LabelInUse`)
///   - its pins and units pass the hwcaps checker (the type's `pin_needs`,
///     D-96, with explicit units and unsafe-at-reset outputs refused): a pin
///     the board or the closed pins refuse (`GpioNotAllowed`), one claimed
///     by the entry itself or an earlier entry that passed pass 1
///     (`GpioConflict`), and `PinUnsafeAtReset`, `PinInputOnly`, `PinFunction`,
///     `UnitRequired`, `InvalidUnit`, `UnitPinMismatch`, `GroupMismatch`,
///     `ChannelConflict`, `UnitBusy`, `FrequencyConflict` and `Capacity` (too
///     many claims or per-unit SPI chip selects)
///   - every wiring and source value is 0, or names an existing entry of the
///     matching category/type (`BadRef`) in the same loop for wiring refs
///     (`LoopMismatch`)
///
/// Entries that pass pass 1 commit their pins and units into the checker
/// immediately, before the cross-entry passes below run:
///   - cross-loop distinct source ref count per ordered loop pair within
///     `link_values` (`NoMemory` / `Capacity`)
///   - the entry is on no cycle of the ref graph or the tick graph
///     (`WiringCycle`)
///   - every entry it is wired to is valid (`DependencyMissing`, transitively)
/// Because pins and units are committed at the end of pass 1, an entry that
/// fails only in a later pass still reserves its pins and units against later
/// entries (`GpioConflict`, `UnitBusy`, etc.).
/// All but `Exists`, `Capacity` and `UnknownType` fail as `InvalidArgument`.
/// Pure, configure time (it allocates). @return how many entries failed.
size_t validateLayout(std::span<const LayoutEntry> entries, const ValidationConfig &config, std::span<Status> out);

} // namespace core
