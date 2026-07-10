/*
 * (C) 2026, Cornell University
 * All rights reserved.
 *
 * Description: bootloader
 * Initialize the tty device, disk device, MMU, and CPU interrupts.
 */

#include "egos.h"
#include "inode.h"

void tty_init();
void disk_init();
void mmu_init();
void ramfb_init();
void kbd_init();
void snd_init();
void intr_init(uint core_id);
void timer_init(uint core_id);
void grass_entry(uint core_id);

/* Defined in earth/dev_ramfb.c (raw treedisk inode reader) and
 * grass/virtio_snd.c (queues a one-shot DMX sound effect). */
int  load_disk_inode_bytes(uint ino, char* out, uint maxlen,
                           uint* out_nbytes);
void snd_play_dmx(const uchar* lump, uint lumplen);

/* Buffer for the optional boot_sfx.lmp packed at EGOS_BOOT_SFX_INO. Keep
 * this static (.bss, zero file-size impact) and large enough for a few
 * seconds of mono u8 PCM at 11025 Hz with the small DMX header. The
 * buffer must outlive playback because snd_play_dmx() streams from it
 * over many timer ticks; sized at 96 KiB which fits ~8.7 s of audio. */
static uchar boot_sfx_lump[96 * 1024];

static void boot_sfx_init(void) {
    uint len = 0;
    int rc = load_disk_inode_bytes(EGOS_BOOT_SFX_INO,
                                   (char*)boot_sfx_lump,
                                   sizeof(boot_sfx_lump), &len);
    if (rc < 0 || len == 0) {
        /* No boot_sfx.lmp packed (mkfs prints its own [INFO]); stay quiet. */
        return;
    }
    snd_play_dmx(boot_sfx_lump, len);
}

struct grass* grass = (void*)GRASS_STRUCT;
struct earth* earth = (void*)EARTH_STRUCT;

void boot() {
    uint core_id;
    asm("csrr %0, mhartid" : "=r"(core_id));

    if (booted_core_cnt++ == 0) {
        /* The first booted core needs to do some more work. */
        tty_init();
        CRITICAL("--- Booting on QEMU with core #%d ---", core_id);

        disk_init();
        SUCCESS("Finished initializing the tty and disk devices");

        mmu_init();
        timer_init(core_id);
        intr_init(core_id);
        SUCCESS("Finished initializing the MMU, timer and interrupts");

        ramfb_init();
        SUCCESS("Finished initializing the RAM framebuffer");
        kbd_init();
        SUCCESS("Finished initializing the keyboard input path");
        snd_init();
        SUCCESS("Finished probing the audio output path");

        /* Queue the boot chime now that virtio-snd is up. The sound is
         * streamed from the SW ring by snd_poll_timer / snd_tx_feed_all
         * once the timer interrupt starts firing in grass_entry, so it
         * begins playing within one quantum of the splash being on
         * screen. No-op if boot_sfx.lmp isn't packed. */
        boot_sfx_init();

        grass_entry(core_id);
    } else {
        SUCCESS("--- Core #%d starts running ---", core_id);
    }
}
