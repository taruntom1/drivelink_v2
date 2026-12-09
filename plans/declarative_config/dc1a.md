# DC1a — Declarative config model and planner

Approved in the implementation chat. Base `origin/declarative_config` at `3ca0164`.

## Implementation

- Add `host/libdrivelink/include/drivelink/config.hpp` and `host/libdrivelink/src/config.cpp`. Expose the typed config model, path-aware issues, export and reconciliation options, structured diff, and ordered operations through `exportConfig`, `validateConfig`, and `planConfig`. Keep the library C++23 and free of serialization dependencies. Register the source and tests in CMake and document the API in the library README.
- Build the desired layout by label. Use the effective pending layout and its reboot-required values, plus effective live values. Full mode prunes unlisted entries and patch mode inherits them. Reset omitted writable values only within supplied system settings and declared loops and instances. Preserve omitted values for same-type replacements unless reset was requested.
- Validate descriptor names, types, ranges, loop compatibility, effective limits, GPIO ownership, and wiring. Reserve GPIO 43/44 and both live and pending link pins. Match a source string against complete label/item pairs and require a unique result. Check the source sample type using its discovered `.value` signal and include same-loop sources in the tick graph. Require an explicit edit when an omitted ref or source would lose a pruned target.
- Raise limits, clear conflicting wiring and pins, remove dependents before dependencies and modules before their loops, add and configure loops, add modules, stage pending writes, then lower limits and schedule live writes and the name change. Clear source links to break removal cycles and rebind surviving links after replacement. Represent newly allocated addresses symbolically and keep temporary writes out of the diff.
- Predict the core v12 lowest available ID for each add. Reject before writes if an added record would reuse a configured address and need a live write to reach its desired value. Report the values and direct the user to stage the layout with those values at defaults, reboot, then apply the live values.
- Export deterministic canonical config, honoring `pending`, `all_params` and `include_device_id`. Include loop rate and realtime and all wiring. Exclude `link.*`. Report ambiguous or unrepresentable wiring. Record the approved decisions in the integration plan. Apply execution, serialization and CLI integration follow in their own steps.

## Checks and handoff

- Add synthetic tests in `host/test/test_config.cpp` for descriptor and value validation, UTF-8, dotted and ambiguous sources, graph checks, GPIO conflicts and swaps, limits, replacements and removal order, reused addresses, patch and reset behavior, configured and pending baselines, export and no-change round-trips.
- Exercise the installed API through the existing external CMake consumer with JSON discovery disabled. Run `python tools/validate.py --only gen native host-win host-linux agent ros` and `git diff --check`. Require zero warnings. Name any toolchain unavailable locally and its CI check. DC1a exercises no board I/O.
- Update `status.md` with the review entry, PR link, checks, and DC1b handoff. Open a draft PR targeting `declarative_config`.
