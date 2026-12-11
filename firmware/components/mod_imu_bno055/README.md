# mod_imu_bno055

| Source | Responsibility |
|---|---|
| [Module lifecycle](src/module.cpp) | Binds instance storage, restores calibration, publishes samples and dispatches paused actions. |
| [Register driver](src/driver.cpp) | Implements sensor initialization, mode transitions, burst reads and calibration over the [bus interface](include/mod_imu_bno055/bus.hpp). |
| [Sample state and calibration codec](src/state.cpp) | Shared by the physical module and the virtual device’s [mock IMU](../mod_mock/src/modules.cpp). |
| [ESP-IDF bus](../../platforms/esp_idf/module_adapters_idf/src/bus_idf.cpp) | Claims the I2C unit and adapts sensor transfers and delays to the [shared I²C master](../bus_master/README.md). Native module tests substitute a [fake bus](../../test/native/tests/fake_imu_bus.cpp). |

## Bus ownership and timing

Each instance binds its storage before claiming its configured I2C unit (`unit`, formerly `port`) and pins. It initializes the device, applies valid saved calibration, then selects the startup mode. The unit claim pool is shared with [bus.i2c](../mod_bus/README.md). `validBusConfig()` ([bus.hpp](include/mod_imu_bno055/bus.hpp)) checks the settings against the board: SDA and SCL must be two of its module pins, and `unit` an I2C unit of its MCU that serves them (on the S3, I2C0 or I2C1 through the GPIO matrix). A conflict reports the unit and current owner in `InitFailed`. During operation, the non-real-time owning loop accesses the driver on ticks. The configuration caller may access it after the loop acknowledges a paused action.

At the firmware’s 100 Hz FreeRTOS tick rate, the backend rounds a requested 10–20 ms timeout to 20–30 ms per driver wait. A transfer can span several waits, so that value cannot serve as a deadline for the whole tick.

## Sample publication

A tick reads one 54-byte burst into temporary storage. Only a complete, healthy read publishes new measurements, timestamped at the midpoint of the read interval. On failure, the previous measurements remain, validity clears, age advances and the instance raises its read-failure diagnostic. The next successful publication clears that diagnostic. CONFIG mode skips sampling and clears validity and availability.

Before publishing, the module applies each instance's live measurement divisors to the decoded gyro, accelerometer, linear acceleration, gravity, magnetometer and temperature. Fused orientation comes directly from the sensor. SAVE persists the divisors with the instance configuration. See [measurement scaling](../../../docs/protocol/imu.md#measurement-scaling) for the parameter contract.

See the [IMU contract](../../../docs/protocol/imu.md) for signal conventions and calibration persistence, the [native module tests](../../test/native/tests/test_imu_modules.cpp) for register sequencing and fault injection, and the [host smoke procedure](../../../host/README.md#imu-smoke-f6) for hardware checks.
