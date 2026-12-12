  .syntax unified
  .cpu cortex-m7
  .fpu fpv5-d16
  .thumb

.global g_pfnVectors
.global Reset_Handler
.extern NMI_Handler
.extern HardFault_Handler
.extern MemManage_Handler
.extern BusFault_Handler
.extern UsageFault_Handler
.extern Default_Handler

.section .text.Reset_Handler
  .weak Reset_Handler
  .type Reset_Handler, %function
Reset_Handler:
  /* Mask inherited interrupts (e.g. ROM DFU -s entry) before touching SP or SRAM4. */
  cpsid i
  ldr   sp, =_estack

  /* DFU magic / POR-BOR SRAM4 check / non-reset normalization runs FIRST. */
  bl    loaderEarlyCheck

  /* Copy .data from flash to DTCM. */
  ldr   r0, =_sdata
  ldr   r1, =_edata
  ldr   r2, =_sidata
  movs  r3, #0
  b     LoopCopyDataInit

CopyDataInit:
  ldr   r4, [r2, r3]
  str   r4, [r0, r3]
  adds  r3, r3, #4

LoopCopyDataInit:
  adds  r4, r0, r3
  cmp   r4, r1
  bcc   CopyDataInit

  /* Zero .bss in DTCM. */
  ldr   r2, =_sbss
  ldr   r4, =_ebss
  movs  r3, #0
  b     LoopFillZerobss

FillZerobss:
  str   r3, [r2]
  adds  r2, r2, #4

LoopFillZerobss:
  cmp   r2, r4
  bcc   FillZerobss

  bl    __libc_init_array
  bl    main
LoopForever:
  b     LoopForever
.size Reset_Handler, .-Reset_Handler

.section .text.Default_Handler_Fallback,"ax",%progbits
  .type Default_Handler_Fallback, %function
  .thumb_func
Default_Handler_Fallback:
  b     Default_Handler
.size Default_Handler_Fallback, .-Default_Handler_Fallback

.section .isr_vector,"a",%progbits
  .type g_pfnVectors, %object
g_pfnVectors:
  .word _estack
  .word Reset_Handler
  .word NMI_Handler
  .word HardFault_Handler
  .word MemManage_Handler
  .word BusFault_Handler
  .word UsageFault_Handler
  .word 0
  .word 0
  .word 0
  .word 0
  .word SVC_Handler
  .word DebugMon_Handler
  .word 0
  .word PendSV_Handler
  .word SysTick_Handler
.size g_pfnVectors, .-g_pfnVectors

  .weak SVC_Handler
  .thumb_set SVC_Handler,Default_Handler_Fallback
  .weak DebugMon_Handler
  .thumb_set DebugMon_Handler,Default_Handler_Fallback
  .weak PendSV_Handler
  .thumb_set PendSV_Handler,Default_Handler_Fallback
  .weak SysTick_Handler
  .thumb_set SysTick_Handler,Default_Handler_Fallback
