/*
 * bench_fb: ramfb (SYS_RAMFB_DRAW) throughput benchmark.
 *
 * Allocates a Doom-sized (320x200 XRGB8888, 256 KiB) backbuffer on the
 * user heap, fills it with a new solid color each frame, and pushes it
 * to the framebuffer via sys_ramfb_draw N times. Reports wall-clock
 * elapsed time, achieved frames/sec, and bytes/sec (MiB/s).
 *
 * Exercises:
 *   - earth/dev_ramfb.c (ramfb_init / ramfb_draw fallback path)
 *   - grass/ipc.c::ramfb_blit_from_user (user->kernel page-walk copy)
 *   - library/syscall/syscall.c::sys_ramfb_draw wrapper
 *   - library/libc/malloc.c + sys_map_heap_page (large heap alloc)
 *
 * After the run we call sys_ramfb_reset so the splash logo comes back
 * on screen and subsequent shell output is visible on serial, not on
 * the now-garbage framebuffer.
 *
 * Usage:  bench_fb [frames]     (default: 240)
 */

#include "app.h"
#include "egos.h"
#include "syscall.h"
#include <stdlib.h>

#define BF_MTIME_LO ((volatile unsigned int *)(CLINT_BASE + 0xBFF8))
#define BF_MTIME_HI ((volatile unsigned int *)(CLINT_BASE + 0xBFFC))
#define BF_MTIME_HZ 10000000ULL

static ulonglong read_mtime(void) {
    uint hi, lo;
    do {
        hi = *BF_MTIME_HI;
        lo = *BF_MTIME_LO;
    } while (hi != *BF_MTIME_HI);
    return ((ulonglong)hi << 32) | lo;
}

#define BF_W 320
#define BF_H 200
#define BF_BPP 4
#define BF_BYTES (BF_W * BF_H * BF_BPP)

int main(int argc, char **argv) {
    int frames = 240;
    if (argc >= 2) frames = atoi(argv[1]);
    if (frames <= 0) frames = 1;

    uint *buf = (uint *)malloc(BF_BYTES);
    if (!buf) {
        printf("bench_fb: malloc(%d) failed\n", BF_BYTES);
        return 1;
    }

    printf("bench_fb: %d frames at %dx%d XRGB8888 (%d bytes/frame)\n",
           frames, BF_W, BF_H, BF_BYTES);

    ulonglong t0 = read_mtime();
    for (int f = 0; f < frames; f++) {
        /* Animate R over time so the user can visually confirm it's running. */
        uint color = ((uint)(f & 0xff) << 16) | 0x00202020u;
        for (int i = 0; i < BF_W * BF_H; i++) buf[i] = color;
        sys_ramfb_draw(buf, BF_BYTES);
    }
    ulonglong t1 = read_mtime();

    ulonglong us = (t1 - t0) * 1000000ULL / BF_MTIME_HZ;
    if (us == 0) us = 1;

    ulonglong total_bytes = (ulonglong)frames * (ulonglong)BF_BYTES;
    uint fps   = (uint)((ulonglong)frames * 1000000ULL / us);
    uint mibps = (uint)(total_bytes * 1000000ULL / us / (1024ULL * 1024ULL));

    printf("bench_fb: %u us elapsed, %u frames/s, %u MiB/s\n",
           (uint)us, fps, mibps);

    /* Restore the boot splash so subsequent terminal I/O isn't hidden
     * behind whatever color the benchmark left on screen. */
    sys_ramfb_reset();

    free(buf);
    return 0;
}
