/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: generate disk image (disk.img) and QEMU ROM image (qemuROM.bin)
 * Layout on disk (see library/file/disk.h):
 *     2MB EGOS + system server binaries;
 *     FILE_SYS_DISK_SIZE (16MB) treedisk (apps, splash, optional IWAD, etc.);
 *     2MB RWFS (when RWFSON).
 * Images are padded with zeros to 32MB for QEMU / SD expectations.
 */

#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <assert.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "inode.h"
#include "fs.h"
#include "file1.h"

#undef printf  // cancel my_printf definition
#include <stdio.h>

char* egos_binaries[] = {"./egos.bin",
                         "../build/release/sys_proc.elf",
                         "../build/release/sys_terminal.elf",
                         "../build/release/sys_file.elf",
                         "../build/release/sys_shell.elf"
                         /* "./images/Bohr.bmp" - for video demo (student TODO) */};
#define EGOS_BIN_NUM ((sizeof(egos_binaries) / sizeof(char*)))

char bin_dir[256] = "./   6 ../   0 ";
char* contents[]  = {
    "./   0 ../   0 home/   1 bin/   6 ",
    "./   1 ../   0 cs6640/ 2 ta/    3 fs/       4 ",
    "./   2 ../   1 README  5 rwfs/  128 ",
    "./   3 ../   1 ",
    "./   4 ../   1 ",
    "Welcome to CS6640 labs. \nThis OS is tailored from egos-2000 (https://github.com/yhzhang0128/egos-2000).\n",
    bin_dir};
#define BIN_DIR_INODE ((sizeof(contents) / sizeof(char*)) - 1)

#define DISK_IMAGE_BYTES (32U * 1024U * 1024U)

char inode[SIZE_2MB], tmp[512];
char exec[SIZE_2MB];
static char fs[FILE_SYS_DISK_SIZE];
char rwfs[SIZE_2MB];

static char zeros_2mb[SIZE_2MB];

static int pad_image(int fd, int sz, unsigned target) {
    while (sz < (int)target) {
        unsigned need = target - (unsigned)sz;
        unsigned n    = need > SIZE_2MB ? SIZE_2MB : need;
        int w         = write(fd, zeros_2mb, n);
        if (w != (int)n)
            return -1;
        sz += w;
    }
    return sz;
}

int load_file(char* file_name, char* dst) {
    struct stat st;
    stat(file_name, &st);
    int fd = open(file_name, O_RDONLY);
    for (uint nread = 0; nread < st.st_size;) {
        nread += read(fd, dst + nread, st.st_size - nread);
    }
    close(fd);

    return st.st_size;
}

/* Stream a large file into treedisk (avoid mkfs's 2MB inode[] buffer). */
static int pack_file_blocks(inode_intf filesys, uint ino, const char* path) {
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t total = (size_t)st.st_size;
    size_t off   = 0;
    uint   b     = 0;
    while (off < total) {
        block_t block;
        memset(&block, 0, sizeof(block));
        size_t chunk = total - off;
        if (chunk > BLOCK_SIZE)
            chunk = BLOCK_SIZE;
        ssize_t n = read(fd, block.bytes, chunk);
        if (n < 0 || (size_t)n != chunk) {
            close(fd);
            return -1;
        }
        if (filesys->write(filesys, ino, b++, &block) != 0) {
            close(fd);
            return -1;
        }
        off += (size_t)n;
    }
    close(fd);
    return (int)total;
}

#define CS6640_DIR_INO 2

/* Exact byte length for treedisk files (WAD); ramdisk layout matches kernel. */
static void set_treedisk_inode_byte_size(uint ino, uint32_t nbytes) {
    uint ipb = INODES_PER_BLOCK;
    uint blk = 1 + ino / ipb;
    uint idx = ino % ipb;
    union treedisk_block* ib = (union treedisk_block*)(fs + blk * BLOCK_SIZE);
    ib->inodeblock.inodes[idx].byte_size = nbytes;
}

static const char* find_doom1_wad(char* buf, size_t bufsz) {
    static const char* candidates[] = {
        "../doomgeneric/doom1.wad",
        "../doomgeneric/DOOM1.WAD",
    };
    struct stat st;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (stat(candidates[i], &st) == 0) {
            snprintf(buf, bufsz, "%s", candidates[i]);
            return buf;
        }
    }
    (void)bufsz;
    return NULL;
}

static const char* find_egos_logo(char* buf, size_t bufsz) {
    static const char* candidates[] = {
        "../assets/egos_logo.bin",
        "assets/egos_logo.bin",
    };
    struct stat st;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (stat(candidates[i], &st) == 0) {
            snprintf(buf, bufsz, "%s", candidates[i]);
            return buf;
        }
    }
    (void)bufsz;
    return NULL;
}

static const char* find_boot_sfx(char* buf, size_t bufsz) {
    static const char* candidates[] = {
        "../assets/boot_sfx.lmp",
        "assets/boot_sfx.lmp",
    };
    struct stat st;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (stat(candidates[i], &st) == 0) {
            snprintf(buf, bufsz, "%s", candidates[i]);
            return buf;
        }
    }
    (void)bufsz;
    return NULL;
}

/* /home/cs6640 listing: README, rwfs, optional doom1.wad, optional egos_logo.bin */
static void write_cs6640_dir(inode_intf filesys, int wad_ino, int have_logo) {
    int n = snprintf(inode, BLOCK_SIZE, "./   2 ../   1 README  5 rwfs/  128 ");
    assert(n > 0 && n < (int)BLOCK_SIZE);
    if (wad_ino >= 0)
        n += snprintf(inode + n, BLOCK_SIZE - (unsigned)n, "doom1.wad%4d ",
                        wad_ino);
    if (have_logo)
        n += snprintf(inode + n, BLOCK_SIZE - (unsigned)n, "egos_logo.bin%4d ",
                      EGOS_LOGO_INO);
    inode[BLOCK_SIZE - 1] = '\0';
    filesys->write(filesys, CS6640_DIR_INO, 0, (void*)inode);
}

int getsize(inode_intf bs, uint ino) {
    return FILE_SYS_DISK_SIZE / BLOCK_SIZE;
}

int setsize(inode_intf bs, uint ino, uint newsize) {
    assert(0);
}

int ramread(inode_intf bs, uint ino, uint offset, block_t* block) {
    memcpy(block, fs + offset * BLOCK_SIZE, BLOCK_SIZE);
    return 0;
}

int ramwrite(inode_intf bs, uint ino, uint offset, block_t* block) {
    memcpy(fs + offset * BLOCK_SIZE, block, BLOCK_SIZE);
    return 0;
}

void mkrwfs();

int main() {
    /* Write the kernel and system server binaries into exec[]. */
    printf("[INFO] Load %ld kernel binary files\n", EGOS_BIN_NUM);
    for (uint i = 0; i < EGOS_BIN_NUM; i++) {
        int sz = load_file(egos_binaries[i], exec + i * EGOS_BIN_MAX_NBYTE);
        printf("[INFO] Load %s: %d bytes\n", egos_binaries[i], sz);
    }

    /* Initialize the file system using the fs[] buffer as a ramdisk. */
    printf("MKFS is using *%s*\n", FILESYS == 0 ? "mydisk" : "treedisk");
    struct inode_store ramdisk = (struct inode_store){.read    = ramread,
                                                      .write   = ramwrite,
                                                      .getsize = getsize,
                                                      .setsize = setsize};
    (FILESYS == 0) ? assert(mydisk_create(&ramdisk, 0, NINODES) >= 0)
                   : assert(treedisk_create(&ramdisk, 0, NINODES) >= 0);
    inode_intf filesys =
        (FILESYS == 0) ? mydisk_init(&ramdisk, 0) : treedisk_init(&ramdisk, 0);

    /* Write to inode 0..BIN_DIR_INODE-1 in the file system. */
    for (uint ino = 0; ino < BIN_DIR_INODE; ino++) {
        printf("[INFO] Load ino=%d, %ld bytes\n", ino, strlen(contents[ino]));
        strncpy(inode, contents[ino], BLOCK_SIZE);
        filesys->write(filesys, ino, 0, (void*)inode);
    }

    /* XR24 boot splash at inode EGOS_LOGO_INO; user ELFs use 9,10,... */
    int have_logo = 0;
    {
        char logopath[256];
        const char* logo = find_egos_logo(logopath, sizeof(logopath));
        if (logo) {
            int lsz = pack_file_blocks(filesys, EGOS_LOGO_INO, logo);
            if (lsz < 0) {
                printf("[WARN] Could not read %s; RAMFB splash not packed\n",
                       logo);
            } else {
                printf("[INFO] Load ino=%d, egos_logo %s: %d bytes\n",
                       EGOS_LOGO_INO, logo, lsz);
                set_treedisk_inode_byte_size(EGOS_LOGO_INO, (uint32_t)lsz);
                have_logo = 1;
            }
        } else {
            printf("[INFO] No egos_logo.bin; RAMFB will use solid fill at boot\n");
        }
    }

    /* DMX boot sound effect at inode EGOS_BOOT_SFX_INO. Played by virtio-snd
     * shortly after the splash appears; absent file just disables the SFX. */
    {
        char sfxpath[256];
        const char* sfx = find_boot_sfx(sfxpath, sizeof(sfxpath));
        if (sfx) {
            int ssz = pack_file_blocks(filesys, EGOS_BOOT_SFX_INO, sfx);
            if (ssz < 0) {
                printf("[WARN] Could not read %s; boot SFX not packed\n", sfx);
            } else {
                printf("[INFO] Load ino=%d, boot_sfx %s: %d bytes\n",
                       EGOS_BOOT_SFX_INO, sfx, ssz);
                set_treedisk_inode_byte_size(EGOS_BOOT_SFX_INO, (uint32_t)ssz);
            }
        } else {
            printf("[INFO] No boot_sfx.lmp; boot will be silent\n");
        }
    }

    /* Write to one inode for each user application.
     * BIN_DIR_INODE + 1 is EGOS_LOGO_INO (7), BIN_DIR_INODE + 2 is
     * EGOS_BOOT_SFX_INO (8); user ELFs start one inode after that. */
    uint app_ino = BIN_DIR_INODE + 3;
    DIR* dp      = opendir("../build/release/user");
    assert(dp != NULL);
    for (struct dirent* ep = readdir(dp); ep != NULL; ep = readdir(dp)) {
        if (strstr(ep->d_name, ".elf")) {
            sprintf(tmp, "../build/release/user/%s", ep->d_name);
            int file_size = load_file(tmp, inode);
            printf("[INFO] Load ino=%d, %s: %d bytes\n", app_ino, ep->d_name,
                   file_size);

            /* Write the ELF format application binary into inode app_ino. */
            for (uint b = 0; b * BLOCK_SIZE < file_size; b++)
                filesys->write(filesys, app_ino, b,
                               (void*)(inode + b * BLOCK_SIZE));

            /* Add the corresponding file entry into the /bin directory. */
            ep->d_name[strlen(ep->d_name) - 4] = 0;
            sprintf(tmp, "%s%4d ", ep->d_name, app_ino++);
            strcat(bin_dir, tmp);
        }
    }
    closedir(dp);
    filesys->write(filesys, BIN_DIR_INODE, 0, (void*)bin_dir);
    printf("[INFO] Load ino=%ld, %s\n", BIN_DIR_INODE, bin_dir);

    /* Doom IWAD: place doom1.wad (or DOOM1.WAD) in ../doomgeneric/ before `make install`. */
    int wad_ino = -1;
    {
        char wadpath[256];
        const char* wad = find_doom1_wad(wadpath, sizeof(wadpath));
        if (wad) {
            uint w_ino = app_ino++;
            int wsz    = pack_file_blocks(filesys, w_ino, wad);
            if (wsz < 0) {
                printf("[WARN] Could not read %s; IWAD not packed\n", wad);
            } else {
                printf("[INFO] Load ino=%u, IWAD %s: %d bytes\n", w_ino, wad,
                       wsz);
                set_treedisk_inode_byte_size(w_ino, (uint32_t)wsz);
                wad_ino = (int)w_ino;
            }
        } else {
            printf("[INFO] No ../doomgeneric/doom1.wad (or DOOM1.WAD); "
                   "Doom has no IWAD on disk\n");
        }
    }

    write_cs6640_dir(filesys, wad_ino, have_logo);

#ifdef RWFSON
    mkrwfs();
#endif

    /* Generate the disk image file. */
    int fd  = open("disk.img", O_CREAT | O_WRONLY, 0666);
    assert(fd >= 0);
    int sz1 = (int)write(fd, exec, SIZE_2MB);
    assert(sz1 == (int)SIZE_2MB);
    sz1 += (int)write(fd, fs, FILE_SYS_DISK_SIZE);
    assert(sz1 == (int)(SIZE_2MB + FILE_SYS_DISK_SIZE));
    sz1 += (int)write(fd, rwfs, SIZE_2MB);
    sz1 = pad_image(fd, sz1, DISK_IMAGE_BYTES);
    assert(sz1 == (int)DISK_IMAGE_BYTES);
    close(fd);

    /* Generate the QEMU ROM image file (32MB pflash; 2MB exec + filesystem + zero pad). */
    fd = open("qemuROM.bin", O_CREAT | O_WRONLY, 0666);
    assert(fd >= 0);
    int sz2 = (int)write(fd, exec, SIZE_2MB);
    for (unsigned off = 0; off < FILE_SYS_DISK_SIZE; off += SIZE_2MB) {
        unsigned chunk = FILE_SYS_DISK_SIZE - off;
        if (chunk > SIZE_2MB)
            chunk = SIZE_2MB;
        sz2 += (int)write(fd, fs + off, chunk);
    }
    sz2 = pad_image(fd, sz2, DISK_IMAGE_BYTES);
    assert(sz2 == (int)DISK_IMAGE_BYTES);
    close(fd);
    printf("[INFO] Finish making the image files\n");
    return 0;
}

static void mk_entry(dirent_t* entries, int i, int inum, char *name) {
    entries[i].valid = 1;
    entries[i].inum = inum;
    strcpy(entries[i].name, name);
}

void mkrwfs() {
    super_t *super = (super_t*)rwfs;
    super->magic = 0x6640;
    super->total_blks = sizeof(rwfs) / BLOCK_SIZE;

    unsigned char *map = (unsigned char*) &rwfs[BLOCK_SIZE];
    // 0: super block
    // 1: bitmap
    // 2--11: inodes
    // 12+0: root data block
    // +1: file1 data block
    // +2: dir1 data block
    // +3: file2 indirect block
    // +4-+13: file2 data block1--10
    // +14: file2 first indirect data block (12+14=26)
    // total: 27
    for (int i=0; i<27; i++) {
        map[i/8] |= (1 << (i%8));
    }

    inode_t *inodes = (inode_t*) &rwfs[INODEARR_BLOCK_START * BLOCK_SIZE];

    int root_ino = 0;  /* root-> /home/cs6640/rwfs/ */
    int root_data_blk = DATA_BLOCK_START;
    int file1_ino = 1;
    int file1_data_blk = DATA_BLOCK_START + 1;
    int dir1_ino = 2;
    int dir1_data_blk = DATA_BLOCK_START + 2;
    int file2_ino = 3;
    int file2_indirect_blk = DATA_BLOCK_START + 3;
    int file2_data_blks[11] = {
        DATA_BLOCK_START + 4,
        DATA_BLOCK_START + 5,
        DATA_BLOCK_START + 6,
        DATA_BLOCK_START + 7,
        DATA_BLOCK_START + 8,
        DATA_BLOCK_START + 9,
        DATA_BLOCK_START + 10,
        DATA_BLOCK_START + 11,
        DATA_BLOCK_START + 12,
        DATA_BLOCK_START + 13,
        DATA_BLOCK_START + 14,
    };
    dirent_t *entries;
    char *data;

    // root
    inode_t *root = &inodes[root_ino];
    root->mode = MODE_D | MODE_ALL;
    root->pads[0] = 0xdeadbeef;
    root->ptrs[0] = root_data_blk;
    entries = (dirent_t*) &rwfs[BLOCK_SIZE*root_data_blk];
    mk_entry(entries, 0, root_ino, ".");
    mk_entry(entries, 1, 2, "..");  /* ..-> /home/cs6640/ */
    //   root/file1.txt
    mk_entry(entries, 2, file1_ino, "file1.txt");
    //   root/dir1
    mk_entry(entries, 3, dir1_ino, "dir1");
    root->size = 4 * sizeof(dirent_t);

    // dir1
    inode_t *dir1 = &inodes[dir1_ino];
    dir1->mode = MODE_D | MODE_ALL;
    dir1->pads[0] = 0xdeadbeef;
    dir1->ptrs[0] = dir1_data_blk;
    //   dir1/file2.txt
    entries = (dirent_t*) &rwfs[BLOCK_SIZE*dir1_data_blk];
    mk_entry(entries, 0, dir1_ino, ".");
    mk_entry(entries, 1, root_ino, "..");
    mk_entry(entries, 2, file2_ino, "file2.txt");
    dir1->size = 3 * sizeof(dirent_t);

    // file1.txt
    inode_t *file1 = &inodes[file1_ino];
    file1->mode = MODE_F | MODE_ALL;
    file1->pads[0] = 0xdeadbeef;
    file1->ptrs[0] = file1_data_blk;
    // contents
    data= (char*) &rwfs[BLOCK_SIZE*file1_data_blk];
    strcpy(data, "hello world");
    file1->size = strlen("hello world");

    // file2.txt
    inode_t *file2 = &inodes[file2_ino];
    file2->mode = MODE_F | MODE_ALL;
    file2->pads[0] = 0xdeadbeef;
    file2->indirect_ptr = file2_indirect_blk;
    for (int i=0; i<NUM_PTRS; i++) { // direct data block
        file2->ptrs[i] = file2_data_blks[i];
    }
    // indirect data blocks
    * ((uint*) &rwfs[BLOCK_SIZE*file2_indirect_blk]) = file2_data_blks[10];

    // contents
    char hex[] = "0123456789abcdef,";
    int fsz = BLOCK_SIZE * 11;

    char *start = (char*) &rwfs[BLOCK_SIZE*file2_data_blks[0]];
    for (int i=0; i<fsz/17; i++) {
        memcpy(start, hex, 17);
        start += 17;
    }
    file2->size = fsz;
}
