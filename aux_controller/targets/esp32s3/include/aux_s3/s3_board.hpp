#pragma once

/// What an S3 aux board file gives: the common `Board` (transport, node id,
/// straps, pin table, pools, limits) plus the S3 transport's own pin numbers
/// and the I2C clock the exchange-start estimate assumes. Pure: board files
/// and this header build natively for the aux-native tests.

#include <cstdint>

#include "drivelink/aux_common/board.hpp"

namespace aux_s3 {

/// The SPI slave on SPI2 (FSPI). On its IOMUX pins (CS 10, MOSI 11, SCLK 12,
/// MISO 13) the slave runs at the highest clocks.
struct SpiPins {
    uint8_t cs = 0;
    uint8_t mosi = 0;
    uint8_t sclk = 0;
    uint8_t miso = 0;
    /// SPI mode 0..3; it must match DriveLink's `bus.spi` `spi_mode`.
    uint8_t mode = 0;
};

/// The register-level I2C slave.
struct I2cPins {
    uint8_t sda = 0;
    uint8_t scl = 0;
    /// The controller: 0 or 1.
    uint8_t port = 0;
    /// DriveLink's `bus.i2c` `clock_hz`: the exchange-start estimate counts
    /// bit times at this clock.
    uint32_t clock_hz = 400000;
};

struct S3Board {
    const char *name = "";
    drivelink::aux_common::Board board;
    /// Used when `board.transport` is SPI.
    SpiPins spi;
    /// Used when `board.transport` is I2C.
    I2cPins i2c;
};

} // namespace aux_s3
