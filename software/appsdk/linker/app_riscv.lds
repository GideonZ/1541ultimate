/*
 * Linker script of an app for the RISC-V.
 *
 * mk_u2a.py takes the allocated sections as the payload, and _app_start and _bss_end from the symbols. The address is
 * U2A_LOAD_ADDR in app_format.h.
 *
 * There is no __global_pointer$, because gp belongs to the firmware.
 */

OUTPUT_FORMAT("elf32-littleriscv", "elf32-littleriscv", "elf32-littleriscv")
OUTPUT_ARCH(riscv)
ENTRY(_app_start)

MEMORY
{
    app_area : ORIGIN = 0x03A00000, LENGTH = 0x00200000   /* 2 MB */
}

SECTIONS
{
    .text 0x03A00000 :
    {
        KEEP(*(.text._app_start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
        . = ALIGN(4);
    } > app_area

    .data : ALIGN(4)
    {
        *(.data .data.*)
        *(.sdata .sdata.*)
    } > app_area

    .bss : ALIGN(4)
    {
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        _bss_end = .;
    } > app_area

    /DISCARD/ : { *(.comment) *(.debug*) *(.eh_frame) *(.note*) }
}
