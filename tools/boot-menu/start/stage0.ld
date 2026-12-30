/* SPDX-License-Identifier: MIT
   stage0: the assembly first (its first bytes are the kernel header), then the menu's code and pictures, zeros up to 262144 bytes.
   It runs where it was loaded, straight from the image: anything that would need a writable place or an address table is an error. */
ENTRY(_head)
SECTIONS
{
    . = 0;
    .stage : {
        *stage0.o(.text)
        *(.text .text.*)
        . = ALIGN(8);
        *(.rodata .rodata.*)
        used = .;
        . = 262144;                      /* an error of the linker if the stage has grown beyond it */
    }
    .refused : { *(.data .data.* .bss .bss.* COMMON .got .got.* .got.plt .init_array .init_array.*) }
    ASSERT(SIZEOF(.refused) == 0, "stage0 has writable data or an address table")
    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame .eh_frame.*) *(.llvm_addrsig) }
}
