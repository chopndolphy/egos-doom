#include "egos.h"
#include <string.h>

/*
 * VirtIO sound (virtio-snd) MMIO driver for QEMU.
 * Queues: 0=control, 1=event, 2=TX playback, 3=RX capture.
 * See Linux include/uapi/linux/virtio_snd.h.
 */

#define VIRTIO_MMIO_BASE0 0x10001000UL
#define VIRTIO_MMIO_STRIDE 0x1000UL
#define VIRTIO_MMIO_SLOTS 8

#define VIRTIO_MMIO_MAGIC_VALUE 0x000
#define VIRTIO_MMIO_VERSION 0x004
#define VIRTIO_MMIO_DEVICE_ID 0x008
#define VIRTIO_MMIO_DEVICE_FEATURES 0x010
#define VIRTIO_MMIO_DEVICE_FEATURES_SEL 0x014
#define VIRTIO_MMIO_DRIVER_FEATURES 0x020
#define VIRTIO_MMIO_DRIVER_FEATURES_SEL 0x024
#define VIRTIO_MMIO_QUEUE_SEL 0x030
#define VIRTIO_MMIO_QUEUE_NUM_MAX 0x034
#define VIRTIO_MMIO_QUEUE_NUM 0x038
#define VIRTIO_MMIO_QUEUE_READY 0x044
#define VIRTIO_MMIO_QUEUE_NOTIFY 0x050
#define VIRTIO_MMIO_INTERRUPT_STATUS 0x060
#define VIRTIO_MMIO_INTERRUPT_ACK 0x064
#define VIRTIO_MMIO_STATUS 0x070
#define VIRTIO_MMIO_QUEUE_DESC_LOW 0x080
#define VIRTIO_MMIO_QUEUE_DESC_HIGH 0x084
#define VIRTIO_MMIO_QUEUE_AVAIL_LOW 0x090
#define VIRTIO_MMIO_QUEUE_AVAIL_HIGH 0x094
#define VIRTIO_MMIO_QUEUE_USED_LOW 0x0A0
#define VIRTIO_MMIO_QUEUE_USED_HIGH 0x0A4
#define VIRTIO_MMIO_CONFIG 0x100

#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8

#define VIRTIO_F_VERSION_1_BIT 0
#define VIRTIO_ID_SOUND 25

#define VIRTQ_DESC_F_NEXT 1
#define VIRTQ_DESC_F_WRITE 2

#define VIRTIO_SND_VQ_CONTROL 0
#define VIRTIO_SND_VQ_EVENT 1
#define VIRTIO_SND_VQ_TX 2
#define VIRTIO_SND_VQ_RX 3
#define VIRTIO_SND_VQ_MAX 4

#define VIRTIO_SND_R_PCM_SET_PARAMS 0x0101
#define VIRTIO_SND_R_PCM_PREPARE 0x0102
#define VIRTIO_SND_R_PCM_START 0x0104

#define VIRTIO_SND_S_OK 0x8000

#define VIRTIO_SND_PCM_FMT_S16 5
/*
 * 44100 Hz end-to-end: matches CoreAudio's native rate on macOS so QEMU
 * does not silently resample (the mismatch was audible as higher-pitched
 * playback). Enum values per virtio_snd spec / linux/virtio_snd.h.
 */
#define VIRTIO_SND_PCM_RATE_44100 6

#define SND_Q_SIZE 64
/* 1024 frames * 2 ch * 2 bytes; matches i_egossound EGOS_MIX_SAMPLES. */
#define SND_PERIOD_BYTES 4096
#define SND_BUFFER_BYTES (SND_PERIOD_BYTES * 4)
/*
 * Each TX slot uses 3 descriptors: slot*3, slot*3+1, slot*3+2.
 * Must satisfy SND_TX_SLOTS*3 <= SND_Q_SIZE; otherwise desc[].next
 * exceeds queue_size and QEMU aborts TX with "Desc next is N".
 */
#define SND_TX_SLOTS 16
#define SND_SW_RING_SIZE (512 * 1024)
/* Main-loop / audio backend may need time between virtio-snd control ops (esp. START). */
#define SND_CTRL_SPIN_MAX 5000000u
#define SND_MT_HZ 10000000ULL
#define SND_DELAY_MS(ms) ((ulonglong)(ms)*SND_MT_HZ / 1000ULL)

typedef struct __attribute__((packed)) {
    ulonglong addr;
    uint len;
    ushort flags;
    ushort next;
} VirtqDesc;

typedef struct __attribute__((packed)) {
    ushort flags;
    ushort idx;
    ushort ring[SND_Q_SIZE];
    ushort used_event;
} VirtqAvail;

typedef struct __attribute__((packed)) {
    uint id;
    uint len;
} VirtqUsedElem;

typedef struct __attribute__((packed)) {
    ushort flags;
    ushort idx;
    VirtqUsedElem ring[SND_Q_SIZE];
    ushort avail_event;
} VirtqUsed;

typedef struct __attribute__((packed)) {
    uint code;
} virtio_snd_hdr_t;

typedef struct __attribute__((packed)) {
    uint code;
    uint stream_id;
} virtio_snd_pcm_hdr_t;

typedef struct __attribute__((packed)) {
    virtio_snd_pcm_hdr_t hdr;
    uint buffer_bytes;
    uint period_bytes;
    uint features;
    uchar channels;
    uchar format;
    uchar rate;
    uchar padding;
} virtio_snd_pcm_set_params_t;

typedef struct __attribute__((packed)) {
    uint stream_id;
} virtio_snd_pcm_xfer_t;

typedef struct __attribute__((packed)) {
    uint status;
    uint latency_bytes;
} virtio_snd_pcm_status_t;

typedef struct {
    VirtqDesc desc[SND_Q_SIZE] __attribute__((aligned(PAGE_SIZE)));
    VirtqAvail avail __attribute__((aligned(PAGE_SIZE)));
    volatile VirtqUsed used __attribute__((aligned(PAGE_SIZE)));
    ushort last_used_idx;
    ushort free_head;
} snd_virtq_t;

static uint snd_mmio_base;
static int snd_ready;
static uint snd_playback_stream_id;

static snd_virtq_t snd_vq_ctrl;
static snd_virtq_t snd_vq_evt;
static snd_virtq_t snd_vq_tx;
static snd_virtq_t snd_vq_rx;

static uchar snd_ring[SND_SW_RING_SIZE];
static uint snd_head;
static uint snd_tail;

/*
 * Optional one-shot boot SFX source. snd_play_dmx() points these at a DMX
 * sound lump (8-bit unsigned mono PCM, prefixed with the 8-byte DMX header
 * and 16 bytes of padding before/after the sample data, see wav2dmx.py).
 * snd_boot_sfx_pump() resamples on the fly to the device's 44100 Hz stereo
 * S16 layout and feeds the SW ring; we drive it from snd_tx_feed_all_inner
 * so it fills the ring opportunistically without needing its own thread.
 *
 * SFX_STEP_FRAC: 16.16 fixed-point source position step per output frame
 * (src_rate / 44100). Stored once at start so the inner loop avoids a
 * 32-bit divide per output frame.
 */
static const uchar *snd_sfx_data;
static uint snd_sfx_data_len;
static uint snd_sfx_pos_fp;
static uint snd_sfx_step_fp;
static volatile int snd_sfx_active;

static uchar tx_pcm[SND_TX_SLOTS][SND_PERIOD_BYTES] __attribute__((aligned(16)));
static virtio_snd_pcm_xfer_t tx_xfer[SND_TX_SLOTS];
static volatile virtio_snd_pcm_status_t tx_status[SND_TX_SLOTS] __attribute__((aligned(4)));
static uchar tx_slot_inflight[SND_TX_SLOTS];
static uchar tx_slot_desc0[SND_TX_SLOTS];

static uint snd_ring_used(void) {
    if (snd_head >= snd_tail) {
        return snd_head - snd_tail;
    }
    return SND_SW_RING_SIZE - (snd_tail - snd_head);
}

static uint snd_ring_free(void) {
    return (SND_SW_RING_SIZE - 1) - snd_ring_used();
}

static uint snd_ring_write_bytes(const uchar *src, uint nbytes) {
    uint accepted = nbytes;
    uint free = snd_ring_free();
    if (accepted > free) {
        accepted = free;
    }
    for (uint i = 0; i < accepted; i++) {
        snd_ring[snd_head] = src[i];
        snd_head = (snd_head + 1) % SND_SW_RING_SIZE;
    }
    return accepted;
}

static uint snd_ring_read_bytes(uchar *dst, uint nbytes) {
    uint got = 0;
    while (got < nbytes && snd_tail != snd_head) {
        dst[got++] = snd_ring[snd_tail];
        snd_tail = (snd_tail + 1) % SND_SW_RING_SIZE;
    }
    return got;
}

static void snd_mmio_ack_isr(void) {
    uint isr = REGW(snd_mmio_base, VIRTIO_MMIO_INTERRUPT_STATUS);
    if (isr) {
        REGW(snd_mmio_base, VIRTIO_MMIO_INTERRUPT_ACK) = isr;
    }
}

static void snd_udelay_mtime(ulonglong ticks) {
    ulonglong t0 = earth->gettime();
    while (earth->gettime() - t0 < ticks) {
    }
}

static void snd_vq_notify(int qidx) {
    __sync_synchronize();
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_NOTIFY) = (uint)qidx;
}

static int snd_vq_poll_used(snd_virtq_t *vq) {
    ushort uidx = __atomic_load_n(&vq->used.idx, __ATOMIC_ACQUIRE);
    return uidx != vq->last_used_idx;
}

static void snd_setup_queue(int qidx, snd_virtq_t *vq, ushort qnum) {
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_SEL) = (uint)qidx;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_NUM) = qnum;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint)vq->desc;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_DESC_HIGH) = 0;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_AVAIL_LOW) = (uint)&vq->avail;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_AVAIL_HIGH) = 0;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_USED_LOW) = (uint)&vq->used;
    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_USED_HIGH) = 0;

    memset(vq->desc, 0, sizeof(vq->desc));
    vq->avail.flags = 0;
    vq->avail.idx = 0;
    vq->avail.used_event = 0;
    vq->used.flags = 0;
    vq->used.idx = 0;
    vq->used.avail_event = 0;
    vq->last_used_idx = 0;
    vq->free_head = 0;

    REGW(snd_mmio_base, VIRTIO_MMIO_QUEUE_READY) = 1;
}

static int snd_ctrl_send(void *req, uint req_len, void *resp, uint resp_len) {
    snd_virtq_t *vq = &snd_vq_ctrl;
    ushort d0 = 0;
    ushort d1 = 1;

    if (req_len == 0 || resp_len == 0) {
        return -1;
    }

    vq->desc[d0].addr = (ulonglong)(uint)req;
    vq->desc[d0].len = req_len;
    vq->desc[d0].flags = VIRTQ_DESC_F_NEXT;
    vq->desc[d0].next = d1;

    vq->desc[d1].addr = (ulonglong)(uint)resp;
    vq->desc[d1].len = resp_len;
    vq->desc[d1].flags = VIRTQ_DESC_F_WRITE;
    vq->desc[d1].next = 0;

    ushort ai = vq->avail.idx;
    vq->avail.ring[ai % SND_Q_SIZE] = d0;
    __sync_synchronize();
    __atomic_store_n(&vq->avail.idx, (ushort)(ai + 1u), __ATOMIC_RELEASE);
    __sync_synchronize();

    snd_vq_notify(VIRTIO_SND_VQ_CONTROL);

    uint spin = 0;
    while (!snd_vq_poll_used(vq) && spin < SND_CTRL_SPIN_MAX) {
        spin++;
        if ((spin & 0x3FFu) == 0u) {
            snd_mmio_ack_isr();
        }
    }
    if (!snd_vq_poll_used(vq)) {
        INFO("snd: control request timeout");
        return -1;
    }

    vq->last_used_idx++;

    __sync_synchronize();
    virtio_snd_hdr_t *rh = (virtio_snd_hdr_t *)resp;
    if (rh->code != VIRTIO_SND_S_OK) {
        INFO("snd: control status0x%x", rh->code);
        return -1;
    }
    return 0;
}

static int snd_try_init_at(uint base) {
    if (REGW(base, VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976) {
        return 0;
    }
    if (REGW(base, VIRTIO_MMIO_VERSION) != 2) {
        return 0;
    }
    if (REGW(base, VIRTIO_MMIO_DEVICE_ID) != VIRTIO_ID_SOUND) {
        return 0;
    }
    snd_mmio_base = base;

    REGW(base, VIRTIO_MMIO_STATUS) = 0;
    REGW(base, VIRTIO_MMIO_STATUS) = VIRTIO_STATUS_ACKNOWLEDGE;
    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_DRIVER;

    REGW(base, VIRTIO_MMIO_DEVICE_FEATURES_SEL) = 1;
    uint devfeat_hi = REGW(base, VIRTIO_MMIO_DEVICE_FEATURES);
    if (!(devfeat_hi & (1u << VIRTIO_F_VERSION_1_BIT))) {
        INFO("snd: mmio 0x%x lacks VIRTIO_F_VERSION_1", base);
        return 0;
    }
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES_SEL) = 1;
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES) = (1u << VIRTIO_F_VERSION_1_BIT);
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES_SEL) = 0;
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES) = 0;
    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_FEATURES_OK;
    if (!(REGW(base, VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_FEATURES_OK)) {
        INFO("snd: mmio 0x%x rejected FEATURES_OK", base);
        return 0;
    }

    uint nstreams = REGW(base, VIRTIO_MMIO_CONFIG + 4);
    if (nstreams < 1) {
        INFO("snd: no streams in config");
        return 0;
    }
    snd_playback_stream_id = 0;

    for (int qi = 0; qi < VIRTIO_SND_VQ_MAX; qi++) {
        REGW(base, VIRTIO_MMIO_QUEUE_SEL) = (uint)qi;
        uint qmax = REGW(base, VIRTIO_MMIO_QUEUE_NUM_MAX);
        if (qmax < SND_Q_SIZE) {
            INFO("snd: queue %d too small (%d)", qi, (int)qmax);
            return 0;
        }
        snd_virtq_t *vq = NULL;
        if (qi == VIRTIO_SND_VQ_CONTROL) {
            vq = &snd_vq_ctrl;
        } else if (qi == VIRTIO_SND_VQ_EVENT) {
            vq = &snd_vq_evt;
        } else if (qi == VIRTIO_SND_VQ_TX) {
            vq = &snd_vq_tx;
        } else {
            vq = &snd_vq_rx;
        }
        snd_setup_queue(qi, vq, SND_Q_SIZE);
    }

    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_DRIVER_OK;
    virtio_snd_pcm_set_params_t setp;
    memset(&setp, 0, sizeof(setp));
    setp.hdr.code = VIRTIO_SND_R_PCM_SET_PARAMS;
    setp.hdr.stream_id = snd_playback_stream_id;
    setp.buffer_bytes = SND_BUFFER_BYTES;
    setp.period_bytes = SND_PERIOD_BYTES;
    setp.features = 0;
    setp.channels = 2;
    setp.format = VIRTIO_SND_PCM_FMT_S16;
    setp.rate = VIRTIO_SND_PCM_RATE_44100;
    setp.padding = 0;

    virtio_snd_hdr_t setp_resp;
    memset(&setp_resp, 0, sizeof(setp_resp));
    if (snd_ctrl_send(&setp, sizeof(setp), &setp_resp, sizeof(setp_resp)) < 0) {
        INFO("snd: SET_PARAMS failed");
        return 0;
    }
    snd_udelay_mtime(SND_DELAY_MS(2));

    virtio_snd_pcm_hdr_t prep;
    memset(&prep, 0, sizeof(prep));
    prep.code = VIRTIO_SND_R_PCM_PREPARE;
    prep.stream_id = snd_playback_stream_id;
    virtio_snd_hdr_t prep_resp;
    memset(&prep_resp, 0, sizeof(prep_resp));
    if (snd_ctrl_send(&prep, sizeof(prep), &prep_resp, sizeof(prep_resp)) < 0) {
        INFO("snd: PREPARE failed");
        return 0;
    }
    snd_udelay_mtime(SND_DELAY_MS(10));

    virtio_snd_pcm_hdr_t start;
    memset(&start, 0, sizeof(start));
    start.code = VIRTIO_SND_R_PCM_START;
    start.stream_id = snd_playback_stream_id;
    virtio_snd_hdr_t start_resp;
    memset(&start_resp, 0, sizeof(start_resp));
    if (snd_ctrl_send(&start, sizeof(start), &start_resp, sizeof(start_resp)) < 0) {
        INFO("snd: START failed");
        return 0;
    }

    memset(tx_slot_inflight, 0, sizeof(tx_slot_inflight));
    for (int i = 0; i < SND_TX_SLOTS; i++) {
        tx_xfer[i].stream_id = snd_playback_stream_id;
    }

    SUCCESS("snd: virtio-snd ready at mmio 0x%x (stream %u)", base,
            snd_playback_stream_id);
    return 1;
}

static int snd_tx_find_free_slot(void) {
    for (int i = 0; i < SND_TX_SLOTS; i++) {
        if (!tx_slot_inflight[i]) {
            return i;
        }
    }
    return -1;
}

static void snd_tx_complete_used(void) {
    snd_virtq_t *vq = &snd_vq_tx;
    while (vq->last_used_idx !=
           __atomic_load_n(&vq->used.idx, __ATOMIC_ACQUIRE)) {
        uint id = vq->used.ring[vq->last_used_idx % SND_Q_SIZE].id;
        vq->last_used_idx++;
        for (int i = 0; i < SND_TX_SLOTS; i++) {
            if (tx_slot_inflight[i] && tx_slot_desc0[i] == (uchar)id) {
                tx_slot_inflight[i] = 0;
                break;
            }
        }
    }
}

static void snd_tx_submit_slot(int slot) {
    snd_virtq_t *vq = &snd_vq_tx;
    ushort d0 = (ushort)(slot * 3);
    ushort d1 = (ushort)(d0 + 1);
    ushort d2 = (ushort)(d0 + 2);

    vq->desc[d0].addr = (ulonglong)(uint)&tx_xfer[slot];
    vq->desc[d0].len = sizeof(tx_xfer[slot]);
    vq->desc[d0].flags = VIRTQ_DESC_F_NEXT;
    vq->desc[d0].next = d1;

    vq->desc[d1].addr = (ulonglong)(uint)tx_pcm[slot];
    vq->desc[d1].len = SND_PERIOD_BYTES;
    vq->desc[d1].flags = VIRTQ_DESC_F_NEXT;
    vq->desc[d1].next = d2;

    memset((void *)&tx_status[slot], 0, sizeof(tx_status[slot]));
    vq->desc[d2].addr = (ulonglong)(uint)&tx_status[slot];
    vq->desc[d2].len = sizeof(tx_status[slot]);
    vq->desc[d2].flags = VIRTQ_DESC_F_WRITE;
    vq->desc[d2].next = 0;

    tx_slot_inflight[slot] = 1;
    tx_slot_desc0[slot] = (uchar)d0;

    ushort ai = vq->avail.idx;
    vq->avail.ring[ai % SND_Q_SIZE] = d0;
    __sync_synchronize();
    __atomic_store_n(&vq->avail.idx, (ushort)(ai + 1u), __ATOMIC_RELEASE);
    __sync_synchronize();

    snd_vq_notify(VIRTIO_SND_VQ_TX);
}

static void snd_tx_feed_all_inner(int try_only);

/*
 * Boot SFX pump. Called under snd_tx_lock from snd_tx_feed_all_inner so we
 * are the only writer to the SW ring while a SFX is active (boot is
 * single-core; user audio writes don't begin until well after the SFX is
 * done). Converts u8 mono samples at the lump's source rate to S16 stereo
 * at EGOS_AUDIO_RATE_44100 with nearest-neighbor resampling -- adequate
 * quality for a short boot chime, and cheap enough to run from a timer
 * tick on RV32 in TCG.
 */
static void snd_boot_sfx_pump(void) {
    if (!snd_sfx_active) {
        return;
    }
    /* Stop topping up if we have plenty of slack. SND_PERIOD_BYTES * 2
     * (~46 ms at 44.1 kHz) keeps the device fed even if the timer is
     * slow without burning CPU re-encoding the same SFX every tick. */
    while (snd_sfx_active && snd_ring_free() >= 4u &&
           snd_ring_used() < (uint)(SND_PERIOD_BYTES * 2)) {
        uint src_idx = snd_sfx_pos_fp >> 16;
        if (src_idx >= snd_sfx_data_len) {
            snd_sfx_active = 0;
            snd_sfx_data = NULL;
            break;
        }
        int s_u8 = (int)snd_sfx_data[src_idx];
        short s16 = (short)((s_u8 - 128) << 8);
        uchar frame[4];
        frame[0] = (uchar)(s16 & 0xFF);
        frame[1] = (uchar)((s16 >> 8) & 0xFF);
        frame[2] = frame[0];
        frame[3] = frame[1];
        if (snd_ring_write_bytes(frame, 4) != 4u) {
            break;
        }
        snd_sfx_pos_fp += snd_sfx_step_fp;
    }
}

/*
 * Public: queue a one-shot DMX (.lmp) sound effect for playback at boot.
 * Safe to call once virtio-snd is ready; no-op otherwise. Caller-owned
 * `lump` must remain valid until the sound has finished playing.
 */
void snd_play_dmx(const uchar *lump, uint lumplen) {
    /* DMX header: u16 fmt(=3), u16 rate, u32 nsamples; 16 bytes of padding
     * before & after the actual samples (matches wav2dmx.py and
     * doomgeneric/i_egossound.c::EGOS_StartSound). */
    if (!snd_ready || lump == NULL || lumplen < 8u + 32u) {
        return;
    }
    if (lump[0] != 0x03 || lump[1] != 0x00) {
        INFO("snd: boot SFX not in DMX format");
        return;
    }
    uint rate = (uint)(lump[2] | (lump[3] << 8));
    uint nsamples = (uint)(lump[4] | (lump[5] << 8) |
                           (lump[6] << 16) | (lump[7] << 24));
    if (rate == 0) rate = 11025;
    if (nsamples <= 32u || (8u + nsamples) > lumplen) {
        return;
    }

    snd_sfx_data     = lump + 8 + 16;        /* skip header + leading pad */
    snd_sfx_data_len = nsamples - 32u;       /* strip both 16-byte pads   */
    snd_sfx_pos_fp   = 0;
    snd_sfx_step_fp  =
        (uint)(((ulonglong)rate << 16) / 44100ULL);
    if (snd_sfx_step_fp == 0) snd_sfx_step_fp = 1;
    snd_sfx_active   = 1;

    /* Kick playback now instead of waiting for the next timer tick so the
     * SFX starts in lockstep with the splash being on screen. */
    snd_tx_feed_all_inner(0);
}

/*
 * Complete TX descriptors and move full periods from the software ring to the
 * device. Re-entrancy guard: timer can interrupt syscall; skip extra entry.
 */
static volatile int snd_tx_lock;

static void snd_tx_feed_all_inner(int try_only) {
    if (!snd_ready) {
        return;
    }
    if (try_only) {
        if (__sync_lock_test_and_set(&snd_tx_lock, 1) != 0) {
            return;
        }
    } else {
        while (__sync_lock_test_and_set(&snd_tx_lock, 1) != 0) {
        }
    }

    snd_boot_sfx_pump();

    snd_tx_complete_used();

    while (snd_ring_used() >= SND_PERIOD_BYTES) {
        int slot = snd_tx_find_free_slot();
        if (slot < 0) {
            break;
        }
        uint n = snd_ring_read_bytes(tx_pcm[slot], SND_PERIOD_BYTES);
        if (n < SND_PERIOD_BYTES) {
            break;
        }
        snd_tx_submit_slot(slot);
    }

    snd_mmio_ack_isr();
    __sync_lock_release(&snd_tx_lock);
}

void snd_init(void) {
    snd_ready = 0;
    snd_mmio_base = 0;
    snd_head = 0;
    snd_tail = 0;

    for (uint i = 0; i < VIRTIO_MMIO_SLOTS; i++) {
        uint b = VIRTIO_MMIO_BASE0 + i * VIRTIO_MMIO_STRIDE;
        if (snd_try_init_at(b)) {
            snd_ready = 1;
            return;
        }
    }

    INFO("snd: virtio-sound not found or failed init; audio output disabled");
}

/*
 * Scratch buffer for user->kernel copy. File-scope static so we don't put
 * 4 KB on the kernel stack on every sys_audio_write; the syscall handler is
 * not re-entrant because snd_tx_lock serializes ring/TX mutation.
 */
static uchar snd_user_copy_tmp[SND_PERIOD_BYTES] __attribute__((aligned(16)));

uint snd_write_from_user(int pid, uint uva, uint nbytes) {
    if (!snd_ready || nbytes == 0) {
        return 0;
    }

    uchar *tmp = snd_user_copy_tmp;
    uint total = 0;

    while (nbytes > 0) {
        uint chunk = nbytes > sizeof(snd_user_copy_tmp) ?
                         sizeof(snd_user_copy_tmp) :
                         nbytes;

        for (uint copied = 0; copied < chunk;) {
            uint pa = earth->mmu_translate(pid, uva + copied);
            uint po = (uva + copied) & (PAGE_SIZE - 1);
            uint part = PAGE_SIZE - po;
            if (part > (chunk - copied)) {
                part = chunk - copied;
            }
            memcpy(&tmp[copied], (void *)pa, part);
            copied += part;
        }

        uint wrote = snd_ring_write_bytes(tmp, chunk);
        total += wrote;
        if (wrote < chunk) {
            break;
        }

        uva += chunk;
        nbytes -= chunk;
    }

    snd_tx_feed_all_inner(0);
    return total;
}

void snd_poll_timer(void) {
    snd_tx_feed_all_inner(1);
}
