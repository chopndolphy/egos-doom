#include "doomgeneric.h"
#include "doomkeys.h"
/* Defines earth/grass like other user apps so libc/servers can talk to the kernel. */
#include "app.h"
#include "egos.h"
#include "syscall.h"

#include <stdlib.h>

/* qemu-system-riscv32 virt: MTIME typically increments at 10 MHz (see earth/cpu_timer.c). */
#define DG_MTIME_HZ 10000000ULL
#define DG_MTIME_LO ((volatile unsigned int *)(CLINT_BASE + 0xBFF8))
#define DG_MTIME_HI ((volatile unsigned int *)(CLINT_BASE + 0xBFFC))

static unsigned long long dg_read_mtime(void) {
    unsigned int hi, lo;
    do {
        hi = *DG_MTIME_HI;
        lo = *DG_MTIME_LO;
    } while (hi != *DG_MTIME_HI);
    return ((unsigned long long)hi << 32) | lo;
}

/* --------------------------------------------------------------------------
 * Low-cost FPS counter.
 *
 * The hot path in DG_DrawFrame does one mtime read, one subtract, and stores
 * the resulting tick delta into a statically-allocated circular buffer.
 * That's cheap enough to run every frame without distorting the number.
 *
 * On exit (via I_Quit -> exit() -> atexit chain), we sort the stored samples
 * and report:
 *   - total elapsed frames and seconds,
 *   - average FPS over the whole run,
 *   - 1% low FPS = average FPS of the slowest 1% of frames
 *     (i.e., mean of the longest 1% of frame durations, converted to FPS).
 *
 * The buffer is circular so that on a long session the reported 1% low
 * reflects the most recent ~DG_FPS_HIST_CAP frames (about 2 minutes at a
 * sustained 35 FPS), which is how in-game benchmarking overlays typically
 * present the metric.
 * -------------------------------------------------------------------------- */

#define DG_FPS_HIST_CAP 4096u

static unsigned long long dg_fps_prev_mtime;
static unsigned long long dg_fps_total_ticks;
static unsigned int       dg_fps_frame_count;
static unsigned int       dg_fps_hist[DG_FPS_HIST_CAP]; /* per-frame mtime-tick deltas */
static unsigned int       dg_fps_hist_size;
static unsigned int       dg_fps_hist_next;             /* circular write index */
static int                dg_fps_printed;               /* guard against double-print */

static int dg_cmp_uint(const void *a, const void *b) {
    unsigned int ua = *(const unsigned int *)a;
    unsigned int ub = *(const unsigned int *)b;
    if (ua < ub) return -1;
    if (ua > ub) return 1;
    return 0;
}

/* Convert milli-fps (FPS * 1000) into two integers so we can print with two
 * decimal places via %u.%u%u without dragging in soft-float %f. */
static void dg_format_fps(unsigned long long mfps, unsigned int *whole,
                          unsigned int *cents) {
    *whole = (unsigned int)(mfps / 1000ULL);
    *cents = (unsigned int)((mfps % 1000ULL) / 10ULL); /* 00..99 */
}

/* Non-static so i_system.c's I_Quit / I_Error can invoke it directly; see
 * comment there. The dg_fps_printed guard makes multiple calls idempotent. */
void dg_print_fps_stats(void) {
    if (dg_fps_printed) return;
    dg_fps_printed = 1;
    if (dg_fps_frame_count < 2 || dg_fps_total_ticks == 0) return;

    unsigned long long avg_mfps =
        (unsigned long long)dg_fps_frame_count * DG_MTIME_HZ * 1000ULL /
        dg_fps_total_ticks;
    unsigned long long total_ms =
        dg_fps_total_ticks * 1000ULL / DG_MTIME_HZ;

    unsigned int n = dg_fps_hist_size;
    qsort(dg_fps_hist, n, sizeof(unsigned int), dg_cmp_uint);

    /* Slowest 1% = longest frame times = tail of the sorted buffer. */
    unsigned int low_cnt = n / 100u;
    if (low_cnt < 1u) low_cnt = 1u;
    unsigned long long low_sum = 0;
    for (unsigned int i = n - low_cnt; i < n; i++)
        low_sum += dg_fps_hist[i];
    unsigned long long low_avg_ticks = low_sum / (unsigned long long)low_cnt;
    unsigned long long low_mfps =
        (low_avg_ticks > 0)
            ? (DG_MTIME_HZ * 1000ULL / low_avg_ticks)
            : 0ULL;

    unsigned int max_ticks = dg_fps_hist[n - 1];
    unsigned int max_ms    = (unsigned int)((unsigned long long)max_ticks *
                                             1000ULL / DG_MTIME_HZ);

    unsigned int avg_w, avg_c, low_w, low_c;
    dg_format_fps(avg_mfps, &avg_w, &avg_c);
    dg_format_fps(low_mfps, &low_w, &low_c);

    printf("\n[doom-fps] frames=%u  elapsed=%ums  samples=%u (cap=%u)\n",
           dg_fps_frame_count, (unsigned int)total_ms, n,
           (unsigned int)DG_FPS_HIST_CAP);
    printf("[doom-fps] avg:    %u.%u%u FPS\n",
           avg_w, avg_c / 10u, avg_c % 10u);
    printf("[doom-fps] 1%% low: %u.%u%u FPS  "
           "(mean of slowest %u frames, worst frame %u ms)\n",
           low_w, low_c / 10u, low_c % 10u, low_cnt, max_ms);
}

void DG_Init() {
    INFO("Doom controls: arrows move/turn, Ctrl fire, Space use/open");
    INFO("Doom controls: Alt strafe, Shift run, Esc menu, Enter confirm");
    /* Doom's I_Quit calls exit(), which runs atexit handlers before _exit. */
    atexit(dg_print_fps_stats);
}

void DG_DrawFrame() {
    uint nbytes = DOOMGENERIC_RESX * DOOMGENERIC_RESY * sizeof(pixel_t);
    sys_ramfb_draw((void *)DG_ScreenBuffer, nbytes);

    /* Hot-path FPS bookkeeping: one mtime read + one subtract + one store. */
    unsigned long long now = dg_read_mtime();
    if (dg_fps_prev_mtime != 0ULL) {
        unsigned long long dt = now - dg_fps_prev_mtime;
        dg_fps_frame_count++;
        dg_fps_total_ticks += dt;
        unsigned int dt32 =
            (dt > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (unsigned int)dt;
        if (dg_fps_hist_size < DG_FPS_HIST_CAP) {
            dg_fps_hist[dg_fps_hist_size++] = dt32;
        } else {
            dg_fps_hist[dg_fps_hist_next] = dt32;
            dg_fps_hist_next = (dg_fps_hist_next + 1u) % DG_FPS_HIST_CAP;
        }
    }
    dg_fps_prev_mtime = now;
}

void DG_SetWindowTitle(const char* title) {

}

uint32_t DG_GetTicksMs(void) {
    /*
     * Must advance in real time: I_GetTime / NetUpdate / TryRunTics depend on it.
     * Returning 0 caused an infinite wait in TryRunTics (maketic never grew).
     */
    unsigned long long t = dg_read_mtime();
    return (uint32_t)(t / (DG_MTIME_HZ / 1000ULL));
}

void DG_SleepMs(uint32_t ms) {
    /*
     * SYS_SLEEP counts scheduler quanta; each quantum is QUANTUM mtime ticks
     * (see grass/mlfq.c wake_time). Match DG_MTIME_HZ to qemu virt / earth timer.
     */
    unsigned long long ticks =
        (unsigned long long)ms * (DG_MTIME_HZ / 1000ULL);
    unsigned long long q = (ticks + (unsigned long long)QUANTUM - 1ULL) /
                           (unsigned long long)QUANTUM;
    if (q < 1ULL)
        q = 1ULL;
    if (q > 0xFFFFFFFFULL)
        q = 0xFFFFFFFFULL;
    sys_sleep((uint)q);
}

static unsigned char linux_key_to_doom(ushort code) {
    switch (code) {
    case 1: return KEY_ESCAPE;
    case 14: return KEY_BACKSPACE;
    case 15: return KEY_TAB;
    case 28: return KEY_ENTER;
    case 29: return KEY_FIRE;
    case 42: return KEY_RSHIFT;
    case 54: return KEY_RSHIFT;
    case 56: return KEY_LALT;
    case 57: return KEY_USE;
    case 59: return KEY_F1;
    case 60: return KEY_F2;
    case 61: return KEY_F3;
    case 62: return KEY_F4;
    case 63: return KEY_F5;
    case 64: return KEY_F6;
    case 65: return KEY_F7;
    case 66: return KEY_F8;
    case 67: return KEY_F9;
    case 68: return KEY_F10;
    case 87: return KEY_F11;
    case 88: return KEY_F12;
    case 103: return KEY_UPARROW;
    case 105: return KEY_LEFTARROW;
    case 106: return KEY_RIGHTARROW;
    case 108: return KEY_DOWNARROW;
    case 2: return '1';
    case 3: return '2';
    case 4: return '3';
    case 5: return '4';
    case 6: return '5';
    case 7: return '6';
    case 8: return '7';
    case 9: return '8';
    case 10: return '9';
    case 11: return '0';
    case 12: return '-';
    case 13: return '=';
    case 16: return 'q';
    case 17: return 'w';
    case 18: return 'e';
    case 19: return 'r';
    case 20: return 't';
    case 21: return 'y';
    case 22: return 'u';
    case 23: return 'i';
    case 24: return 'o';
    case 25: return 'p';
    case 26: return '[';
    case 27: return ']';
    case 30: return 'a';
    case 31: return 's';
    case 32: return 'd';
    case 33: return 'f';
    case 34: return 'g';
    case 35: return 'h';
    case 36: return 'j';
    case 37: return 'k';
    case 38: return 'l';
    case 39: return ';';
    case 40: return '\'';
    case 41: return '`';
    case 43: return '\\';
    case 44: return 'z';
    case 45: return 'x';
    case 46: return 'c';
    case 47: return 'v';
    case 48: return 'b';
    case 49: return 'n';
    case 50: return 'm';
    case 51: return ',';
    case 52: return '.';
    case 53: return '/';
    default:
        return 0;
    }
}

int DG_GetKey(int *pressed, unsigned char *doomKey) {
    ushort code;
    uint value;
    while (sys_kbd_get_event(&code, &value)) {
        unsigned char mapped = linux_key_to_doom(code);
        if (!mapped) {
            continue;
        }
        *pressed = (value == 1);
        *doomKey = mapped;
        return 1;
    }

    return 0;
}

/* Default location of doom1.wad on the EGOS RO treedisk; mkfs places it in
 * /home/cs6640/. Doom's IWAD search otherwise looks at $cwd and hard-coded
 * Unix paths (/usr/share/games/doom, ...), none of which exist on EGOS, so
 * launching `doom` from anywhere other than /home/cs6640 (e.g. the rwfs)
 * would I_Error("Game mode indeterminate"). Inject -iwad with the absolute
 * path unless the user already passed one. */
#define EGOS_DEFAULT_IWAD "/home/cs6640/doom1.wad"

static int has_iwad_arg(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (argv[i] && argv[i][0] == '-' &&
            (argv[i][1] == 'i' || argv[i][1] == 'I') &&
            (argv[i][2] == 'w' || argv[i][2] == 'W') &&
            (argv[i][3] == 'a' || argv[i][3] == 'A') &&
            (argv[i][4] == 'd' || argv[i][4] == 'D') &&
            argv[i][5] == '\0') {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    /* doomgeneric_Create stashes argv directly into myargv (no copy), so the
     * augmented array must outlive the whole game loop. Static storage is
     * fine; argv from the EGOS shell lives in the same process anyway. */
    static char *aug_argv[CMD_NARGS + 2];
    static char  iwad_flag[]  = "-iwad";
    static char  iwad_path[] = EGOS_DEFAULT_IWAD;

    if (!has_iwad_arg(argc, argv) && argc + 2 <= (int)(sizeof(aug_argv) / sizeof(aug_argv[0]))) {
        for (int i = 0; i < argc; i++) aug_argv[i] = argv[i];
        aug_argv[argc]     = iwad_flag;
        aug_argv[argc + 1] = iwad_path;
        argv = aug_argv;
        argc += 2;
        INFO("doom: defaulting to -iwad %s", iwad_path);
    }

    doomgeneric_Create(argc, argv);

    while (1) {
        doomgeneric_Tick();
    }
    
    return 0;
}
