# DriveLink firmware

DriveLink builds main-controller firmware targets under `targets/`:

- [`targets/esp32s3/`](targets/esp32s3/) — ESP-IDF project (`main.cpp` and [startup rules](targets/esp32s3/main/CLAUDE.md)).
- [`targets/stm32h723/`](targets/stm32h723/) — Bare-metal CMake target (`README.md`, sector-0 loader + FreeRTOS app) built on shared platform code in [`platforms/stm32/`](platforms/stm32/README.md).

Adding a target is documented in [docs/adding-a-target.md](../docs/adding-a-target.md).

## Components

| Component | Owns |
|---|---|
| [core](components/core/README.md) | Module lifecycle, loop execution, device configuration, safety and device services. |
| [core_os](components/core_os/README.md) | Platform interfaces, shared FreeRTOS tasks and synchronization, and native backends. |
| [link](components/link/README.md) | RX dispatch, command buffers and TX stream slots. Shared codecs and frame scanning live in [protocol](../protocol/README.md). |
| [uart_comm](platforms/esp_idf/uart_comm/README.md) | ESP-IDF UART byte transport for the host link. |
| [diag](components/diag/README.md) | Diagnostic records, counters and reporting to the host. |
| [rtos_util](components/rtos_util/README.md) | FreeRTOS task, timer and delay helpers. |
| [bus_master](components/bus_master/README.md) | Separate I2C and SPI master interfaces for shared firmware. |
| [mod_bus](components/mod_bus/README.md) | Auxiliary bus timing, node attachment and I2C recovery policy. |
| [mod_motor](components/mod_motor/README.md) | Motor actuator, encoder feedback and cascade controller module types. |
| [motor_hal](platforms/esp_idf/motor_hal/README.md) | MCPWM peripheral allocation and motor output. |
| [mod_servo](components/mod_servo/README.md) | Positional RC PWM servo actuator module type (`actuator.servo_pwm`). |
| [servo_hal](platforms/esp_idf/servo_hal/README.md) | LEDC peripheral pool and 14-bit servo PWM output. |
| [rotary_encoder_hal](platforms/esp_idf/rotary_encoder_hal/README.md) | PCNT peripheral allocation and quadrature counting. |
| [pid](components/pid/README.md) | Header-only PID kernel used by the controller. |
| [cascade](components/cascade/README.md) | Cascade control logic of `controller.cascade_pid`, shared with the aux controller. |
| [velocity_estimator](components/velocity_estimator/README.md) | Encoder velocity estimator, shared with the aux controller. |
| [mod_imu_bno055](components/mod_imu_bno055/README.md) | BNO055 sensor integration and calibration. |
| [mod_mock](components/mod_mock/README.md) | Mock module types shared with the virtual device. |

## Configuration

| Change | Source of truth |
|---|---|
| UART port, queue depths or task stacks | The owning component's Kconfig, for example [uart_comm/Kconfig](platforms/esp_idf/uart_comm/Kconfig). |
| Wire message or stream channel ID | [Protocol registry](../protocol/defs/registry.yaml). |
| Serial link rate and pins, capacity limits, diagnostic timing, device loop rates, persistent module parameters or layout | Device configuration, edited over UART and saved to NVS. See the [core configuration contract](../docs/protocol/core.md). |

## Build, test and release

Use the [development commands](../docs/development.md#commands) for source builds, the [validation matrix](../docs/development.md#validation-toolsvalidatepy) for automated checks, and the [firmware test rules](test/CLAUDE.md) and [bench procedure](../docs/bench.md) for physical checks.

For a release image, use the flashing instructions in the package’s `README.txt`. The [firmware packager](../tools/package_fw.py) generates the commands for the image layout and identifies which flashing methods preserve NVS. See the [version convention](../docs/development.md#version-version) for the embedded app version.

Regenerate firmware notices from the repository root:

```bash
python host/gui/notices/gen_notices.py --write --manifest firmware/targets/esp32s3/notices/notices.json --output firmware/targets/esp32s3/notices/THIRD_PARTY_NOTICES.txt
python host/gui/notices/gen_notices.py --write --manifest firmware/targets/stm32h723/notices/notices.json --output firmware/targets/stm32h723/notices/THIRD_PARTY_NOTICES.txt
```
