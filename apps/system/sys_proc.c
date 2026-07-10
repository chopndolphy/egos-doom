/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: the process management system server
 * Handle the creation and termination of other processes.
 */

#include "app.h"
#include "elf.h"
#include "disk.h"

#define SYSPROC_MAX_PID 16

static int app_ino, app_pid;
static void sys_spawn(uint base);
static int app_spawn(struct proc_request* req);
static int spawn_req_valid(struct proc_request* req);

struct multicore {
    int boot_lock, booted_core_cnt; /* See earth/boot.s */
};

int main(int unused, struct multicore* boot) {
    SUCCESS("Enter kernel process GPID_PROCESS");

    int sender, shell_waiting = 0;
    app_pid = -1;
    char buf[SYSCALL_MSG_LEN];

    sys_spawn(SYS_TERM_EXEC_START);
    grass->sys_recv(GPID_TERMINAL, NULL, buf, SYSCALL_MSG_LEN);
    INFO("sys_process receives: %s", buf);

    sys_spawn(SYS_FILE_EXEC_START);
    grass->sys_recv(GPID_FILE, NULL, buf, SYSCALL_MSG_LEN);
    INFO("sys_process receives: %s", buf);

    sys_spawn(SYS_SHELL_EXEC_START);

    while (1) {
        struct proc_request* req = (void*)buf;
        struct proc_reply* reply = (void*)buf;
        grass->sys_recv(GPID_ALL, &sender, buf, SYSCALL_MSG_LEN);

        switch (req->type) {
        case PROC_SPAWN:
            if (!spawn_req_valid(req)) {
                reply->type = CMD_ERROR;
                shell_waiting = 0;
                grass->sys_send(GPID_SHELL, (void*)reply, sizeof(*reply));
                break;
            }
            reply->type = app_spawn(req);

            shell_waiting = 0;
            if (reply->type == CMD_OK &&
                req->argc > 0 &&
                req->argc <= CMD_NARGS) {
                shell_waiting = (req->argv[req->argc - 1][0] != '&');
            }
            if (!shell_waiting && reply->type == CMD_OK)
                INFO("process %d running in the background", app_pid);
            grass->sys_send(GPID_SHELL, (void*)reply, sizeof(*reply));
            break;
        case PROC_EXIT: {
            if (sender <= 0 || sender > SYSPROC_MAX_PID) {
                INFO("sys_process: ignore invalid PROC_EXIT sender=%d", sender);
                break;
            }
            int had_ramfb = grass->proc_take_ramfb_used(sender);
            grass->proc_free(sender);
            if (had_ramfb) {
                sys_ramfb_reset();
            }

            if (shell_waiting && app_pid == sender) {
                grass->sys_send(GPID_SHELL, (void*)reply, sizeof(*reply));
                shell_waiting = 0;
                app_pid = -1;
            } else if (app_pid == sender) {
                INFO("background process %d terminated", sender);
                app_pid = -1;
            }
            break;
        }
        case PROC_KILLALL:
            grass->proc_free(GPID_ALL);
            break;
        default:
            FATAL("sys_process: invalid request %d", req->type);
        }
    }
}

static void app_read(uint off, char* dst) {
    file_read(app_ino, off, BLOCK_SIZE, dst);
}

static int app_spawn(struct proc_request* req) {
    if (!spawn_req_valid(req)) {
        return CMD_ERROR;
    }
    int bin_ino = dir_lookup(0, "bin/");
    if ((app_ino = dir_lookup(bin_ino, req->argv[0])) < 0) {
        return CMD_ERROR;
    }
    int argc = req->argc;
    if (req->argc > 0 && req->argv[req->argc - 1][0] == '&') {
        argc = req->argc - 1;
    }

    app_pid = grass->proc_alloc();
    elf_load(app_pid, app_read, argc, (void**)req->argv);
    grass->proc_set_ready(app_pid);

    return CMD_OK;
}

static int spawn_req_valid(struct proc_request* req) {
    if (req->argc <= 0 || req->argc > CMD_NARGS) {
        return 0;
    }
    if (req->argv[0][0] == '\0') {
        return 0;
    }
    return 1;
}

static int sys_apps_base;
char* sys_apps[] = { "sys_process",
                     "sys_terminal",
                     "sys_file",
                     "sys_shell" };

static void sys_proc_read(uint block_no, char* dst) {
    earth->disk_read(sys_apps_base + block_no, 1, dst);
}

static void sys_spawn(uint base) {
    int pid = grass->proc_alloc();
    INFO("Load kernel process #%d: %s", pid, sys_apps[pid - 1]);

    sys_apps_base = base;
    elf_load(pid, sys_proc_read, 0, NULL);
    grass->proc_set_ready(pid);
}
