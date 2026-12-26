SECTIONS
{
    . = 0x100;
    .init   : { *(.init) }
    .text   : { *(.text*) }
    .rodata : { *(.rodata*) *(.srodata*) }
    .data   : { *(.data*) *(.sdata*) }
    .bss    : { *(.sbss*) *(.bss*) *(COMMON) }
    _stack = 0x8000;
}
ENTRY(_start)
