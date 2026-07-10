#pragma once

#define BLOCK_SIZE 512

typedef struct block {
    char bytes[BLOCK_SIZE];
} block_t;

#define SIZE_2MB             (2 * 1024 * 1024)
#define SIZE_4MB             (4 * 1024 * 1024)
#define SIZE_8MB             (8 * 1024 * 1024)
#define SIZE_16MB            (16 * 1024 * 1024)
#define EGOS_BIN_DISK_SIZE   SIZE_2MB
/* Treedisk: ELFs + boot splash (XR24) + optional doom1.wad + indirect blocks. */
#define FILE_SYS_DISK_SIZE   SIZE_16MB
#define RWFS_DISK_SIZE       SIZE_2MB
#define FILE_SYS_DISK_START  (EGOS_BIN_DISK_SIZE / BLOCK_SIZE)
#define RWFS_DISK_START      ((EGOS_BIN_DISK_SIZE + FILE_SYS_DISK_SIZE) / BLOCK_SIZE)
#define EGOS_BIN_MAX_NBYTE   (128 * 1024)
#define SYS_PROC_EXEC_START  (EGOS_BIN_MAX_NBYTE / BLOCK_SIZE) * 1
#define SYS_TERM_EXEC_START  (EGOS_BIN_MAX_NBYTE / BLOCK_SIZE) * 2
#define SYS_FILE_EXEC_START  (EGOS_BIN_MAX_NBYTE / BLOCK_SIZE) * 3
#define SYS_SHELL_EXEC_START (EGOS_BIN_MAX_NBYTE / BLOCK_SIZE) * 4
