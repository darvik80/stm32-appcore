/* Linker script for STM32F407VET6: 512K flash (384K code + 128K Sector 7 config), 128K SRAM,
   64K CCM RAM. */

ENTRY(Reset_Handler)

_estack = ORIGIN(RAM) + LENGTH(RAM);

MEMORY
{
  FLASH  (rx)  : ORIGIN = 0x08000000, LENGTH = 384K
  CONFIG (r)   : ORIGIN = 0x08060000, LENGTH = 128K
  RAM    (xrw) : ORIGIN = 0x20000000, LENGTH = 128K
  CCMRAM (rw)  : ORIGIN = 0x10000000, LENGTH = 64K
}

_config_flash_start = ORIGIN(CONFIG);
_config_flash_size  = LENGTH(CONFIG);

SECTIONS
{

  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector))
    . = ALIGN(4);
  } > FLASH

  .text :
  {
    . = ALIGN(4);
    *(.text)
    *(.text*)
    *(.rodata)
    *(.rodata*)
    KEEP(*(.applet_info))
    . = ALIGN(4);
  } > FLASH

  /* Static constructors are called by Reset_Handler before main(). */
  .init_array :
  {
    . = ALIGN(4);
    __ctors_start__ = .;
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    __ctors_end__ = .;
    . = ALIGN(4);
  } > FLASH

  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } > FLASH

  .ARM.exidx :
  {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } > FLASH

  .data :
  {
    . = ALIGN(4);
    _sdata = .;
    *(.data)
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH

  _sidata = LOADADDR(.data);

  /* Core-coupled RAM (64 KiB, CPU-only: no DMA, no code fetch). Zeroed at
   * boot before static constructors run. Holds large non-DMA buffers so main
   * SRAM stays free for the runtime heap and DMA rings. Declared before .bss
   * so the lwIP pool sections below are claimed here, not by *(..bss*).
   *
   * The lwIP memp pools (PBUF_POOL and the PCB/TCP_SEG/ARP blocks) are
   * CPU-only: RX frames are copied into them with memcpy and TX pbufs are
   * COBS-encoded into the link's own buffer, while the SPI DMA staging rings
   * live in .dma_bss. */
  .ccmram (NOLOAD) :
  {
    . = ALIGN(4);
    _sccmram = .;
    *(.ccmram)
    *(.ccmram*)
    *(.bss.memp_memory_*)
    *(.bss.memp_tab_*)
    . = ALIGN(4);
    _eccmram = .;
  } > CCMRAM

  .bss (NOLOAD) :
  {
    . = ALIGN(4);
    _sbss = .;
    *(.bss)
    *(.bss*)
    /* DMA buffers whose owners sit in CCM RAM (DMA cannot reach it). */
    *(.dma_bss)
    *(.dma_bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM

  /* Heap and the reserved area above it. The heap (newlib malloc via _sbrk in
   * firmware/src/board/retarget.c) grows from _end up to __heap_end and never goes
   * beyond it. The ISR stack and the painted free area start at __heap_end. */
  ._user_heap_stack (NOLOAD) :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + 0x2000;          /* heap: 8 KiB reserve (every applet is resident) */
    PROVIDE(__heap_end = .);
    . = . + 0x800;           /* 2 KiB minimum for the ISR stack */
    . = ALIGN(8);
  } > RAM

  /DISCARD/ :
  {
    *(.comment)
    *(.note.GNU-stack)
  }
}
