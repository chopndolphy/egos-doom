/*
 * bench_audio: virtio-snd (SYS_AUDIO_WRITE) throughput benchmark.
 *
 * Generates a short square-wave tone at a given pitch and streams it
 * to the kernel's virtio-snd TX ring one 1024-frame period at a time.
 * After every submission we yield a quantum so grass/virtio_snd.c's
 * timer hook (snd_poll_timer -> snd_tx_feed_all_inner) has a chance
 * to move bytes out of the SW ring and into the device. We report the
 * ratio of bytes the kernel accepted to bytes we offered, so you can
 * visually spot ring back-pressure.
 *
 * Exercises:
 *   - grass/virtio_snd.c                  : queue setup, TX submission
 *   - grass/virtio_snd.c::snd_write_from_user
 *   - grass/ipc.c::SYS_AUDIO_WRITE
 *   - library/syscall/*::sys_audio_write wrapper
 *
 * No floats: the tone is built as a static square wave using integer
 * half-period counting. That keeps us compatible with the soft-float
 * RV32 build and avoids pulling in libgcc FP paths we don't need.
 *
 * Usage:  bench_audio [periods] [freq_hz]
 *         defaults: ~2 seconds of 440 Hz tone.
 */

#include "app.h"
#include "egos.h"
#include "syscall.h"
#include <stdlib.h>

#define BA_MTIME_LO ((volatile unsigned int *)(CLINT_BASE + 0xBFF8))
#define BA_MTIME_HI ((volatile unsigned int *)(CLINT_BASE + 0xBFFC))
#define BA_MTIME_HZ 10000000ULL

#define BA_RATE         44100
#define BA_CHANNELS     2
#define BA_PERIOD_FRAMES 1024
#define BA_PERIOD_BYTES (BA_PERIOD_FRAMES * BA_CHANNELS * 2) /* S16 */

static ulonglong read_mtime(void) {
    uint hi, lo;
    do {
        hi = *BA_MTIME_HI;
        lo = *BA_MTIME_LO;
    } while (hi != *BA_MTIME_HI);
    return ((ulonglong)hi << 32) | lo;
}

int main(int argc, char **argv) {
    int periods = (BA_RATE / BA_PERIOD_FRAMES) * 2; /* ~2 seconds */
    int freq    = 440;
    if (argc >= 2) periods = atoi(argv[1]);
    if (argc >= 3) freq    = atoi(argv[2]);
    if (periods <= 0) periods = 1;
    if (freq    <= 0) freq    = 440;

    short *buf = (short *)malloc(BA_PERIOD_BYTES);
    if (!buf) {
        printf("bench_audio: malloc(%d) failed\n", BA_PERIOD_BYTES);
        return 1;
    }

    int half = BA_RATE / (2 * freq);
    if (half < 1) half = 1;

    printf("bench_audio: %d periods of %d S16-stereo frames @ %d Hz "
           "(tone %d Hz, half-period %d frames)\n",
           periods, BA_PERIOD_FRAMES, BA_RATE, freq, half);

    ulonglong submitted = 0;
    ulonglong accepted  = 0;
    int phase = 0;

    ulonglong t0 = read_mtime();
    for (int p = 0; p < periods; p++) {
        for (int s = 0; s < BA_PERIOD_FRAMES; s++) {
            short v = (phase < half) ? (short) 8000 : (short)-8000;
            buf[s * 2 + 0] = v;
            buf[s * 2 + 1] = v;
            phase++;
            if (phase >= 2 * half) phase = 0;
        }
        uint wrote = sys_audio_write(buf, BA_PERIOD_BYTES);
        submitted += BA_PERIOD_BYTES;
        accepted  += wrote;

        /* Let the timer tick drain the TX ring. Without this we'd always
         * find the SW ring full after a handful of periods. */
        sys_sleep(1);
    }
    ulonglong t1 = read_mtime();

    ulonglong us = (t1 - t0) * 1000000ULL / BA_MTIME_HZ;
    if (us == 0) us = 1;

    uint pct = 0;
    if (submitted > 0) pct = (uint)((accepted * 100ULL) / submitted);

    printf("bench_audio: %u us elapsed\n", (uint)us);
    printf("bench_audio: submitted %u B, accepted %u B (%u%%)\n",
           (uint)submitted, (uint)accepted, pct);

    free(buf);
    return 0;
}
