#pragma once

// Bench wiring, the same GPIOs on both devkits (README.md, "Wiring").

#include "driver/gpio.h"

namespace spike::pins {

// SPI2 (FSPI) on its IOMUX pins, so high clocks bypass the GPIO matrix.
inline constexpr gpio_num_t kCs = GPIO_NUM_10;
inline constexpr gpio_num_t kMosi = GPIO_NUM_11;
inline constexpr gpio_num_t kSclk = GPIO_NUM_12;
inline constexpr gpio_num_t kMiso = GPIO_NUM_13;

// I2C pair A (master I2C0 <-> slave I2C0) and pair B (master I2C0 outputs
// <-> slave I2C1), point to point.
inline constexpr gpio_num_t kSdaA = GPIO_NUM_8;
inline constexpr gpio_num_t kSclA = GPIO_NUM_9;
inline constexpr gpio_num_t kSdaB = GPIO_NUM_4;
inline constexpr gpio_num_t kSclB = GPIO_NUM_5;

// Slave -> master: a pulse at each sample instant.
inline constexpr gpio_num_t kMarker = GPIO_NUM_14;

} // namespace spike::pins
