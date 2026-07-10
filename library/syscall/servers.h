#pragma once

void exit(int status);
int term_read(char* buf, uint len);
void term_write(char* str, uint len);
int dir_lookup(int dir_ino, char* name);
int file_read(int file_ino, uint offset, uint len, char* buf);
int file_write(int file_ino, uint offset, uint len, char* buf);
int file_getsize(int file_ino, uint* fsize);

/* Mutating ops on the rwfs (g_dir_ino must be a global rwfs inode).
 * Same return-value contract as fs_create_file/fs_unlink/fs_rename in fs.h. */
int file_create(int dir_ino, char* name);
int dir_create (int dir_ino, char* name);
int file_unlink(int dir_ino, char* name);
int file_rename(int dir_ino, char* old_name, char* new_name);

enum grass_servers {
    GPID_ALL = -1,
    GPID_UNUSED,    /* 0 */
    GPID_PROCESS,   /* 1 */
    GPID_TERMINAL,  /* 2 */
    GPID_FILE,      /* 3 */
    GPID_SHELL,     /* 4 */
    GPID_USER_START /* 5 */
};

/* GPID_PROCESS */
#define CMD_NARGS   16
#define CMD_ARG_LEN 32

struct proc_request {
    enum { PROC_SPAWN, PROC_EXIT, PROC_KILLALL } type;
    int argc;
    char argv[CMD_NARGS][CMD_ARG_LEN];
};

struct proc_reply {
    enum { CMD_OK, CMD_ERROR } type;
};

/* GPID_TERMINAL */
#define TERM_BUF_SIZE 1024
struct term_request {
    enum { TERM_INPUT, TERM_OUTPUT } type;
    uint len;
    char buf[TERM_BUF_SIZE];
};

struct term_reply {
    uint len;
    char buf[TERM_BUF_SIZE];
};

/* GPID_FILE */
#include "disk.h"
/* For FILE_RENAME the two names are packed into req.block.bytes:
 *   bytes[0..FILE_NAME_MAX-1]                  : old_name (NUL-terminated)
 *   bytes[FILE_NAME_MAX..2*FILE_NAME_MAX-1]    : new_name (NUL-terminated)
 * dirent_t::name is 28 bytes including NUL, so 32 is a comfortable bucket. */
#define FILE_NAME_MAX 32

struct file_request {
    enum {
        FILE_UNUSED,
        FILE_READ,
        FILE_WRITE,
        FILE_GETSIZE,
        DIR_LOOKUP,
        FILE_CREATE,
        DIR_CREATE,
        FILE_UNLINK,
        FILE_RENAME,
    } type;
    uint ino;
    uint offset;
    uint len;
    block_t block;
};

struct file_reply {
    enum file_status { FILE_OK, FILE_ERROR } status;
    block_t block;
};
