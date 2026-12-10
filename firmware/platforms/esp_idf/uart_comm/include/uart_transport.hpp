#pragma once

#include "drivelink/link.hpp"
#include "sdkconfig.h"

namespace uart_comm {

struct UartCommConfig {
    int port_num = CONFIG_UART_COMM_PORT_NUM;
    int tx_pin = -1;
    int rx_pin = -1;
    int baud_rate = 0;
};

/// Install the UART driver and start the shared host link. Returns null on
/// driver or worker startup failure. The returned link owns the driver.
std::unique_ptr<drivelink::link::Link> openLink(const UartCommConfig& config);

} // namespace uart_comm
