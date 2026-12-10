# ESP-IDF UART transport

`uart_comm::openLink(config)` configures the UART and returns the running
[shared link](../../../components/link/README.md). The caller supplies the pins
and rate from the [link settings](../../../../docs/protocol/core.md#link-settings-and-trial).
Check for a null result before using the link. The returned link owns the
transport and stops its workers before deleting the driver.

The UART event queue wakes RX and reports driver errors. The link pulls bytes
from the driver ring buffer and keeps buffered input after errors. TX drains
with `uart_wait_tx_done`.

[Kconfig](Kconfig) sets the port, payload limit, queues, task stacks and
priorities, and RX timeout. The port defaults to UART1. The
[ESP32-S3 project](../../../targets/esp32s3/sdkconfig.defaults) selects UART0 on
the bench. Keep the TX ring above one full frame to avoid a write stalling for
ring space. The [standalone HIL app](../../../test/uart_comm/) builds this same
transport and shared link with its own settings.
