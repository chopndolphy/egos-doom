/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Stubs for newlib's POSIX-ish syscalls (_write, _read, _exit, ...).
 * Small EGOS apps often avoid pulling these from libc.a; Doom does not.
 */

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef KERNEL
#include "app.h"
#endif
#include "disk.h"
#include "egos.h"
#include "inode.h"  /* NINODES (boundary between RO treedisk and rwfs) */
#include "servers.h"
#include "syscall.h"

#ifndef KERNEL

#define EGOS_OFILE_MAX  16
#define EGOS_OFILE_BASE 3

/* Open file table. `writable`/`readable` reflect the requested O_* mode.
 * `size` is updated when writing past EOF so subsequent ftell/lseek work. */
static struct {
    int  used;
    int  ino;
    uint pos;
    uint size;
    char writable;
    char readable;
} egos_ofile[EGOS_OFILE_MAX];

void _exit(int status) {
    struct proc_request req;
    req.type = PROC_EXIT;
    (void)status;
    sys_send(GPID_PROCESS, (void *)&req, sizeof(req));
    while (1) {
    }
}

int _write(int file, char *ptr, int len) {
    if (file == STDOUT_FILENO || file == STDERR_FILENO) {
        term_write((char *)ptr, (uint)len);
        return len;
    }
    if (file < EGOS_OFILE_BASE || file >= EGOS_OFILE_BASE + EGOS_OFILE_MAX) {
        errno = EBADF;
        return -1;
    }
    int slot = file - EGOS_OFILE_BASE;
    if (!egos_ofile[slot].used || !egos_ofile[slot].writable) {
        errno = EBADF;
        return -1;
    }
    if (len <= 0) return 0;

    /* file_write is bounded to one block per call (servers.c ASSERT), so
     * chunk the user's buffer at BLOCK_SIZE boundaries. */
    int total = 0;
    while (total < len) {
        uint chunk = (uint)len - (uint)total;
        if (chunk > BLOCK_SIZE) chunk = BLOCK_SIZE;
        if (file_write(egos_ofile[slot].ino, egos_ofile[slot].pos,
                       chunk, ptr + total) != 0) {
            if (total == 0) {
                errno = EIO;
                return -1;
            }
            break; /* partial write */
        }
        egos_ofile[slot].pos += chunk;
        if (egos_ofile[slot].pos > egos_ofile[slot].size)
            egos_ofile[slot].size = egos_ofile[slot].pos;
        total += (int)chunk;
    }
    return total;
}

int _read(int file, char *ptr, int len) {
    if (file == STDIN_FILENO) {
        if (len <= 0)
            return 0;
        return term_read(ptr, (uint)len);
    }
    if (file < EGOS_OFILE_BASE || file >= EGOS_OFILE_BASE + EGOS_OFILE_MAX) {
        errno = EBADF;
        return -1;
    }
    int slot = file - EGOS_OFILE_BASE;
    if (!egos_ofile[slot].used) {
        errno = EBADF;
        return -1;
    }
    /* `file_read`'s `offset` argument is capped to BLOCK_SIZE per call
     * (servers.c ASSERT) but its *units* depend on which filesystem the
     * inode lives on, because sys_file.c plumbs the request two different
     * ways:
     *
     *   ino <  NINODES : RO treedisk; sys_file calls
     *                    fs->read(fs, ino, offset, &block) where the
     *                    treedisk_read signature is
     *                      static int treedisk_read(..., block_no offset, ...)
     *                    -> `offset` is a BLOCK NUMBER.
     *
     *   ino >= NINODES : rwfs; sys_file calls
     *                    fs_read(ino, offset, len, buf)
     *                    -> `offset` is a BYTE OFFSET.
     *
     * Callers like sys_proc's elf loader happen to work because they only
     * deal with RO inodes and increment a block counter. Here we need to
     * handle both, so pick the right unit per open file. */
    int is_ro = egos_ofile[slot].ino < (int)NINODES;

    size_t total = 0;
    while ((size_t)len > total) {
        uint p = egos_ofile[slot].pos;
        if (p >= egos_ofile[slot].size)
            break;
        uint bo    = p % BLOCK_SIZE;
        uint chunk = BLOCK_SIZE - bo;
        if (chunk > (uint)len - (uint)total)
            chunk = (uint)len - (uint)total;
        if (chunk > egos_ofile[slot].size - p)
            chunk = egos_ofile[slot].size - p;

        char blockbuf[BLOCK_SIZE];
        uint file_off = is_ro ? (p / BLOCK_SIZE) : (p - bo);
        if (file_read(egos_ofile[slot].ino, file_off, BLOCK_SIZE, blockbuf) != 0) {
            errno = EIO;
            return -1;
        }
        memcpy(ptr + total, blockbuf + bo, chunk);
        egos_ofile[slot].pos += chunk;
        total += chunk;
    }
    return (int)total;
}

int _close(int file) {
    if (file < EGOS_OFILE_BASE || file >= EGOS_OFILE_BASE + EGOS_OFILE_MAX)
        return 0;
    int slot = file - EGOS_OFILE_BASE;
    if (!egos_ofile[slot].used) {
        errno = EBADF;
        return -1;
    }
    egos_ofile[slot].used = 0;
    return 0;
}

int _fstat(int file, struct stat *st) {
    memset(st, 0, sizeof(*st));
    if (file >= EGOS_OFILE_BASE && file < EGOS_OFILE_BASE + EGOS_OFILE_MAX) {
        int slot = file - EGOS_OFILE_BASE;
        if (egos_ofile[slot].used) {
            st->st_mode = S_IFREG;
            st->st_size = (off_t)egos_ofile[slot].size;
            return 0;
        }
    }
    st->st_mode = S_IFCHR;
    return 0;
}

off_t _lseek(int file, off_t pos, int whence) {
    if (file < EGOS_OFILE_BASE || file >= EGOS_OFILE_BASE + EGOS_OFILE_MAX) {
        errno = EBADF;
        return -1;
    }
    int slot = file - EGOS_OFILE_BASE;
    if (!egos_ofile[slot].used) {
        errno = EBADF;
        return -1;
    }
    off_t np;
    if (whence == SEEK_SET)
        np = pos;
    else if (whence == SEEK_CUR)
        np = (off_t)egos_ofile[slot].pos + pos;
    else if (whence == SEEK_END)
        np = (off_t)egos_ofile[slot].size + pos;
    else {
        errno = EINVAL;
        return -1;
    }
    if (np < 0) {
        errno = EINVAL;
        return -1;
    }
    egos_ofile[slot].pos = (uint)np;
    return np;
}

int _isatty(int file) {
    return file >= STDIN_FILENO && file <= STDERR_FILENO;
}

/* ---------------------------------------------------------------------------
 * Path resolution
 *
 * EGOS uses two filesystems behind a single inode-number namespace:
 *   - global ino < NINODES         : RO treedisk (boot image)
 *   - global ino >= NINODES        : rwfs (creates/writes only allowed here)
 *
 * Paths are walked component by component. Absolute paths start at root
 * inode 0; relative paths start at workdir_ino (set by `cd`). We strip
 * leading "./" pieces, treat "" / "." as the current/start dir, and accept
 * trailing slashes.
 * --------------------------------------------------------------------------- */

#define EGOS_NAME_MAX 32 /* matches FILE_NAME_MAX in servers.h */

/* Skip a single leading slash and any "./" sequences. Returns the new pointer. */
static const char *skip_dot_slash(const char *p) {
    while (p[0] == '.' && p[1] == '/') p += 2;
    return p;
}

/* dir_lookup wants the trailing '/' for directory entries (mkfs writes them
 * that way; see apps/user/cd.c). For files there is no trailing slash. We
 * look up files first; if that fails, retry with a trailing slash for dirs. */
static int dir_lookup_either(int dir_ino, const char *name) {
    char buf[EGOS_NAME_MAX + 2];
    size_t n = strlen(name);
    if (n + 2 > sizeof(buf)) return -1;
    memcpy(buf, name, n);
    buf[n]     = '\0';
    int ino = dir_lookup(dir_ino, buf);
    if (ino >= 0) return ino;
    buf[n]     = '/';
    buf[n + 1] = '\0';
    return dir_lookup(dir_ino, buf);
}

/* Walk all but the last component of `path`. On success returns the
 * containing directory's global inode and writes the final component name
 * (without trailing slash) into `leaf` (size >= EGOS_NAME_MAX). Returns -1
 * if any intermediate component is missing or if the path has no leaf
 * (e.g. "" or ends in "/"). */
static int resolve_parent(const char *path, char *leaf) {
    if (path == NULL || path[0] == '\0') return -1;

    int cur;
    const char *p = path;
    if (*p == '/') {
        cur = 0; /* root of treedisk */
        p++;
    } else {
        cur = workdir_ino;
    }
    p = skip_dot_slash(p);

    /* Walk components separated by '/'. We always need a non-empty final
     * component, so the path must not end with '/'. */
    char comp[EGOS_NAME_MAX];
    while (1) {
        const char *slash = strchr(p, '/');
        if (slash == NULL) {
            /* Final component. */
            size_t len = strlen(p);
            if (len == 0 || len >= EGOS_NAME_MAX) return -1;
            memcpy(leaf, p, len + 1);
            return cur;
        }
        size_t len = (size_t)(slash - p);
        if (len == 0) { /* "//"; collapse */
            p = slash + 1;
            continue;
        }
        if (len >= EGOS_NAME_MAX) return -1;
        memcpy(comp, p, len);
        comp[len] = '\0';
        int next = dir_lookup_either(cur, comp);
        if (next < 0) return -1;
        cur = next;
        p   = slash + 1;
    }
}

int _open(const char *path, int flags, ...) {
    char leaf[EGOS_NAME_MAX];
    int  parent = resolve_parent(path, leaf);
    if (parent < 0) {
        errno = ENOENT;
        return -1;
    }

    int ino = dir_lookup_either(parent, leaf);
    int wants_create = (flags & O_CREAT) != 0;
    int wants_write  = ((flags & O_ACCMODE) == O_WRONLY) ||
                       ((flags & O_ACCMODE) == O_RDWR);
    int wants_read   = ((flags & O_ACCMODE) == O_RDONLY) ||
                       ((flags & O_ACCMODE) == O_RDWR);

    if (ino < 0) {
        if (!wants_create) {
            errno = ENOENT;
            return -1;
        }
        if (parent < (int)NINODES) {
            errno = EROFS; /* cannot create on the RO fs */
            return -1;
        }
        ino = file_create(parent, leaf);
        if (ino < 0) {
            errno = EIO;
            return -1;
        }
    } else {
        /* O_TRUNC on an existing rwfs file: easiest correct way is unlink +
         * create. fs_create_file rejects existing names so do unlink first. */
        if (wants_write && (flags & O_TRUNC) && parent >= (int)NINODES) {
            if (file_unlink(parent, leaf) == 0) {
                ino = file_create(parent, leaf);
                if (ino < 0) {
                    errno = EIO;
                    return -1;
                }
            }
        }
    }

    /* Writes are only legal on the rwfs side of the inode space. */
    if (wants_write && ino < (int)NINODES) {
        errno = EROFS;
        return -1;
    }

    uint fsz = 0;
    if (file_getsize((uint)ino, &fsz) != 0) {
        errno = EIO;
        return -1;
    }

    for (int i = 0; i < EGOS_OFILE_MAX; i++) {
        if (!egos_ofile[i].used) {
            egos_ofile[i].used     = 1;
            egos_ofile[i].ino      = ino;
            egos_ofile[i].pos      = (flags & O_APPEND) ? fsz : 0;
            egos_ofile[i].size     = fsz;
            egos_ofile[i].writable = wants_write ? 1 : 0;
            egos_ofile[i].readable = wants_read  ? 1 : 0;
            return EGOS_OFILE_BASE + i;
        }
    }
    errno = EMFILE;
    return -1;
}

int _unlink(const char *path) {
    char leaf[EGOS_NAME_MAX];
    int  parent = resolve_parent(path, leaf);
    if (parent < 0) {
        errno = ENOENT;
        return -1;
    }
    if (parent < (int)NINODES) {
        errno = EROFS;
        return -1;
    }
    if (file_unlink(parent, leaf) != 0) {
        errno = ENOENT;
        return -1;
    }
    return 0;
}

int _link(const char *oldpath, const char *newpath) {
    (void)oldpath;
    (void)newpath;
    errno = EMLINK;
    return -1;
}

int _getpid(void) {
    return 1;
}

int _kill(int pid, int sig) {
    (void)pid;
    (void)sig;
    errno = EINVAL;
    return -1;
}

/* POSIX rename. Newlib's default rename calls _link + _unlink which we don't
 * support; provide a direct implementation that uses the rwfs primitive when
 * both paths share the same parent directory. (Doom always renames within
 * one directory: temp.dsg -> doomsavN.dsg, and recovery flow stays in /tmp.) */
int rename(const char *oldpath, const char *newpath) {
    char leaf_old[EGOS_NAME_MAX];
    char leaf_new[EGOS_NAME_MAX];
    int  pold = resolve_parent(oldpath, leaf_old);
    int  pnew = resolve_parent(newpath, leaf_new);
    if (pold < 0 || pnew < 0) {
        errno = ENOENT;
        return -1;
    }
    if (pold != pnew) {
        /* Cross-directory rename not supported: implementing copy+unlink would
         * require a heap-side staging buffer of FILE_SIZE bytes. */
        errno = EXDEV;
        return -1;
    }
    if (pold < (int)NINODES) {
        errno = EROFS;
        return -1;
    }
    if (file_rename(pold, leaf_old, leaf_new) != 0) {
        errno = ENOENT;
        return -1;
    }
    return 0;
}

#else /* KERNEL */

void _exit(int status) {
    (void)status;
    while (1) {
    }
}

int _write(int file, char *ptr, int len) {
    if (file == STDOUT_FILENO || file == STDERR_FILENO) {
        term_write((char *)ptr, (uint)len);
        return len;
    }
    errno = EBADF;
    return -1;
}

int _read(int file, char *ptr, int len) {
    if (file != STDIN_FILENO) {
        errno = EBADF;
        return -1;
    }
    if (len <= 0)
        return 0;
    return term_read(ptr, (uint)len);
}

int _close(int file) {
    (void)file;
    return 0;
}

int _fstat(int file, struct stat *st) {
    (void)file;
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR;
    return 0;
}

off_t _lseek(int file, off_t pos, int whence) {
    (void)file;
    (void)pos;
    (void)whence;
    return 0;
}

int _isatty(int file) {
    return file >= STDIN_FILENO && file <= STDERR_FILENO;
}

int _open(const char *path, int flags, ...) {
    (void)path;
    (void)flags;
    errno = ENOENT;
    return -1;
}

int _unlink(const char *path) {
    (void)path;
    errno = ENOENT;
    return -1;
}

int _link(const char *oldpath, const char *newpath) {
    (void)oldpath;
    (void)newpath;
    errno = EMLINK;
    return -1;
}

int _getpid(void) {
    return 1;
}

int _kill(int pid, int sig) {
    (void)pid;
    (void)sig;
    errno = EINVAL;
    return -1;
}

#endif

/* POSIX mkdir. Creates a single directory in the rwfs. EEXIST is returned
 * (rather than failing) so callers like Doom's M_MakeDirectory don't I_Error
 * when the savegame directory already exists from a previous run.
 *
 * A trailing '/' on the path is tolerated and stripped (Doom passes paths
 * like "./.savegame/" through M_StringJoin); resolve_parent otherwise treats
 * it as a missing leaf. */
int mkdir(const char *path, mode_t mode) {
    (void)mode;
#ifdef KERNEL
    (void)path;
    errno = ENOSYS;
    return -1;
#else
    /* Strip trailing slashes (but keep "/" itself meaningful as root). */
    char trimmed[256];
    size_t len = strlen(path);
    if (len == 0) { errno = ENOENT; return -1; }
    if (len >= sizeof(trimmed)) { errno = ENAMETOOLONG; return -1; }
    memcpy(trimmed, path, len + 1);
    while (len > 1 && trimmed[len - 1] == '/') trimmed[--len] = '\0';

    char leaf[EGOS_NAME_MAX];
    int  parent = resolve_parent(trimmed, leaf);
    if (parent < 0) {
        errno = ENOENT;
        return -1;
    }
    if (parent < (int)NINODES) {
        errno = EROFS;
        return -1;
    }
    if (dir_lookup_either(parent, leaf) >= 0) {
        errno = EEXIST;
        return -1;
    }
    if (dir_create(parent, leaf) < 0) {
        errno = EIO;
        return -1;
    }
    return 0;
#endif
}
