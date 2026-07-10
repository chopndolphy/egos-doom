// dev_ramfb.c — ramfb framebuffer driver

#include "egos.h"
#include "disk.h"
#include "file1.h"
#include "inode.h"
#include "string.h"

#define SCREEN_W   1280
#define SCREEN_H   800
#define SCREEN_BPP 4
#define SCREEN_SIZE (SCREEN_W * SCREEN_H * SCREEN_BPP)
#define SCREEN_STRIDE 0 // qemu calculates this if left to zero

// Boot splash is stored on disk at 1/LOGO_SCALE of the screen resolution to
// cut the number of disk blocks read at boot by LOGO_SCALE^2. We
// nearest-neighbor upscale it back to full size in-place after loading.
// Must match SCALE_DOWN in scripts/convert_xr24.py.
#define LOGO_SCALE 2
#define LOGO_W     (SCREEN_W / LOGO_SCALE)
#define LOGO_H     (SCREEN_H / LOGO_SCALE)
#define LOGO_SIZE  (LOGO_W * LOGO_H * SCREEN_BPP)

// DRM fourcc XR24 = 32-bit XRGB8888, i.e. how pixels are store in memory
#define DRM_FORMAT_XRGB8888  0x34325258UL

static uint * const framebuffer = (uint *)RAMFB_BASE;
uint *ramfb = (uint *)RAMFB_BASE;

// FWCFG or Firmware Config is how we initialize the screen, using dma transfers
#define FWCFG_BASE     0x10100000UL
#define FWCFG_DMA_HI   REGW(FWCFG_BASE, 0x10) // write phys addr high 32 bits
#define FWCFG_DMA_LO   REGW(FWCFG_BASE, 0x14) // write phys addr low 32 bits
#define FWCFG_FILE_DIR 0x0019 // built in selector for the file directory

// DMA control flags
#define DMA_CTL_READ    0x02
#define DMA_CTL_SELECT  0x08
#define DMA_CTL_WRITE   0x10

// *** All fields must be in big-endian ***
typedef struct __attribute__((packed)) {
    uint control; // high 16 = selector, low 16 = CTL flags
    uint len;     // length of transfer
    uint addr_hi; // high 32 bits of target phys addr (always 0 for our 32-bit arch)
    uint addr_lo; // low 32 bits of target phys addr
} FWCfgDmaAccess;

static FWCfgDmaAccess dma_desc __attribute__((aligned(4)));

// issues one fw_cfg DMA transfer and waits for completion
// buf is the phys addr of the transfer buffer
static void fwcfg_dma(uint control, uint len, uint buf) {
    dma_desc.control  = __builtin_bswap32(control);
    dma_desc.len      = __builtin_bswap32(len);
    dma_desc.addr_hi  = 0;
    dma_desc.addr_lo  = __builtin_bswap32(buf);

    uint desc_phys = (uint)&dma_desc;
    FWCFG_DMA_HI = 0;
    FWCFG_DMA_LO = __builtin_bswap32(desc_phys);

    // poll until qemu clears all bits except possibly the error bit
    while (__builtin_bswap32(dma_desc.control) & ~1U);

    // check for errors
    if (__builtin_bswap32(dma_desc.control) & 1U) {
        FATAL("fwcfg_dma: DMA error (control=0x%x)", dma_desc.control);
    }
}

// fw_cfg file in the fw_cfg directory
// *** All fields are big-endian ***
typedef struct __attribute__((packed)) {
    uint   size;
    ushort select;
    ushort reserved;
    char   name[56];
} FWCfgFile;

static FWCfgFile fw_file __attribute__((aligned(4)));

// Config information for the RAM framebuffer
// *** All fields must be in big-endian ***
typedef struct __attribute__((packed)) {
    uint addr_hi;  // high 32 bits of framebuffer phys addr
    uint addr_lo;  // low  32 bits of framebuffer phys addr
    uint fmt;      // DRM fourcc pixel format
    uint flags;    // must be 0
    uint w;        // width in pixels
    uint h;        // height in pixels
    uint stride;   // bytes per row (0 = auto)
} RamFBCfg;

static RamFBCfg ramfb_cfg __attribute__((aligned(4)));

static void fs_read_block(uint disk_bno, block_t* b) {
    earth->disk_read(FILE_SYS_DISK_START + disk_bno, 1, b->bytes);
}

static block_no ramfb_log_shift_r(block_no x, uint nbits) {
    if (nbits >= sizeof(block_no) * 8)
        return 0;
    return x >> nbits;
}

static uint ramfb_log_rpb;

static void ramfb_init_log_rpb(void) {
    if (ramfb_log_rpb)
        return;
    do {
        ramfb_log_rpb++;
    } while (((REFS_PER_BLOCK - 1) >> ramfb_log_rpb) != 0);
}

/* Load ino's inode off disk. Costs one superblock read + one inode block
 * read. The caller must keep the backing inode block alive as long as it
 * dereferences the returned pointer. Returns 0 on success, -1 on failure. */
static int ramfb_load_inode(uint ino, union treedisk_block* inodeblk,
                            struct treedisk_inode** out_in) {
    union treedisk_block super;
    fs_read_block(0, (block_t*)&super);
    uint max_in = super.superblock.n_inodeblocks * INODES_PER_BLOCK;
    if (ino >= max_in)
        return -1;
    uint inode_blockno = 1 + ino / INODES_PER_BLOCK;
    fs_read_block(inode_blockno, (block_t*)inodeblk);
    *out_in = &inodeblk->inodeblock.inodes[ino % INODES_PER_BLOCK];
    return 0;
}

/* Cache of the current root-to-leaf path of indirect blocks. For sequential
 * reads of an inode, only the deepest indirect block changes often; the root
 * typically never changes. Index 0 = root, higher indices = deeper levels.
 * A cached slot with bno == 0 is empty. (Block 0 is the superblock, which
 * is never an indirect block, so 0 is safe to use as the "empty" sentinel.) */
#define RAMFB_MAX_INDIR_LEVELS 4
struct ramfb_indir_slot {
    block_no               bno;
    union treedisk_block   blk;
};
static struct ramfb_indir_slot ramfb_indir_cache[RAMFB_MAX_INDIR_LEVELS]
    __attribute__((aligned(4)));

static void ramfb_indir_cache_reset(void) {
    for (uint i = 0; i < RAMFB_MAX_INDIR_LEVELS; i++)
        ramfb_indir_cache[i].bno = 0;
}

/* Read one data block at logical offset from the given already-loaded inode.
 * Caches indirect blocks across calls via ramfb_indir_cache so that
 * sequential reads only incur a disk read on the actual data block (plus
 * an occasional re-read at a given level when that level's indirect block
 * changes, e.g. every REFS_PER_BLOCK = 128 data blocks for the deepest
 * level). Combined with loading the inode once up front this gets us very
 * close to one disk read per logo block. */
static int ramfb_treedisk_read(const struct treedisk_inode* inode,
                               block_no offset, block_t* block) {
    if (offset >= inode->nblocks) {
        memset(block, 0, BLOCK_SIZE);
        return -1;
    }

    ramfb_init_log_rpb();
    uint nlevels = 0;
    if (inode->nblocks > 0)
        while (ramfb_log_shift_r(inode->nblocks - 1, nlevels * ramfb_log_rpb) !=
               0) {
            nlevels++;
        }

    ASSERT(nlevels <= RAMFB_MAX_INDIR_LEVELS,
           "ramfb_treedisk_read: tree too deep");

    block_no b     = inode->root;
    uint     depth = 0;
    while (nlevels > 0) {
        if (b == 0) {
            memset(block, 0, BLOCK_SIZE);
            return 0;
        }
        struct ramfb_indir_slot* slot = &ramfb_indir_cache[depth];
        if (slot->bno != b) {
            fs_read_block(b, (block_t*)&slot->blk);
            slot->bno = b;
            // deeper levels are no longer on our path; drop their cache entries
            for (uint d = depth + 1; d < RAMFB_MAX_INDIR_LEVELS; d++)
                ramfb_indir_cache[d].bno = 0;
        }
        nlevels--;
        uint index = ramfb_log_shift_r(offset, nlevels * ramfb_log_rpb) %
                     REFS_PER_BLOCK;
        b = slot->blk.indirblock.refs[index];
        depth++;
    }

    if (b == 0) {
        memset(block, 0, BLOCK_SIZE);
        return 0;
    }
    fs_read_block(b, block);
    return 0;
}

/* Read up to `maxlen` bytes from the data of treedisk inode `ino` into
 * `out`. Sets `*out_nbytes` to how many bytes were actually copied. Uses
 * the same low-level treedisk helpers we use for the boot splash so that
 * other early-boot consumers (e.g. the virtio-snd boot SFX) can pull a
 * file off disk before the syscall-level FS server is up. Returns 0 on
 * success, -1 on failure (bad inode, empty file, disk error, etc.). */
int load_disk_inode_bytes(uint ino, char* out, uint maxlen, uint* out_nbytes) {
    if (out == NULL || out_nbytes == NULL) return -1;
    *out_nbytes = 0;

    union treedisk_block   inodeblk;
    struct treedisk_inode* inode;
    if (ramfb_load_inode(ino, &inodeblk, &inode) < 0) return -1;

    uint total = inode->byte_size != 0 ? inode->byte_size
                                       : inode->nblocks * BLOCK_SIZE;
    if (total == 0) return -1;
    if (total > maxlen) total = maxlen;

    block_t blk;
    ramfb_indir_cache_reset();
    uint off = 0;
    for (block_no bno = 0; off < total; bno++) {
        if (ramfb_treedisk_read(inode, bno, &blk) < 0) return -1;
        uint chunk = BLOCK_SIZE;
        if (off + chunk > total) chunk = total - off;
        memcpy(out + off, blk.bytes, chunk);
        off += chunk;
    }
    *out_nbytes = off;
    return 0;
}

/* Earth's physical page allocator: one 4 KiB page per call. We use it to
 * back a persistent cache of the low-res logo so we don't burn 1 MB of
 * .bss on it AND don't have to re-read it from disk every time an app
 * exits. ~1 MB out of ~24 MB of page pool is a fine trade for a
 * near-instant redraw. */
void* pmalloc(int clear_page);
void  pfree(void* paddr);

/* The low-res logo is exactly LOGO_SIZE / PAGE_SIZE = 250 pages, and exactly
 * PAGE_SIZE / BLOCK_SIZE = 8 disk blocks fit in each page, so every disk
 * block lands cleanly within one page (no split reads). */
#define LOGO_NPAGES       (LOGO_SIZE / PAGE_SIZE)
#define BLOCKS_PER_PAGE   (PAGE_SIZE / BLOCK_SIZE)

/* Persistent low-res logo cache. Allocated on first successful load and
 * held for the lifetime of the OS so ramfb_reset_logo() is a pure
 * RAM-to-RAM blit with no disk I/O. 250 * 4 = 1000 bytes of .bss. */
static char* ramfb_logo_pages[LOGO_NPAGES];
static int   ramfb_logo_cached;

static void ramfb_logo_pages_free(uint n) {
    for (uint i = 0; i < n; i++) {
        if (ramfb_logo_pages[i]) {
            pfree(ramfb_logo_pages[i]);
            ramfb_logo_pages[i] = 0;
        }
    }
}

/* Nearest-neighbor upscale from the cached low-res pages into the
 * framebuffer, one row at a time. Source rows are LOGO_W * 4 = 2560 bytes
 * < PAGE_SIZE, so each row may fit entirely inside one page or span the
 * boundary into the next page; we handle both with two slices. */
static void ramfb_blit_logo_from_cache(void) {
    for (int y = 0; y < SCREEN_H; y++) {
        uint src_byte = (y / LOGO_SCALE) * (LOGO_W * SCREEN_BPP);
        uint page_idx = src_byte / PAGE_SIZE;
        uint page_off = src_byte % PAGE_SIZE;
        // First slice: up to end-of-page or end-of-row, whichever comes first.
        uint first_bytes = PAGE_SIZE - page_off;
        if (first_bytes > LOGO_W * SCREEN_BPP)
            first_bytes = LOGO_W * SCREEN_BPP;
        const uint* src0 =
            (const uint*)(ramfb_logo_pages[page_idx] + page_off);
        uint        n0   = first_bytes / SCREEN_BPP;
        // Second slice (if row spans into the next page): starts at offset 0.
        const uint* src1 =
            (n0 < LOGO_W) ? (const uint*)ramfb_logo_pages[page_idx + 1] : 0;

        uint* dst_row = &framebuffer[y * SCREEN_W];
        for (int x = 0; x < SCREEN_W; x++) {
            uint sx = x / LOGO_SCALE;
            dst_row[x] = sx < n0 ? src0[sx] : src1[sx - n0];
        }
    }
}

/* Load the boot splash from disk into the logo cache and blit it onto the
 * framebuffer. Called once from ramfb_init(); subsequent displays of the
 * logo (e.g. via ramfb_reset_logo) reuse the cached pages. */
static int ramfb_try_load_logo(void) {
    // Compile-time invariants that keep the indexing below simple.
    _Static_assert(LOGO_SIZE % PAGE_SIZE == 0,
                   "LOGO_SIZE must be a whole number of pages");
    _Static_assert(PAGE_SIZE % BLOCK_SIZE == 0,
                   "PAGE_SIZE must be a multiple of BLOCK_SIZE");

    if (ramfb_logo_cached) {
        // Already loaded (should not happen from ramfb_init, but be safe).
        ramfb_blit_logo_from_cache();
        return 1;
    }

    // Load the superblock + inode block ONCE up front instead of doing it
    // per-data-block inside ramfb_treedisk_read. Saves 2 disk reads per
    // logo block, which matters a lot over ~2000 blocks.
    union treedisk_block inodeblk;
    struct treedisk_inode* inode;
    if (ramfb_load_inode(EGOS_LOGO_INO, &inodeblk, &inode) < 0)
        return 0;

    uint total = inode->byte_size != 0 ? inode->byte_size
                                       : inode->nblocks * BLOCK_SIZE;
    if (total == 0)
        return 0;

    // Grab our cache pages. pmalloc returns cleared pages, so any region
    // not filled by disk reads stays black.
    for (uint i = 0; i < LOGO_NPAGES; i++) {
        ramfb_logo_pages[i] = (char*)pmalloc(1);
        if (!ramfb_logo_pages[i]) {
            ramfb_logo_pages_free(i);
            return 0;
        }
    }

    uint nbytes = total < LOGO_SIZE ? total : LOGO_SIZE;
    uint off    = 0;
    block_t blk;

    ramfb_indir_cache_reset();
    for (block_no bno = 0; off < nbytes; bno++) {
        if (ramfb_treedisk_read(inode, bno, &blk) < 0) {
            ramfb_logo_pages_free(LOGO_NPAGES);
            return 0;
        }
        uint chunk = BLOCK_SIZE;
        if (off + chunk > nbytes)
            chunk = nbytes - off;
        // A BLOCK_SIZE-aligned write of <= BLOCK_SIZE bytes always stays
        // inside one page because PAGE_SIZE % BLOCK_SIZE == 0.
        uint page_idx = off / PAGE_SIZE;
        uint page_off = off % PAGE_SIZE;
        memcpy(ramfb_logo_pages[page_idx] + page_off, blk.bytes, chunk);
        off += chunk;
    }

    ramfb_logo_cached = 1;
    ramfb_blit_logo_from_cache();
    return 1;
}

// initializes the RAM framebuffer. called during boot
void ramfb_init() {
    ASSERT(RAMFB_BASE + SCREEN_SIZE <= 0x82000000UL,
           "framebuffer overflows QEMU's 32MB RAM");

    // get the count of fw_cfg files
    uint n_files = 0;
    fwcfg_dma((FWCFG_FILE_DIR << 16) | DMA_CTL_SELECT | DMA_CTL_READ, sizeof(uint), (uint)&n_files);
    n_files = __builtin_bswap32(n_files);

    if (n_files == 0 || n_files > 128) {
        FATAL("ramfb_init: bad file count %d", n_files);
    }

    // find the ramfb config file
    ushort ramfb_sel = 0;
    for (uint i = 0; i < n_files; i++) {
        fwcfg_dma(DMA_CTL_READ, sizeof(FWCfgFile), (uint)&fw_file);
        if (strcmp(fw_file.name, "etc/ramfb") == 0) {
            ramfb_sel = __builtin_bswap16(fw_file.select);
            // we dont break here to drain the dma stream
        }
    }

    if (ramfb_sel == 0) {
        FATAL("ramfb_init: etc/ramfb not found");
    }

    // Clear the framebuffer to black BEFORE handing it to QEMU. Otherwise
    // whatever RAM garbage is at RAMFB_BASE would flash on screen for the
    // brief moment between registering the framebuffer and loading the
    // logo. Then the user sees black until the upscale blit in
    // ramfb_try_load_logo fills the screen all at once.
    memset(framebuffer, 0x00, SCREEN_SIZE);

    // write the ramfb config file
    ramfb_cfg.addr_hi = 0;
    ramfb_cfg.addr_lo = __builtin_bswap32((uint)framebuffer);
    ramfb_cfg.fmt     = __builtin_bswap32(DRM_FORMAT_XRGB8888);
    ramfb_cfg.flags   = 0;
    ramfb_cfg.w       = __builtin_bswap32(SCREEN_W);
    ramfb_cfg.h       = __builtin_bswap32(SCREEN_H);
    ramfb_cfg.stride  = __builtin_bswap32(SCREEN_STRIDE);

    fwcfg_dma(((uint)ramfb_sel << 16) | DMA_CTL_SELECT | DMA_CTL_WRITE, sizeof(RamFBCfg), (uint)&ramfb_cfg);

    SUCCESS("ramfb_init: ramfb %dx%d XRGB8888 at phys 0x%x", SCREEN_W, SCREEN_H, (uint)framebuffer);

    // On failure the framebuffer stays black from the memset above.
    ramfb_try_load_logo();
}

// draw to the ram framebuffer
// buf assumed to have len=SCREEN_SIZE
void ramfb_draw(const uint *buf) {
    memcpy(framebuffer, buf, SCREEN_SIZE);
}

/* Restore the startup logo after a ramfb app exits. If the logo was
 * successfully cached at boot this is a pure RAM-to-RAM nearest-neighbor
 * blit; otherwise we fall back to a black screen. */
void ramfb_reset_logo(void) {
    if (ramfb_logo_cached)
        ramfb_blit_logo_from_cache();
    else
        memset(framebuffer, 0x00, SCREEN_SIZE);
}
