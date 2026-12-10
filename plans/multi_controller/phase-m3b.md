# M3b — Board YAML, Boards, Type Needs, S3 Switch-over and Packaging

Next: Done. The phase is in review; M4a starts when the user says so.

M3b finishes `hwcaps` (design §5; D-17, D-18, D-21, D-26, D-27, D-29, D-40, D-41). It adds board YAML with a generator and the four boards, the type-need annotations in `protocol/defs/`, the S3 core checking pins against its board table in place of `gpio_policy.hpp` (behaviour-neutral), `hwcaps` in `aux-native` under strict C++20, the `drivelink_hwcaps` ROS package and the notices. Branch `multi_controller-phase-m3b` from `origin/main` (`7233561`); PR into `main` with `ci:full`.

Estimate: ~3,000–3,600 changed lines (code, tests, docs; generated outputs not counted), so no split. Re-rated: difficulty 6, importance 9.

## Agreed decisions

1. **Type needs** are new keys on gpio params (`function`, optional `group`) and a frequency marker on frequency-setting params. `tools/gen` validates them and emits `hwcaps/include/drivelink/hwcaps/gen/type_needs.hpp`, keyed by type id and param id, so `hwcaps` gains no `protocol` dependency. They enter the descriptor hash: one ordinary hash change now, and later drift between host and device needs shows as a hash mismatch. Nothing goes into the wire descriptors (D-29). The function names are the existing `hwcaps::PinFunction` names, and a test keeps the `tools/gen` list equal to `tools/hwcaps/emit_cpp.FN_CPP`. (D-81)
2. **Core takes a `const hwcaps::Board*`** in `CoreConfig`. Layout, link and IMU checks use `isModulePinAllowed` and `isLinkPinAllowed`, and the used-pin set becomes 256 bits. Only `kReserved` and `kLinkOnly` refuse pins in M3b; the strap and reset flags are informational. The S3 allowed set and the `Detail` codes are unchanged. `gpio_policy.hpp` is deleted. The full function and unit checker stays in M4b1. (D-82)
3. **Packaging now:** `hwcaps/package.xml`, `libdrivelink` depends PUBLIC on `drivelink::hwcaps`, and the host and firmware notices gain `STM32_open_pin_data`.
4. **No default layout in the board YAML yet.** The S3's comes in M4b1 with units, the WeAct's in M7. Both scopes are edited. (D-83)
5. **The aux-pin types** (`aux_pwm_dir`, `aux_servo_pwm`, `aux_quadrature`, `aux_cascade_pid`) get their annotations in M4b2, added to its scope.
6. **The aux devkit board YAMLs are data plus a cross-check test** in M3b. The aux firmware keeps `aux_common::Board` until M4b2.
7. **Pin docs** are generated into `docs/boards/<board>.md` plus an index by `tools/hwcaps`, and `gen` checks them. (D-84)

## References verified during planning (design §19)

WeAct schematic "STM32H7XX Board V1.2" (WeActStudio/MiniSTM32H7xx, `Hardware/STM32H7xx SchDoc V12.pdf`; U1 lists STM32H723VGT6):

- OSPI1 W25Q64: CLK `PB2`, NCS `PB6` (100k pull-up), IO0–3 `PD11`/`PD12`/`PE2`/`PD13`.
- SPI1 W25Q64: SCK `PB3`, MISO `PB4`, MOSI `PD7`, CS `PD6` (through SB3, 100k pull-up).
- LED E3 through an NPN on `PE3`, active high. Key K1 on `PC13` through 330R to VDD; pressed reads high. BOOT0 is a dedicated pin with a 10k pull-down and a key. NRST has a MAX809.
- HSE 25 MHz on `PH0`/`PH1`; LSE 32.768 kHz on `PC14`/`PC15`.
- USB-C D−/D+ on `PA11`/`PA12`. **VBUS reaches no MCU pin**, so the board can't sense a cable detach (M7, D-73).
- SWD on `PA13`/`PA14` through 22R.
- TFT: `PE14` SDA, `PE13` WR_RS, `PE12` SCL, `PE11` CS, `PE10` LED; the LCD reset is the system reset.
- MicroSD on `PC8`–`PC12` and `PD2`; card detect on `PD4` through SB2.
- DCMI header: `PC6`, `PC7`, `PE0`, `PE1`, `PE4`, `PD3`, `PE5`, `PE6`, `PB7`, `PA4`, `PA6`, MCO `PA8`, I2C1 `PB8`/`PB9` (4.7k pull-ups), 14 pins in all. PWDN on `PA7` through SB1 (10k pull-down).
- VCAP1 and VCAP2 carry 2.2 µF each, so the board uses the LDO supply (M6).
- Debug pins at reset (step 2): DS13313 §3.10 says every GPIO except the debug pins starts in analog mode, so `PA13`, `PA14`, `PA15`, `PB3` and `PB4` keep their SWJ function after reset. `PA15` (JTDI) is flagged `UnsafeAtReset`; the other four are reserved anyway.

## Checklist

- [x] **Step 1:** Branch, this plan, the roadmap link and the M4b1, M4b2 and M7 scope edits, the status row (M2b and M3a `merged`), D-81 to D-84, and design §19.
- [x] **Step 2:** Board YAML for the four boards (`hwcaps/defs/boards/`, next to `defs/mcus/`; generated sources in `hwcaps/boards/`), the board loader, validation and emitter in `tools/hwcaps` (`board_<id>.cpp`, `gen/boards.hpp` with `findBoard()`, a board hash over registry, MCU and board, `docs/boards/`). `Board` gains the LED polarity and an external-flash span. Tests: `tools/hwcaps/tests` (loader errors, docs) and `hwcaps/test/test_boards.cpp` (the S3 module and link sets equal the `gpio_policy` sets; the WeAct overlays; distinct hashes).
- [x] **Step 3:** Type needs: `tools/gen` keys, validation and the `gen/type_needs.hpp` emitter; a "Pin needs" table on each generated type page with gpio params (in place of a column on every param table); the key rows in `docs/protocol/definitions.md`; annotations on `pwm_dir`, `servo_pwm`, `quadrature`, `bus.i2c`, `bus.spi`, `imu.bno055` and `link.aux`. Regenerate and fix the tests that pin the descriptor hash. Tests in `tools/gen/tests` and a `hwcaps/test` lookup test.
- [x] **Step 4:** S3 switch-over: `CoreConfig::board`, `checkPins` on the board with a 256-bit set, `link_settings.cpp` and `checkLink` on `isLinkPinAllowed`, the link-pin exclusion as an extra-reserved list, the IMU bus checks on the board and the I2C pool, CMake (`EXTRA_COMPONENT_DIRS`, `REQUIRES hwcaps`, `native.cmake`), `gpio_policy.hpp` deleted. Native tests: a test board for `kTestGpioMask`, unchanged refusal outcomes, new IMU refusal tests. Core and IMU READMEs. Done with the aux-native and inventory parts of step 5 so the commit builds; the link exclusion is a `PinSet closed_pins` in `CoreConfig`. A saved link whose pins are not link pins of the board reads as missing (`linkstore::load()` takes the board). The IMU port check uses the I2C pool on a GPIO-matrix MCU and the pins' alternate functions elsewhere.
- [x] **Step 5:** (aux-native and inventory done in step 4; the inventory reads the generated `docs/boards/esp32s3_devkit.md` table.) Host, aux and bench consumers: superbuild and vdev add `hwcaps`, `libdrivelink` PUBLIC dependency and `find_dependency`, `aux-native` links `hwcaps` and `test_s3_target.cpp` checks the generated aux boards, `test_inventory.py` checks `inventory.py`'s reserved set against the generated `docs/boards/esp32s3_devkit.md` table (deviation: the plan named the YAML; `inventory.py` keeps its own set).
- [x] **Step 6:** Packaging and notices: `hwcaps/package.xml`, `ros_packages.py`, `package_ros.py`, `ros_check.sh`, `version.py` and its test, `libdrivelink/package.xml`, `packages.mdx`, the three `notices.json` files and the regenerated notices, `validate.py` inputs, `docs/development.md`, `hwcaps/README.md`. Also: the release count in CI and `test_apt_repo.py` (26 to 30 `.deb` files), the "five ROS packages" wording, the CLI goldens' descriptor hash (step 3's hash change), and `hwcaps` in the inputs of every check that builds core or `libdrivelink` (not `tools/hwcaps`, which only `gen`, `native` and `aux-native` read).
- [x] **Step 7:** Checks (`gen`, `native`, `aux-native`, `hil-unit`, `fw-s3`, `fw-nolog`, `host-win`, `quick`; `ros` in WSL if it runs), the S3 bare suite with the board restored and logged, the status handoff, `in review`, and the PR with `ci:full`. All ran and passed locally, `ros` included; `guide` (no Node on the PC) and `ros-deb` (Docker not running) are left to CI. Bare suite `20261210-172121-fef0a2e`: 22 pass, 1 deferred, GPIO 19 still refused.
