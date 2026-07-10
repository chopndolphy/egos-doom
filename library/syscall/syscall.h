#pragma once

#include "servers.h"
#include <string.h>

enum syscall_type {
    SYS_RECV = 1,
    SYS_SEND = 2,
    /* [lab4-ex1]: a new sleeping syscall type */
    SYS_SLEEP = 3,
    /* Copy a linear RGBA buffer from user VA into the QEMU ramfb (see grass/ipc.c). */
    SYS_RAMFB_DRAW = 4,
    /* Map one demand-zero heap page; value[0] = virtual page number (vaddr >> 12). */
    SYS_MAP_HEAP_PAGE = 5,
    /* Non-blocking keyboard event pop; value[0]=has, value[1]=evdev code, value[2]=value. */
    SYS_KBD_GET_EVENT = 6,
    /* Best-effort PCM write; value[0]=user pointer, value[1]=bytes, return value[0]=written. */
    SYS_AUDIO_WRITE = 7,
    /* Reset ramfb to post-app state (black). */
    SYS_RAMFB_RESET = 8,
};

#define SYSCALL_MSG_LEN 1024
struct syscall {
    enum syscall_type type; /* SYS_SEND or SYS_RECV */
    int sender;             /* sender process ID    */
    int receiver;           /* receiver process ID  */
    union {
        char content[SYSCALL_MSG_LEN];
        uint value[SYSCALL_MSG_LEN/4];
    };
    enum { PENDING = 1, DONE = 2 } status;
};

void sys_send(int receiver, char* msg, uint size);
void sys_recv(int from, int* sender, char* buf, uint size);
/* [lab4-ex1]: wrapper function defined in syscall.c */
void sys_sleep(uint quantums);
void sys_ramfb_draw(void *pixels, uint nbytes);
void sys_ramfb_reset(void);
void sys_map_heap_page(uint vpage_no);
int sys_kbd_get_event(ushort *code, uint *value);
uint sys_audio_write(void *pcm, uint nbytes);
