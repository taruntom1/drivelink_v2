# STM32 core_os

The H723 uses the shared FreeRTOS task and synchronization code. The
single-core task hook accepts core 0 and no affinity. Stacks are specified
in bytes in shared code and converted to FreeRTOS words at the platform
boundary. The H723 app links malloc and free to the FreeRTOS heap in AXI
SRAM, providing a single budget for Link buffers and task stacks.

TIM6 provides a 1 MHz timebase without using board pins. The interrupt
extends its 16-bit counter, and readers include any wrap pending in the
update flag. Interrupts must run at least once per 65.536 ms. The clock
enables the DWT cycle counter for fine measurements independently of the
microsecond timebase. Keep flash operations and long interrupt masks off
this path. M7b owns the periodic task timers, KV and the watchdog supervisor.
