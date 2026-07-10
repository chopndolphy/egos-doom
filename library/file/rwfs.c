/*
 * Description: a UNIX-like file system
 *
 * Created by OSI staff 23fall, updated by OSI staff 26spring
 */

#include "disk.h"
#include "egos.h"
#include "fs.h"
#include "string.h"
#include "stdlib.h"

/* bit manipulation
 * see implementation in fs.c */
void bit_set(unsigned char *map, int i);
void bit_clear(unsigned char *map, int i);
int bit_test(unsigned char *map, int i);

/* disk read/write
 * see implementation in fs.c */
void block_read(int block_no, block_t* dst);
void block_write(int block_no, block_t* src);

/* block allocate and free
 * see implementation in fs.c */
int alloc_block();
void free_block(int blk_id);

/* global fs_t instance */
fs_t fs;

/* Forward decl: defined further down in this file (kept where the lab
 * scaffolding put it so existing students' diffs stay compact). */
inode_t *__load_inode(int ino);
void flush_inode(void);

/* Number of inodes that physically fit in the rwfs inode array
 * (blocks INODEARR_BLOCK_START..DATA_BLOCK_START-1, sizeof(inode_t) each). */
#define RWFS_NINODES \
    (((DATA_BLOCK_START) - (INODEARR_BLOCK_START)) * (BLOCK_SIZE / sizeof(inode_t)))

/* Write a single inode struct back to its slot on disk without disturbing
 * the buffer cache invariants used by fs_read/fs_write. Always re-reads the
 * containing inode block first so concurrent edits in the same block are not
 * lost. */
static void store_inode(int ino, const inode_t *src) {
    int block_no = ino / (BLOCK_SIZE / sizeof(inode_t)) + INODEARR_BLOCK_START;
    int slot     = ino % (BLOCK_SIZE / sizeof(inode_t));
    block_read(block_no, &fs.buffer_cache);
    fs.buffer_blk_id = block_no;
    memcpy(&fs.buffer_cache.bytes[slot * sizeof(inode_t)], src, sizeof(inode_t));
    block_write(block_no, &fs.buffer_cache);
}

/* Find the first free local inode slot. Free == mode field is zero (mkrwfs
 * leaves unused inodes zeroed in the rwfs[] image). Returns -1 on full. */
static int alloc_inode(void) {
    for (uint i = 0; i < RWFS_NINODES; i++) {
        inode_t *p = __load_inode(i);
        if (p->mode == 0)
            return (int)i;
    }
    return -1;
}

/* Release every data block (direct + single-indirect) referenced by an inode
 * and zero the inode slot. Caller is responsible for removing the dirent in
 * the parent directory. */
static void free_inode(int ino) {
    inode_t snap = *__load_inode(ino);
    int nblocks  = DIV_ROUND_UP(snap.size, BLOCK_SIZE);
    block_t indir;

    for (int i = 0; i < nblocks; i++) {
        uint bno;
        if (i < NUM_PTRS) {
            bno = snap.ptrs[i];
        } else {
            if (i == NUM_PTRS)
                block_read(snap.indirect_ptr, &indir);
            bno = ((uint *)indir.bytes)[i - NUM_PTRS];
        }
        if (bno != 0)
            free_block((int)bno);
    }
    if (nblocks > NUM_PTRS && snap.indirect_ptr != 0)
        free_block((int)snap.indirect_ptr);

    inode_t zero;
    memset(&zero, 0, sizeof(zero));
    store_inode(ino, &zero);
}

/* Locate dirent matching `name` in the directory inode `dir_ino`.
 * Returns the slot index (>=0) on hit, -1 on miss.
 * If `out_inum` is non-NULL, the entry's inum is written there on hit.
 * Loads the directory data block into `dir_block` so the caller can mutate
 * and write it back. */
static int find_dirent(int dir_ino, const char *name,
                       block_t *dir_block, uint *out_data_blk,
                       uint *out_inum) {
    inode_t din = *__load_inode(dir_ino);
    if (!(din.mode & MODE_D))
        return -1;
    uint data_blk = din.ptrs[0];
    block_read(data_blk, dir_block);
    if (out_data_blk) *out_data_blk = data_blk;

    dirent_t *arr = (dirent_t *)dir_block->bytes;
    for (uint i = 0; i < NUM_DIRENT_BLOCK; i++) {
        if (arr[i].valid && strcmp(arr[i].name, name) == 0) {
            if (out_inum) *out_inum = arr[i].inum;
            return (int)i;
        }
    }
    return -1;
}

/* Find first invalid dirent slot, or -1 if directory data block is full. */
static int find_free_dirent_slot(block_t *dir_block) {
    dirent_t *arr = (dirent_t *)dir_block->bytes;
    for (uint i = 0; i < NUM_DIRENT_BLOCK; i++) {
        if (!arr[i].valid)
            return (int)i;
    }
    return -1;
}

static void write_dirent(block_t *dir_block, int slot, uint inum,
                         const char *name) {
    dirent_t *arr = (dirent_t *)dir_block->bytes;
    arr[slot].valid = 1;
    arr[slot].inum  = inum;
    /* dirent_t::name is 28 bytes including NUL */
    strncpy(arr[slot].name, name, sizeof(arr[slot].name) - 1);
    arr[slot].name[sizeof(arr[slot].name) - 1] = '\0';
}

/* Create a new regular file `name` inside directory `g_dir_ino`. Returns the
 * new global inode number on success, or -1 on failure / name conflict / dir
 * full / out of inodes. */
int fs_create_file(int g_dir_ino, const char *name) {
    if (g_dir_ino < (int)NINODES) return -1; /* RO fs */
    int dir_ino = (int)ino_global2local((uint)g_dir_ino);

    block_t dir_block;
    uint    dir_data_blk;
    if (find_dirent(dir_ino, name, &dir_block, &dir_data_blk, NULL) >= 0)
        return -1; /* already exists */

    int slot = find_free_dirent_slot(&dir_block);
    if (slot < 0) return -1; /* directory data block full */

    int new_ino = alloc_inode();
    if (new_ino < 0) return -1;

    inode_t ni;
    memset(&ni, 0, sizeof(ni));
    ni.mode = MODE_F | MODE_ALL;
    ni.size = 0;
    store_inode(new_ino, &ni);

    write_dirent(&dir_block, slot, (uint)new_ino, name);
    block_write(dir_data_blk, &dir_block);

    /* Bump parent directory's reported size so the dirent count is consistent
     * with how mkrwfs sets root->size = N * sizeof(dirent_t). */
    inode_t din = *__load_inode(dir_ino);
    uint nused = 0;
    dirent_t *arr = (dirent_t *)dir_block.bytes;
    for (uint i = 0; i < NUM_DIRENT_BLOCK; i++)
        if (arr[i].valid) nused++;
    din.size = nused * sizeof(dirent_t);
    store_inode(dir_ino, &din);

    return (int)ino_local2global((uint)new_ino);
}

/* Create a new subdirectory `name` inside directory `g_dir_ino`. The new
 * directory is initialised with "." and ".." entries. Returns the new global
 * inode number on success, -1 on failure. */
int fs_create_dir(int g_dir_ino, const char *name) {
    if (g_dir_ino < (int)NINODES) return -1;
    int parent_ino = (int)ino_global2local((uint)g_dir_ino);

    block_t dir_block;
    uint    dir_data_blk;
    if (find_dirent(parent_ino, name, &dir_block, &dir_data_blk, NULL) >= 0)
        return -1;

    int slot = find_free_dirent_slot(&dir_block);
    if (slot < 0) return -1;

    int new_ino = alloc_inode();
    if (new_ino < 0) return -1;
    int new_data = alloc_block();
    if (new_data < 0) return -1;

    /* Initialise the new directory's data block with "." / ".." */
    block_t new_block;
    memset(&new_block, 0, sizeof(new_block));
    dirent_t *narr = (dirent_t *)new_block.bytes;
    narr[0].valid = 1; narr[0].inum = (uint)new_ino;    strcpy(narr[0].name, ".");
    narr[1].valid = 1; narr[1].inum = (uint)parent_ino; strcpy(narr[1].name, "..");
    block_write(new_data, &new_block);

    inode_t ni;
    memset(&ni, 0, sizeof(ni));
    ni.mode    = MODE_D | MODE_ALL;
    ni.size    = 2 * sizeof(dirent_t);
    ni.ptrs[0] = (uint)new_data;
    store_inode(new_ino, &ni);

    write_dirent(&dir_block, slot, (uint)new_ino, name);
    block_write(dir_data_blk, &dir_block);

    /* Update parent directory size. */
    inode_t din = *__load_inode(parent_ino);
    uint nused = 0;
    dirent_t *arr = (dirent_t *)dir_block.bytes;
    for (uint i = 0; i < NUM_DIRENT_BLOCK; i++)
        if (arr[i].valid) nused++;
    din.size = nused * sizeof(dirent_t);
    store_inode(parent_ino, &din);

    return (int)ino_local2global((uint)new_ino);
}

/* Remove `name` from `g_dir_ino`. For files: frees data blocks + inode. For
 * directories: only allowed when the directory is empty (other than "." and
 * "..", matching POSIX rmdir semantics). Returns 0 on success, -1 on miss. */
int fs_unlink(int g_dir_ino, const char *name) {
    if (g_dir_ino < (int)NINODES) return -1;
    int dir_ino = (int)ino_global2local((uint)g_dir_ino);

    block_t dir_block;
    uint    dir_data_blk;
    uint    target_inum;
    int slot = find_dirent(dir_ino, name, &dir_block,
                           &dir_data_blk, &target_inum);
    if (slot < 0) return -1;

    /* If target is a directory, refuse unless empty. */
    inode_t target = *__load_inode((int)target_inum);
    if (target.mode & MODE_D) {
        block_t tblock;
        block_read(target.ptrs[0], &tblock);
        dirent_t *tarr = (dirent_t *)tblock.bytes;
        for (uint i = 0; i < NUM_DIRENT_BLOCK; i++) {
            if (tarr[i].valid &&
                strcmp(tarr[i].name, ".")  != 0 &&
                strcmp(tarr[i].name, "..") != 0) {
                return -1; /* not empty */
            }
        }
    }

    free_inode((int)target_inum);

    /* Re-load the parent dir block (free_inode/store_inode trampled on
     * the buffer cache) and clear the slot. */
    block_read(dir_data_blk, &dir_block);
    dirent_t *arr = (dirent_t *)dir_block.bytes;
    arr[slot].valid = 0;
    arr[slot].inum  = 0;
    arr[slot].name[0] = '\0';
    block_write(dir_data_blk, &dir_block);

    inode_t din = *__load_inode(dir_ino);
    uint nused = 0;
    for (uint i = 0; i < NUM_DIRENT_BLOCK; i++)
        if (arr[i].valid) nused++;
    din.size = nused * sizeof(dirent_t);
    store_inode(dir_ino, &din);

    return 0;
}

/* Rename `old_name` -> `new_name` within the same directory `g_dir_ino`.
 * If `new_name` already exists it is unlinked first (POSIX semantics).
 * Returns 0 on success, -1 if `old_name` does not exist. */
int fs_rename(int g_dir_ino, const char *old_name, const char *new_name) {
    if (g_dir_ino < (int)NINODES) return -1;
    if (strcmp(old_name, new_name) == 0) return 0;
    int dir_ino = (int)ino_global2local((uint)g_dir_ino);

    /* Drop a pre-existing destination first (POSIX rename overwrites). */
    block_t probe_block;
    if (find_dirent(dir_ino, new_name, &probe_block, NULL, NULL) >= 0) {
        if (fs_unlink(g_dir_ino, new_name) != 0)
            return -1;
    }

    block_t dir_block;
    uint    dir_data_blk;
    int slot = find_dirent(dir_ino, old_name, &dir_block,
                           &dir_data_blk, NULL);
    if (slot < 0) return -1;

    dirent_t *arr = (dirent_t *)dir_block.bytes;
    strncpy(arr[slot].name, new_name, sizeof(arr[slot].name) - 1);
    arr[slot].name[sizeof(arr[slot].name) - 1] = '\0';
    block_write(dir_data_blk, &dir_block);
    return 0;
}




// [lab7-ex1] initialize fs
// This function initialize the global fs variable "fs".
//  -- read the definition of "fs_t" and "super_t" in "fs.h"
//  -- you should read superblock from disk by "block_read"
//  -- you should update the "avail_blks" by counting empty blocks in bitmap
//     (bit_test is a helper function to count)
//  -- after your initialization, the assertions should pass
void fs_init(inode_intf disk, uint ino_offset) {
    fs.ino_offset = ino_offset;
    fs.disk_read = disk->read;
    fs.disk_write = disk->write;

    block_read(0, (block_t*)&fs.superblk);
    block_read(1, &fs.bitmap);
    fs.avail_blks = RWFS_DISK_SIZE/BLOCK_SIZE;

    for (int i = 0; i < RWFS_DISK_SIZE/BLOCK_SIZE; i++) {
        if (bit_test((uchar*)&fs.bitmap, i)) {
            fs.avail_blks--;
        }
    }
    
    // fs metadata checks
    ASSERT(fs.superblk.magic == 0x6640, "fs magic number mismatch");
    ASSERT(fs.superblk.total_blks == RWFS_DISK_SIZE/BLOCK_SIZE, "incorrect disk block size");
    /* Lab7 shipped with a hard-coded `fs.avail_blks == 4069` here, matching
     * the pristine rwfs image right after mkfs. That assertion is no longer
     * meaningful once the rwfs has been written to by user code -- Doom's
     * config/savefiles and bench_rwfs both mutate the block bitmap and
     * persist across reboots (disk.img is a raw file). Replace the strict
     * equality with a plausibility check: avail_blks must be strictly less
     * than total_blks (the super/bitmap/root/inodearr blocks are always
     * allocated) and must not exceed the total. */
    ASSERT(fs.avail_blks > 0, "rwfs has no free blocks");
    ASSERT(fs.avail_blks <  fs.superblk.total_blks,
           "avail_blks must be < total_blks (metadata blocks are reserved)");
}

// [lab7-ex2]
// This function reads inodes from disk.
// You should load a block from the inode arrary on disk
// which contains the inode "ino":
//   -- calculate which block contains inode "ino"
//      (note: "ino" is local to rwfs; meaning, "ino=0" represents the root of
//             rwfs, not the entire fs)
//   -- load the block to fs.buffer_cache
//      (note: inode array starts at block INODEARR_BLOCK_START)
//   -- return the inode pointer (pointing into fs.buffer_cache)
inode_t *__load_inode(int ino) {
    ASSERT(ino < NINODES, "ino should be local to rwfs");

    int block_no = ino / (BLOCK_SIZE/sizeof(inode_t)) + INODEARR_BLOCK_START;
    
    block_read(block_no, &fs.buffer_cache);
    fs.buffer_blk_id = block_no;
    
    int inode_offset = ino % (BLOCK_SIZE/sizeof(inode_t));
    return (inode_t*)&fs.buffer_cache.bytes[inode_offset * sizeof(inode_t)];
}


// [lab7-ex2]
// write the contents of "fs.buffer_cache" (a list of inodes) back to disk
// notes:
//   -- you need to remember the block id of the cached inodes
//   -- later when you update files, remember to flush inodes when things change
void flush_inode() {
    block_write(fs.buffer_blk_id, &fs.buffer_cache);
}


// [lab7-ex2]
// read "len" bytes of contents starting from "offset"
// in the file whose inode number is "ino" (global inode number "g_ino").
// You should:
//   -- load the inode data structure
//   -- calculate which blocks (directed or indirected) contain the wanted data
//   -- copy the data to "buf"
//   -- return 0 if success; otherwise, return -1
// notes:
//   -- you can safely assume "buf" is the size of "len"
//   -- for simplicity, "len" will not exceed 1 block
int fs_read(int g_ino, int offset, int len, char *buf) {
    ASSERT(g_ino >= NINODES, "g_ino is not a global inode number");

    // I decided to support multi-block reads to refresh my memory
    // from my filesystem project in CS-5600
    
    //ASSERT(len > 0 && len <= BLOCK_SIZE, "len is invalid");
    ASSERT(len > 0 && offset + len <= FILE_SIZE, "len is invalid");
    ASSERT(offset >= 0 && offset < FILE_SIZE, "offset is invalid");

    uint ino = ino_global2local(g_ino);

    inode_t *inode = __load_inode(ino);

    if (offset + len > inode->size) {
        len = inode->size - offset;
    }

    uint start_block_idx = offset / BLOCK_SIZE; 
    uint end_block_idx = (offset + len) / BLOCK_SIZE;

    int bytes_copied = 0;

    block_t inptr_block;

    for (int i = start_block_idx; i < end_block_idx+1; i++) {
        uint block_no;
        if (i < NUM_PTRS) {
            block_no = inode->ptrs[i];
        } else {
            if (i == NUM_PTRS) {
                block_read(inode->indirect_ptr, &inptr_block);
            }

            block_no = ((uint*)inptr_block.bytes)[i-NUM_PTRS];
        }

        if (!bit_test((uchar*)&fs.bitmap, block_no)) {
            return -1;
        };

        block_t data_block;
        block_read(block_no, &data_block);

        int read_start_idx = 0;
        int read_len = BLOCK_SIZE;
        
        if (i == start_block_idx) {
            read_start_idx = offset % BLOCK_SIZE;
            read_len = BLOCK_SIZE - read_start_idx;
        }

        if (i == end_block_idx) {
            read_len = ((offset + len) % BLOCK_SIZE) - read_start_idx; 
        }

        memcpy(&buf[bytes_copied], &data_block.bytes[read_start_idx], read_len);
        bytes_copied += read_len; 
    }

    return 0;
}


// [lab7-ex3]
// return the size of the file "g_ino"
// note:
// -- check "inode_t" in fs.h
// -- "g_ino" is the global inode number
int fs_getsize(uint g_ino) {
    ASSERT(g_ino >= NINODES, "g_ino is not a global inode number");

    uint ino = ino_global2local(g_ino);

    inode_t *inode = __load_inode(ino);

    return inode->size;
}

// [lab7-ex3]
// write "len" bytes of data to the file ("g_ino") starting from "offset"
// notes:
//   -- "g_ino" is a global inode number
//   -- use "alloc_block" to allocate a block if needed
//   -- remember to update file size
//   -- remember to flush the inode
//   -- remember to flush the modified blocks
//   -- return 0 if success; otherwise, return -1
/* Rewritten for correctness.
 *
 * The original version had several bugs that manifested as silent data
 * loss once a file grew past the 10th direct-pointer block (~5 KB):
 *   1. `indirect_ptr` was a function-local, reinitialized to 0 on every
 *      call. A later fs_write() that only appended to an already-existing
 *      indirect region never re-entered the `i == NUM_PTRS` branch, so the
 *      subsequent ASSERT(indirect_ptr != 0) tripped and halted the file
 *      server.
 *   2. When the indirect block was first allocated, its contents were
 *      read from fresh disk (garbage) into the buffer cache, one entry
 *      overwritten, and the rest flushed back as garbage. Any later
 *      read that touched those stale slots would fail `bit_test`.
 *   3. The data-copy loop iterated `i < end_block_idx + 1` with
 *      end_block_idx = (offset+len)/BLOCK_SIZE, doing one spurious
 *      iteration for block-aligned writes that dereferenced an
 *      out-of-range pointer slot.
 *   4. An unused `alloc_block()` was leaked at the top of the loop on
 *      every indirect iteration.
 *   5. __load_inode()'s returned pointer was dereferenced after later
 *      block_read()s clobbered the buffer cache it pointed into.
 *
 * The new version works on a local copy of the inode, uses a local
 * buffer for the indirect block, and uses an inclusive `end_idx` so
 * only blocks actually touched by the write are visited. Writes that
 * exceed FILE_SIZE return -1 instead of FATALing. */
int fs_write(int g_ino, int offset, int len, const char *buf) {
    ASSERT(g_ino >= NINODES, "g_ino is not a global inode number");
    ASSERT(len > 0, "len must be positive");
    ASSERT(offset >= 0, "offset must be non-negative");

    if ((uint)(offset + len) > FILE_SIZE) return -1;

    uint ino = ino_global2local(g_ino);
    inode_t node = *__load_inode((int)ino);

    int old_size = (int)node.size;
    int new_size = (offset + len > old_size) ? (offset + len) : old_size;
    int old_nblk = DIV_ROUND_UP(old_size, BLOCK_SIZE);
    int new_nblk = DIV_ROUND_UP(new_size, BLOCK_SIZE);

    block_t indir;
    int indir_loaded = 0, indir_modified = 0;

    if (old_nblk > NUM_PTRS) {
        ASSERT(node.indirect_ptr != 0, "indirect_ptr missing on existing indirect file");
        block_read((int)node.indirect_ptr, &indir);
        indir_loaded = 1;
    }

    for (int i = old_nblk; i < new_nblk; i++) {
        if (i < NUM_PTRS) {
            int b = alloc_block();
            if (b < 0) return -1;
            node.ptrs[i] = (uint)b;
        } else {
            if (i == NUM_PTRS) {
                int ib = alloc_block();
                if (ib < 0) return -1;
                node.indirect_ptr = (uint)ib;
                memset(indir.bytes, 0, sizeof(indir.bytes));
                indir_loaded  = 1;
                indir_modified = 1;
            }
            int b = alloc_block();
            if (b < 0) return -1;
            ((uint *)indir.bytes)[i - NUM_PTRS] = (uint)b;
            indir_modified = 1;
        }
    }

    node.size = (uint)new_size;

    if (indir_modified) {
        block_write((int)node.indirect_ptr, &indir);
    }

    store_inode((int)ino, &node);

    int start_idx = offset / BLOCK_SIZE;
    int end_idx   = (offset + len - 1) / BLOCK_SIZE;

    int copied = 0;
    for (int i = start_idx; i <= end_idx; i++) {
        uint bno;
        if (i < NUM_PTRS) {
            bno = node.ptrs[i];
        } else {
            if (!indir_loaded) {
                block_read((int)node.indirect_ptr, &indir);
                indir_loaded = 1;
            }
            bno = ((uint *)indir.bytes)[i - NUM_PTRS];
        }
        if (bno == 0) return -1;

        int wstart = 0;
        int wlen   = BLOCK_SIZE;
        if (i == start_idx) {
            wstart = offset % BLOCK_SIZE;
            wlen   = BLOCK_SIZE - wstart;
        }
        if (i == end_idx) {
            int tail = (offset + len) - (i * BLOCK_SIZE);
            wlen = tail - wstart;
        }
        if (wlen <= 0) continue;

        block_t data;
        if (wstart != 0 || wlen != BLOCK_SIZE) {
            block_read((int)bno, &data);
        }
        memcpy(&data.bytes[wstart], &buf[copied], (size_t)wlen);
        block_write((int)bno, &data);
        copied += wlen;
    }

    /* Invalidate the inode/data buffer cache so the next __load_inode()
     * or fs_read() starts from a fresh disk read. */
    fs.buffer_blk_id = (uint)-1;

    return 0;
}
