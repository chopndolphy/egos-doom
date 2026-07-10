/*
 * bench_heap: demand-mapped heap (SYS_MAP_HEAP_PAGE / _sbrk) benchmark.
 *
 * Doom's zone allocator touches a lot of pages the first time it runs, so
 * we want numbers for (a) how fast newlib malloc + _sbrk can grow the
 * heap and (b) how fast newly-mapped pages are when we actually fault on
 * them. This benchmark measures both.
 *
 * Phase 1: malloc a chain of blocks totaling `TOTAL_BYTES` without
 *          touching them. This exercises malloc's free-list bookkeeping
 *          but (thanks to our demand-paged _sbrk) does *not* necessarily
 *          fault every page in yet.
 *
 * Phase 2: touch the first byte of every PAGE_SIZE page in every block.
 *          Each previously-untouched page triggers a page fault that
 *          grass routes to kproc_syscall::SYS_MAP_HEAP_PAGE, so this
 *          phase times actual mapping cost.
 *
 * Phase 3: write a small pattern into every block (no new mappings) as
 *          a sanity check that the heap memory is coherent.
 *
 * Exercises:
 *   - library/libc/malloc.c::_sbrk
 *   - grass/ipc.c::SYS_MAP_HEAP_PAGE
 *   - grass/proc.c + MMU page-table plumbing
 *
 * Usage:  bench_heap [total_kb] [block_kb]
 *         defaults: 512 KiB total, 4 KiB blocks (128 allocations).
 */

#include "app.h"
#include "egos.h"
#include "syscall.h"
#include <stdlib.h>
#include <string.h>

#define BH_MTIME_LO ((volatile unsigned int *)(CLINT_BASE + 0xBFF8))
#define BH_MTIME_HI ((volatile unsigned int *)(CLINT_BASE + 0xBFFC))
#define BH_MTIME_HZ 10000000ULL

static ulonglong read_mtime(void) {
    uint hi, lo;
    do {
        hi = *BH_MTIME_HI;
        lo = *BH_MTIME_LO;
    } while (hi != *BH_MTIME_HI);
    return ((ulonglong)hi << 32) | lo;
}

#define BH_MAX_BLOCKS 512

int main(int argc, char **argv) {
    int total_kb = 512;
    int block_kb = 4;
    if (argc >= 2) total_kb = atoi(argv[1]);
    if (argc >= 3) block_kb = atoi(argv[2]);
    if (total_kb <= 0) total_kb = 512;
    if (block_kb <= 0) block_kb = 4;

    uint block_bytes = (uint)block_kb * 1024u;
    int  nblocks     = (total_kb + block_kb - 1) / block_kb;
    if (nblocks > BH_MAX_BLOCKS) nblocks = BH_MAX_BLOCKS;

    printf("bench_heap: %d blocks x %u B = %u B total\n",
           nblocks, block_bytes, (uint)nblocks * block_bytes);

    char *blocks[BH_MAX_BLOCKS];

    /* Phase 1: allocation-only. */
    ulonglong t0 = read_mtime();
    for (int i = 0; i < nblocks; i++) {
        blocks[i] = (char *)malloc(block_bytes);
        if (blocks[i] == 0) {
            printf("bench_heap: malloc failed at block %d\n", i);
            nblocks = i;
            break;
        }
    }
    ulonglong t1 = read_mtime();

    /* Phase 2: touch first byte of every page in every block; each first
     * touch triggers SYS_MAP_HEAP_PAGE. */
    ulonglong t2_start = read_mtime();
    ulonglong pages_touched = 0;
    for (int i = 0; i < nblocks; i++) {
        for (uint off = 0; off < block_bytes; off += PAGE_SIZE) {
            blocks[i][off] = (char)(i ^ off);
            pages_touched++;
        }
    }
    ulonglong t2 = read_mtime();

    /* Phase 3: rewrite already-mapped memory (should be MUCH faster per B). */
    ulonglong t3_start = read_mtime();
    for (int i = 0; i < nblocks; i++) {
        memset(blocks[i], (int)(i & 0xff), block_bytes);
    }
    ulonglong t3 = read_mtime();

    ulonglong alloc_us = (t1 - t0) * 1000000ULL / BH_MTIME_HZ;
    ulonglong fault_us = (t2 - t2_start) * 1000000ULL / BH_MTIME_HZ;
    ulonglong rewr_us  = (t3 - t3_start) * 1000000ULL / BH_MTIME_HZ;
    if (alloc_us == 0) alloc_us = 1;
    if (fault_us == 0) fault_us = 1;
    if (rewr_us  == 0) rewr_us  = 1;

    printf("bench_heap: phase1 (malloc x%d) : %u us\n",
           nblocks, (uint)alloc_us);
    printf("bench_heap: phase2 (first touch): %u us over %u pages "
           "(%u us/page)\n",
           (uint)fault_us, (uint)pages_touched,
           (uint)(fault_us / (pages_touched ? pages_touched : 1)));
    printf("bench_heap: phase3 (memset)     : %u us\n",
           (uint)rewr_us);

    for (int i = 0; i < nblocks; i++) free(blocks[i]);
    return 0;
}
