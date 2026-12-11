ENTRY(Reset_Handler)

INCLUDE stm32h723_memory.ld

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH_LOADER

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
    _etext = .;
  } >FLASH_LOADER

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH_LOADER

  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } >FLASH_LOADER

  .ARM :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH_LOADER

  .preinit_array :
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } >FLASH_LOADER

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } >FLASH_LOADER

  .fini_array :
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } >FLASH_LOADER

  /* Main stack at the bottom of DTCM growing down toward 0x20000000. */
  .main_stack (NOLOAD) :
  {
    . = ALIGN(8);
    _sstack = .;
    . = . + __LOADER_STACK_SIZE;
    . = ALIGN(8);
    _estack = .;
  } >DTCM

  _sidata = LOADADDR(.data);
  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } >DTCM AT> FLASH_LOADER

  .bss (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
    __bss_end__ = _ebss;
  } >DTCM

  .sram4_handoff (NOLOAD) :
  {
    _s_sram4_handoff = .;
    . = . + __SRAM4_HANDOFF_RESERVED;
    _e_sram4_handoff = .;
  } >SRAM4_RET

  .sram4_retained (NOLOAD) :
  {
    . = ALIGN(8);
    _s_sram4_retained = .;
    *(.sram4_retained*)
    . = ALIGN(8);
    _e_sram4_retained = .;
  } >SRAM4_RET
  ASSERT(ADDR(.sram4_retained) >= ORIGIN(SRAM4_RET) + __SRAM4_HANDOFF_RESERVED,
         ".sram4_retained overlaps HandoffBlock / ECC flush word")
}
