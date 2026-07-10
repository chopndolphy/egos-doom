/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: system support for C library function malloc()
 */

#include "egos.h"
#ifndef KERNEL
#include "syscall.h"
#endif

/* Heap start and end are defined in library/elf/{egos/app}.lds. */
extern char __heap_start, __heap_end;
static char* brk = &__heap_start;

/* malloc() and free() are linked from the compiler's C library;
 * malloc() and free() manage the memory region [&__heap_start, brk).
 * If malloc() finds it too small, malloc() will call _sbrk() to increase brk.
 */

char* _sbrk(int size) {
    if (size < 0)
        return (char*)-1;
    if (size == 0)
        return brk;

    char* old_brk = brk;
    char* new_brk = brk + size;
    if (new_brk > (char*)&__heap_end) {
        printf("_sbrk: heap grows too large\n\r");
        *(int*)(0) = 1; /* Trigger a memory exception. */
    }

#ifndef KERNEL
    {
        unsigned old_u = (unsigned)(unsigned long)old_brk;
        unsigned new_u = (unsigned)(unsigned long)new_brk;
        unsigned first_va = old_u & ~(PAGE_SIZE - 1);
        unsigned last_va = (new_u - 1) & ~(PAGE_SIZE - 1);
        for (unsigned va = first_va; va <= last_va; va += PAGE_SIZE)
            sys_map_heap_page(va >> 12);
    }
#endif
    brk = new_brk;
    return old_brk;
}
