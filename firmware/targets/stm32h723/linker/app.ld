ENTRY(Reset_Handler)

INCLUDE stm32h723_memory.ld

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH_APP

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
  } >FLASH_APP

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH_APP

  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } >FLASH_APP

  .ARM :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH_APP

  .preinit_array :
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } >FLASH_APP

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } >FLASH_APP

  .fini_array :
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } >FLASH_APP

  /* Main stack at the bottom of DTCM growing down toward 0x20000000 so overflow
     does not corrupt .data/.bss; overflowing below 0x20000000 fails exception
     stacking and locks up the core until IWDG reset (no crash record). */
  .main_stack (NOLOAD) :
  {
    . = ALIGN(8);
    _sstack = .;
    . = . + __APP_STACK_SIZE;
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
  } >DTCM AT> FLASH_APP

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

  .axisram_bss (NOLOAD) :
  {
    . = ALIGN(8);
    _s_axisram_bss = .;
    *(.axisram_bss*)
    . = ALIGN(8);
    _e_axisram_bss = .;
    PROVIDE(end = .);
    PROVIDE(_end = .);
  } >AXISRAM

  _si_dma_data = LOADADDR(.dma_data);
  .dma_data :
  {
    . = ALIGN(32);
    _s_dma_data = .;
    *(.dma_data*)
    . = ALIGN(32);
    _e_dma_data = .;
  } >D2_DMA AT> FLASH_APP

  .dma_bss (NOLOAD) :
  {
    . = ALIGN(32);
    _s_dma_bss = .;
    *(.dma_bss*)
    . = ALIGN(32);
    _e_dma_bss = .;
  } >D2_DMA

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

  .sram4_bdma (NOLOAD) :
  {
    . = ALIGN(32);
    *(.sram4_bdma*)
    . = ALIGN(32);
  } >SRAM4_BDMA
}
