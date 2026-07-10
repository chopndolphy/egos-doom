/*
 * bench_rwfs: rwfs + POSIX syscall stub benchmark.
 *
 * Exercises every new rwfs path we added on top of the base OS, timing
 * each one with CLINT mtime:
 *
 *   (1) create:   file_create N files
 *   (2) write:    file_write past the direct-pointer region to force at
 *                 least one indirect-block allocation (fs_write path)
 *   (3) read:     file_read every block back, via the POSIX-stub _read
 *                 / _lseek code in library/libc/syscalls.c
 *   (4) rename:   file_rename every test file to a new name
 *   (5) unlink:   file_unlink every test file (frees blocks + inode)
 *
 * Must be run in an rwfs directory (workdir_ino >= NINODES) because only
 * rwfs supports creates/writes. Typical shell flow:
 *
 *     > cd /home/cs6640/rwfs
 *     > bench_rwfs
 *
 * We deliberately use the raw file_* servers for phases that return
 * explicit error codes (cleaner benchmark numbers), and fall through to
 * the POSIX open/read/lseek stubs for phase (3) so we also time newlib's
 * syscall shims.
 */

#include "app.h"
#include "egos.h"
#include "inode.h"
#include "servers.h"
#include "syscall.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BR_MTIME_LO ((volatile unsigned int *)(CLINT_BASE + 0xBFF8))
#define BR_MTIME_HI ((volatile unsigned int *)(CLINT_BASE + 0xBFFC))
#define BR_MTIME_HZ 10000000ULL

static ulonglong read_mtime(void) {
    uint hi, lo;
    do {
        hi = *BR_MTIME_HI;
        lo = *BR_MTIME_LO;
    } while (hi != *BR_MTIME_HI);
    return ((ulonglong)hi << 32) | lo;
}

#define BR_NFILES   8
#define BR_NBLOCKS  12                    /* >10 -> forces indirect blocks */
#define BR_FILE_SZ  (BR_NBLOCKS * BLOCK_SIZE)

static ulonglong us_since(ulonglong t0) {
    ulonglong dt = (read_mtime() - t0) * 1000000ULL / BR_MTIME_HZ;
    return dt == 0 ? 1 : dt;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    if (workdir_ino < (int)NINODES) {
        printf("bench_rwfs: workdir is read-only treedisk; "
               "cd into /home/cs6640/rwfs/ first\n");
        return 1;
    }

    int   parent = workdir_ino;
    char  name[32];
    int   inos[BR_NFILES];
    char *block = (char *)malloc(BLOCK_SIZE);
    if (!block) { printf("bench_rwfs: OOM\n"); return 1; }
    memset(block, 'A', BLOCK_SIZE);

    printf("bench_rwfs: parent inode %d, %d files x %d blocks (=%d B each)\n",
           parent, BR_NFILES, BR_NBLOCKS, BR_FILE_SZ);

    /* ---- (1) create -------------------------------------------------- */
    ulonglong t = read_mtime();
    for (int i = 0; i < BR_NFILES; i++) {
        strcpy(name, "brench_X.tmp");
        name[7] = '0' + i;
        inos[i] = file_create(parent, name);
        if (inos[i] < 0) {
            printf("bench_rwfs: create %s failed (ino=%d)\n", name, inos[i]);
            return 1;
        }
    }
    printf("bench_rwfs: create  %d files: %u us\n",
           BR_NFILES, (uint)us_since(t));

    /* ---- (2) write (direct + indirect) ------------------------------- */
    t = read_mtime();
    for (int i = 0; i < BR_NFILES; i++) {
        for (int b = 0; b < BR_NBLOCKS; b++) {
            /* vary the pattern so read-back can't be a no-op cache hit */
            memset(block, 'A' + (b & 0x1f), BLOCK_SIZE);
            if (file_write(inos[i], b * BLOCK_SIZE, BLOCK_SIZE, block) != 0) {
                printf("bench_rwfs: write file %d blk %d failed\n", i, b);
                return 1;
            }
        }
    }
    ulonglong wus = us_since(t);
    uint wbytes   = BR_NFILES * BR_FILE_SZ;
    printf("bench_rwfs: write   %u B across %d files: %u us (%u KiB/s)\n",
           wbytes, BR_NFILES, (uint)wus,
           (uint)((ulonglong)wbytes * 1000000ULL / wus / 1024ULL));

    /* ---- (3) read (via POSIX stubs) ---------------------------------- */
    t = read_mtime();
    uint rbytes = 0;
    for (int i = 0; i < BR_NFILES; i++) {
        strcpy(name, "brench_X.tmp");
        name[7] = '0' + i;
        int fd = open(name, O_RDONLY);
        if (fd < 0) {
            printf("bench_rwfs: open %s for read failed\n", name);
            return 1;
        }
        int n;
        while ((n = read(fd, block, BLOCK_SIZE)) > 0) rbytes += n;
        close(fd);
    }
    ulonglong rus = us_since(t);
    printf("bench_rwfs: read    %u B via POSIX stubs: %u us (%u KiB/s)\n",
           rbytes, (uint)rus,
           (uint)((ulonglong)rbytes * 1000000ULL / rus / 1024ULL));

    /* ---- (4) rename -------------------------------------------------- */
    t = read_mtime();
    for (int i = 0; i < BR_NFILES; i++) {
        char old[32], new_[32];
        strcpy(old,  "brench_X.tmp");
        strcpy(new_, "brench_X.ren");
        old[7]  = '0' + i;
        new_[7] = '0' + i;
        if (file_rename(parent, old, new_) != 0) {
            printf("bench_rwfs: rename %s failed\n", old);
            return 1;
        }
    }
    printf("bench_rwfs: rename  %d files: %u us\n",
           BR_NFILES, (uint)us_since(t));

    /* ---- (5) unlink -------------------------------------------------- */
    t = read_mtime();
    for (int i = 0; i < BR_NFILES; i++) {
        char nm[32];
        strcpy(nm, "brench_X.ren");
        nm[7] = '0' + i;
        if (file_unlink(parent, nm) != 0) {
            printf("bench_rwfs: unlink %s failed\n", nm);
            return 1;
        }
    }
    printf("bench_rwfs: unlink  %d files: %u us\n",
           BR_NFILES, (uint)us_since(t));

    free(block);
    printf("bench_rwfs: done\n");
    return 0;
}
