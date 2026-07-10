#include "process.h"
#include <string.h>

#define PAGE_ID_TO_PADDR(x) ((char*)APPS_PAGES_BASE + (x) * PAGE_SIZE)

/* Must match earth/dev_ramfb.c (1280x800 XRGB8888). */
#define RAMFB_MAX_BYTES (1280 * 800 * 4)
int kbd_pop_event(ushort *code, uint *value);
void kbd_poll_timer();
void snd_poll_timer();
uint snd_write_from_user(int pid, uint uva, uint nbytes);
void ramfb_reset_logo(void);

static void ramfb_blit_from_user(int pid, uint uva, uint len) {
    if (len > RAMFB_MAX_BYTES)
        len = RAMFB_MAX_BYTES;
    char *dst = (char *)RAMFB_BASE;
    while (len) {
        uint pa  = earth->mmu_translate(pid, uva);
        uint po  = uva & (PAGE_SIZE - 1);
        uint chunk = PAGE_SIZE - po;
        if (chunk > len)
            chunk = len;
        memcpy(dst, (void *)pa, chunk);
        dst += chunk;
        uva += chunk;
        len -= chunk;
    }
}

static void proc_try_send(struct process* sender) {
    for (uint i = 0; i < MAX_NPROCESS; i++) {
        struct process* dst = &proc_set[i];
        if (dst->pid == sender->syscall.receiver &&
            dst->status != PROC_UNUSED) {
            /* Return if dst is not receiving or not taking msg from sender. */
            if (!(dst->syscall.type == SYS_RECV &&
                  dst->syscall.status == PENDING)) {
                return;
            }
            if (!(dst->syscall.sender == GPID_ALL ||
                dst->syscall.sender == sender->pid)) {
                return;
            }

            dst->syscall.status = DONE;
            dst->syscall.sender = sender->pid;
            /* Copy the system call arguments within the kernel PCB. */
            memcpy(dst->syscall.content, sender->syscall.content,
                   SYSCALL_MSG_LEN);

            /* Set sender status to DONE in user space. */
            struct syscall * sc = (void*)earth->mmu_translate(sender->pid, SYSCALL_ARG);
            sc->status = DONE;
            return;
        }
    }
    FATAL("proc_try_send: unknown receiver pid=%d", sender->syscall.receiver);
}

static void proc_try_recv(struct process* receiver) {
    if (receiver->syscall.status == PENDING) return;

    /* Copy the system call struct from the kernel back to user space. */
    uint syscall_paddr = earth->mmu_translate(receiver->pid, SYSCALL_ARG);
    memcpy((void*)syscall_paddr, &receiver->syscall, sizeof(struct syscall));

    /* Set the receiver and sender back to RUNNABLE. */
    proc_set_runnable(receiver->pid);
    proc_set_runnable(receiver->syscall.sender);

    /* Set receiver status to DONE in user space. */
    struct syscall *sc = (void*) earth->mmu_translate(receiver->pid, SYSCALL_ARG);
    sc->status = DONE;
}

void proc_try_syscall(struct process* proc) {
    switch (proc->syscall.type) {
    case SYS_RECV:
        proc_try_recv(proc);
        break;
    case SYS_SEND:
        proc_try_send(proc);
        break;
    case SYS_SLEEP: {
        /* [lab4-ex1]
         * - handling SYS_SLEEP by calling proc_sleep (in process.c)
         * - set syscall status to DONE in **user space**
         *   (How? check out code in the other two syscalls)
         *   (Why? what if we don't? Try and think of why.)
         */
        proc_sleep(proc->pid, proc->syscall.value[0]);

        struct syscall *sc = (void*) earth->mmu_translate(proc->pid, SYSCALL_ARG);
        sc->status = DONE;
        break;
    }
    case SYS_RAMFB_DRAW:
        ramfb_blit_from_user(proc->pid, proc->syscall.value[0], proc->syscall.value[1]);
        proc->ramfb_used = 1;
        {
            struct syscall *sc = (void *)earth->mmu_translate(proc->pid, SYSCALL_ARG);
            sc->status = DONE;
        }
        /* excp_entry left us PROC_PENDING_SYSCALL; unlike SEND/RECV nothing wakes us. */
        proc->syscall.status = DONE;
        proc_set_runnable(proc->pid);
        break;
    case SYS_MAP_HEAP_PAGE: {
        int pid = proc->pid;
        uint vpn = proc->syscall.value[0];
        if (vpn < USER_HEAP_VA_START / PAGE_SIZE ||
            vpn >= USER_HEAP_VA_END / PAGE_SIZE)
            FATAL("SYS_MAP_HEAP_PAGE: bad vpn=0x%x pid=%d", vpn, pid);
        if (!user_vpage_mapped(pid, vpn)) {
            uint ppage_id = earth->mmu_alloc();
            earth->mmu_map(pid, vpn, ppage_id);
            memset(PAGE_ID_TO_PADDR(ppage_id), 0, PAGE_SIZE);
            earth->mmu_flush_cache();
        }
        {
            struct syscall *sc = (void *)earth->mmu_translate(pid, SYSCALL_ARG);
            sc->status = DONE;
        }
        proc->syscall.status = DONE;
        proc_set_runnable(proc->pid);
        break;
    }
    case SYS_KBD_GET_EVENT: {
        kbd_poll_timer();
        snd_poll_timer();   // feed audio here too since timer may be slow
        ushort code = 0;
        uint value = 0;
        int has = kbd_pop_event(&code, &value);
        struct syscall *sc = (void *)earth->mmu_translate(proc->pid, SYSCALL_ARG);
        sc->value[0] = (uint)has;
        sc->value[1] = (uint)code;
        sc->value[2] = value;
        sc->status = DONE;
        proc->syscall.status = DONE;
        proc_set_runnable(proc->pid);
        break;
    }
    case SYS_AUDIO_WRITE: {
        uint wrote = snd_write_from_user(proc->pid, proc->syscall.value[0],
                                         proc->syscall.value[1]);
        struct syscall *sc = (void *)earth->mmu_translate(proc->pid, SYSCALL_ARG);
        sc->value[0] = wrote;
        sc->status = DONE;
        proc->syscall.status = DONE;
        proc_set_runnable(proc->pid);
        break;
    }
    case SYS_RAMFB_RESET: {
        ramfb_reset_logo();
        {
            struct syscall *sc = (void *)earth->mmu_translate(proc->pid, SYSCALL_ARG);
            sc->status = DONE;
        }
        proc->syscall.status = DONE;
        proc_set_runnable(proc->pid);
        break;
    }
    default:
        FATAL("proc_try_syscall: unknown syscall type=%d", proc->syscall.type);
    }
}
