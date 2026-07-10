OUTPUT_ARCH("riscv")

ENTRY(app_entry)

MEMORY
{
    /*
     * 1 MiB total app image below APPS_ARG (0x80300000). Originally 448K
     * code / 576K data; adding the OPL3 music stack (Nuked OPL3 emulator +
     * i_oplmusic) needed more room for both .text AND .bss/.rodata, so we
     * rebalance to 512K each. Doom is now built with -Os (see
     * doomgeneric/Makefile.egos) so .text shrinks to fit comfortably.
     */
    code (rx) : ORIGIN = 0x80200000, LENGTH = 0x00080000
    data (rw) : ORIGIN = 0x80280000, LENGTH = 0x00080000
}

PHDRS
{
    code PT_LOAD;
    data PT_LOAD;
}

SECTIONS
{
    .text : ALIGN(8) {
        *(.text .text.*)
    } >code :code

    .rodata : ALIGN(8) {
        *(.rdata)
        *(.rodata .rodata.*)
        . = ALIGN(8);
        *(.srodata .srodata.*)
    } >data :data

    .data : ALIGN(8) {
        *(.data .data.*)
        . = ALIGN(8);
        *(.sdata .sdata.* .sdata2.*)
    } >data :data

    .bss (NOLOAD): ALIGN(8) {
        *(.sbss*)
        *(.bss .bss.*)
        *(COMMON)
    } >data :data

    /* Heap VMA is disjoint from image; keep in sync with USER_HEAP_* in library/egos.h */
    PROVIDE(__heap_start = 0x80400000);
    PROVIDE(__heap_end = 0x81C00000);
}
