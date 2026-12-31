/* SPDX-License-Identifier: Apache-2.0 */
ENTRY(reset)
SECTIONS {
 . = 0x10000000;
 .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) }
 . = 0x38000000;
 .data : { *(.data*) }
 .bss : { *(.bss*) *(COMMON) }
}
