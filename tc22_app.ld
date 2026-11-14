/* Application Linker Script for Geeboon TC22 (GD32F103 / STM32F103 Cortex-M3)
 * Flash base: 0x0800C000 (after 48 KB GEEBOON-MSD bootloader)
 * Flash image: 369,152 bytes to 0x08066200, including StyleColorAddr @
 * 0x08040900 and picbinaddr @ 0x08040A00 (153,600 bytes).
 * SRAM base:  0x20000000 (stock data/zero regions end at 0x20003B08;
 *             linker-placed .data/.bss start at 0x20003B80, stock initial MSP 0x20003F08)
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x0800C000, LENGTH = 0x5A200
    RAM   (rwx) : ORIGIN = 0x20003B80, LENGTH = 0x388
}

_estack = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS
{
    .isr_vector :
    {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
        . = ALIGN(4);
    } > FLASH

    .rom_assets :
    {
        KEEP(*(SORT(.rom_assets.*)))
        KEEP(*(.rom_assets))
        . = ALIGN(4);
    } > FLASH

    .text :
    {
        . = ALIGN(4);
        *(.text)
        *(.text*)
        *(.rodata)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > FLASH

    _sidata = LOADADDR(.data);

    .style_assets 0x08040900 :
    {
        KEEP(*(.style_assets))
    } > FLASH

    .bg_image 0x08040A00 :
    {
        KEEP(*(.bg_image))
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
        PROVIDE(end = _ebss);
    } > RAM

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
    }
    ASSERT(_ebss + 0x200 <= _estack, "Less than 512 bytes reserved for MSP")
}
