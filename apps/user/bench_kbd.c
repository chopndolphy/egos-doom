/*
 * bench_kbd: virtio-keyboard (SYS_KBD_GET_EVENT) input test.
 *
 * Polls sys_kbd_get_event in a tight loop and prints each Linux evdev
 * (code, value) tuple that comes back, sleeping a quantum between
 * polls so the timer tick can drive grass/virtio_kbd.c::kbd_poll_timer.
 *
 * The test exits either after N events (default 20), or if Esc (evdev
 * code 1) is released. Ctrl+C also works because the grass timer hook
 * still runs the usual "kill on ^C" path.
 *
 * Exercises:
 *   - grass/virtio_kbd.c     : virtio-input device init + polling
 *   - grass/ipc.c            : SYS_KBD_GET_EVENT handling
 *   - library/syscall/*::sys_kbd_get_event wrapper
 *
 * Usage:  bench_kbd [max_events]     (default: 20)
 */

#include "app.h"
#include "egos.h"
#include "syscall.h"
#include <stdlib.h>

#define KBD_CODE_ESC 1

int main(int argc, char **argv) {
    int max_events = 20;
    if (argc >= 2) max_events = atoi(argv[1]);
    if (max_events <= 0) max_events = 20;

    printf("bench_kbd: press up to %d keys "
           "(Esc-up or Ctrl+C to exit early)\n", max_events);

    int got = 0;
    int saw_down = 0;
    int saw_up   = 0;
    while (got < max_events) {
        ushort code = 0;
        uint   val  = 0;
        if (sys_kbd_get_event(&code, &val)) {
            const char *dir;
            if      (val == 1) { dir = "down";   saw_down++; }
            else if (val == 0) { dir = "up";     saw_up++;   }
            else               { dir = "other"; }
            printf("  evt %d: code=%u value=%u (%s)\n",
                   got + 1, (uint)code, val, dir);
            got++;
            if (code == KBD_CODE_ESC && val == 0) {
                printf("bench_kbd: Esc released, stopping early\n");
                break;
            }
        } else {
            /* No event buffered: yield to the kernel so the virtio timer
             * poll can drain new events into the grass-side ring. */
            sys_sleep(1);
        }
    }

    printf("bench_kbd: %d events captured (%d down, %d up)\n",
           got, saw_down, saw_up);
    return 0;
}
