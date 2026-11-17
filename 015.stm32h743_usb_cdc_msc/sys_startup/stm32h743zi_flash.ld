/* ---------------------------------------------------------------------------
 * STM32H743ZIT6 - 2 MB flash / 1 MB RAM (鹿小班 LXB743ZI-P1 core board)
 *
 * Code + read-only data live in FLASH (0x08000000).
 * .data/.bss/heap/stack live in DTCMRAM (0x20000000, 128 KB) - zero-wait-state
 * tightly-coupled memory, fastest option for the CPU, and large enough here:
 * this build uses about 39 KB of it (see the size report after linking).
 *
 * NOTE - no DMA in this firmware:
 *   SDMMC1 is driven through the polling HAL API (the CPU moves data via the
 *   FIFO) and OTG_FS runs in slave/FIFO mode, so no bus master writes RAM
 *   behind the D-Cache and no cache maintenance is needed anywhere. That is
 *   also why buffers may stay in DTCM, which the SDMMC IDMA cannot reach.
 *
 *   The .dma_buf section is kept (currently empty) so that a future
 *   DMA-enabled driver has a place for 32-byte aligned AXI-SRAM buffers.
 * -------------------------------------------------------------------------*/

ENTRY(Reset_Handler)

MEMORY
{
  ITCMRAM (xrw) : ORIGIN = 0x00000000, LENGTH = 64K
  FLASH   (rx)  : ORIGIN = 0x08000000, LENGTH = 2048K
  DTCMRAM (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
  RAM_D1  (xrw) : ORIGIN = 0x24000000, LENGTH = 512K
  RAM_D2  (xrw) : ORIGIN = 0x30000000, LENGTH = 288K
  RAM_D3  (xrw) : ORIGIN = 0x38000000, LENGTH = 64K
}

/* Stack grows down from the end of DTCMRAM */
_estack         = ORIGIN(DTCMRAM) + LENGTH(DTCMRAM);
_Min_Heap_Size  = 0x800;   /* 2 KB  */
_Min_Stack_Size = 0x1000;  /* 4 KB  */

SECTIONS
{
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } >FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    . = ALIGN(4);
    *(.text*)
    . = ALIGN(4);
    *(.glue_7)
    *(.glue_7t)
    *(.eh_frame)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
    _etext = .;
  } >FLASH

  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)
    *(.rodata*)
    . = ALIGN(4);
  } >FLASH

  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array :
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array*))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } >FLASH

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } >FLASH

  .fini_array :
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array*))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } >FLASH

  /* Initialised data: loaded from FLASH, runs in DTCMRAM */
  _sidata = LOADADDR(.data);
  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    *(.RamFunc)
    *(.RamFunc*)
    . = ALIGN(4);
    _edata = .;
  } >DTCMRAM AT> FLASH

  .bss :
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
  } >DTCMRAM

  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >DTCMRAM

  /* Reserved for future DMA buffers - AXI SRAM, NOLOAD, 32-byte aligned.
   * Use with __attribute__((section(".dma_buf"), aligned(32))). */
  .dma_buf (NOLOAD) :
  {
    . = ALIGN(32);
    __sdma_buf = .;
    *(.dma_buf)
    *(.dma_buf*)
    . = ALIGN(32);
    __edma_buf = .;
  } >RAM_D1

  .ARM.attributes 0 : { *(.ARM.attributes) }
}
