# Aux controller rules

These add to the root rules. The design is
[plans/aux_controller/design.md](../plans/aux_controller/design.md); the wire
contract is [docs/protocol/aux-link.md](../docs/protocol/aux-link.md).

- Nothing in the repo may be named `aux` (with or without an extension):
  Windows reserves the name. Use `aux_common`, `aux_controller` and the like.
- `common/` (and later `bootloader/`) is pure C++20 without compiler
  extensions: no IDF, HAL, RTOS or OS headers, logging, clocks, exceptions or
  RTTI. The caller passes time in. No allocation; every call is bounded. Calls
  that only write outputs may run in an interrupt; calls that open or close
  channels through `Hal` run where the target allows that (the common README
  names which). One context calls an object at a time: the target serializes.
- Hardware goes through the virtual `Hal` (`common/include/drivelink/aux_common/hal.hpp`);
  targets implement it under `targets/<mcu>/`.
- The link codecs and constants come from `protocol/` (`drivelink::protocol::aux_link`);
  never duplicate them here.
- Every safety rule (watchdog latch, force bits, reversal, driver enable,
  outputs off until configured) is in the [common README](common/README.md).
  Ask before changing one.
- Tests live in `test/native/` (the `aux-native` check). New common sources
  join `common/CMakeLists.txt`, new tests `test/native/CMakeLists.txt`.
