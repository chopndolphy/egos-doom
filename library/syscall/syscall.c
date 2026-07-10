/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: the system call interface for applications
 */

#include "egos.h"
#include "syscall.h"

static struct syscall* sc = (struct syscall*)SYSCALL_ARG;

static inline void trap() {
#ifndef ECALL
    uint hartid;
    asm("csrr %0, mhartid" : "=r"(hartid));
    *(volatile uint *)CLINT_MSIP(hartid) = 1;

    while(sc->status == PENDING); // loop until the syscall is handled
#else
    asm("ecall");
    while(sc->status == PENDING); // loop until the syscall is handled
#endif
}

void sys_send(int receiver, char* msg, uint size) {
    sc->type     = SYS_SEND;
    sc->receiver = receiver;
    sc->status = PENDING;
    memcpy(sc->content, msg, size);
    trap();
}

void sys_recv(int from, int* sender, char* buf, uint size) {
    sc->type   = SYS_RECV;
    sc->sender = from;
    sc->status = PENDING;
    trap();
    memcpy(buf, sc->content, size);
    if (sender) *sender = sc->sender;
}


/* [lab4-ex1]
 * Implement this wrapper function (to be invoked by user-level applications).
 * The function should trigger a trap into the kernel, marking this proc
 * as a sleeping process for `quantums` units of time.
 */
void sys_sleep(uint quantums) {
    sc->type = SYS_SLEEP;
    sc->status = PENDING;
    sc->value[0] = quantums;
    trap();
}

void sys_ramfb_draw(void *pixels, uint nbytes) {
    sc->type     = SYS_RAMFB_DRAW;
    sc->status   = PENDING;
    sc->value[0] = (uint)(uint*)pixels;
    sc->value[1] = nbytes;
    trap();
}

void sys_ramfb_reset(void) {
    sc->type   = SYS_RAMFB_RESET;
    sc->status = PENDING;
    trap();
}

#ifndef KERNEL
void sys_map_heap_page(uint vpage_no) {
    sc->type     = SYS_MAP_HEAP_PAGE;
    sc->status   = PENDING;
    sc->value[0] = vpage_no;
    trap();
}
#endif

int sys_kbd_get_event(ushort *code, uint *value) {
    sc->type = SYS_KBD_GET_EVENT;
    sc->status = PENDING;
    trap();
    if (!sc->value[0]) {
        return 0;
    }
    if (code) {
        *code = (ushort)sc->value[1];
    }
    if (value) {
        *value = sc->value[2];
    }
    return 1;
}

uint sys_audio_write(void *pcm, uint nbytes) {
    sc->type = SYS_AUDIO_WRITE;
    sc->status = PENDING;
    sc->value[0] = (uint)(uint *)pcm;
    sc->value[1] = nbytes;
    trap();
    return sc->value[0];
}
