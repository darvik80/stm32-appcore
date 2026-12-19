/* Linker script for STM32H743VIT6: 2 MiB flash, last 128 KiB sector reserved
 * for DeviceSecrets and FlashConfig. AXI SRAM holds .data/.bss/DMA/heap.
 * SRAM1/2/3 (288 KiB) and SRAM4 (64 KiB) stay unused. DTCM holds the CPU-only
 * buffers that live in CCMRAM on the F407 image. ITCM is 64 KiB. */

ENTRY(Reset_Handler)

_estack = ORIGIN(RAM) + LENGTH(RAM);

MEMORY
{
  FLASH  (rx)  : ORIGIN = 0x08000000, LENGTH = 1920K
  CONFIG (r)   : ORIGIN = 0x081E0000, LENGTH = 128K
  RAM    (xrw) : ORIGIN = 0x24000000, LENGTH = 512K
  CCMRAM (rw)  : ORIGIN = 0x20000000, LENGTH = 128K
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

  /* DTCM is CPU-only, the same role CCMRAM has on the F407. DMA buffers stay
   * in AXI SRAM below. */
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
    *(.dma_bss)
    *(.dma_bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM

  ._user_heap_stack (NOLOAD) :
  {
    . = ALIGN(8);
    PROVIDE(end = .);
    PROVIDE(_end = .);
    . = . + 0x2000;
    PROVIDE(__heap_end = .);
    . = . + 0x800;
    . = ALIGN(8);
  } > RAM

  /DISCARD/ :
  {
    *(.comment)
    *(.note.GNU-stack)
  }
}
