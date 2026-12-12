# ESP-IDF module adapters

The main S3 firmware links these implementations of the shared module hardware
interfaces. The auxiliary S3 images link the low-level [motor](../motor_hal/README.md),
[encoder](../rotary_encoder_hal/README.md) and [servo](../servo_hal/README.md) HALs
directly.

- `motor_hw_idf.cpp` and `servo_hw_idf.cpp` adapt the HALs to the modules'
  output and feedback interfaces. The modules own their lifecycle and safety
  rules. Each open passes the unit the layout names (and a servo's LEDC
  timer) to the HAL, whose pool keeps it as an owned slot (D-87); a pool
  never picks a unit.
- `bus_idf.cpp` adapts the [I2C master](../bus_master_idf/README.md) to the
  BNO055 register interface. It preserves the GPIO allowlist and shares the
  I2C unit claim pool with the auxiliary I2C bus.
- `reset_line_idf.cpp` implements the optional open-drain auxiliary reset line.
