#include "egos.h"
#include "syscall.h"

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

#define VIRTIO_STATUS_ACKNOWLEDGE 1
#define VIRTIO_STATUS_DRIVER 2
#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8

#define VIRTIO_F_VERSION_1_BIT 0
#define VIRTIO_ID_INPUT 18
#define VIRTQ_DESC_F_WRITE 2
#define VIRTQ_SIZE 64
#define KBD_EVENTQ_SIZE 256

typedef struct __attribute__((packed)) {
    ulonglong addr;
    uint len;
    ushort flags;
    ushort next;
} VirtqDesc;

typedef struct __attribute__((packed)) {
    ushort flags;
    ushort idx;
    ushort ring[VIRTQ_SIZE];
    ushort used_event;
} VirtqAvail;

typedef struct __attribute__((packed)) {
    uint id;
    uint len;
} VirtqUsedElem;

typedef struct __attribute__((packed)) {
    ushort flags;
    ushort idx;
    VirtqUsedElem ring[VIRTQ_SIZE];
    ushort avail_event;
} VirtqUsed;

typedef struct __attribute__((packed)) {
    ushort type;
    ushort code;
    uint value;
} VirtioInputEvent;

static uint kbd_mmio_base;
static int kbd_ready;
static volatile VirtioInputEvent evbuf[VIRTQ_SIZE] __attribute__((aligned(PAGE_SIZE)));
static VirtqDesc qdesc[VIRTQ_SIZE] __attribute__((aligned(PAGE_SIZE)));
static VirtqAvail qavail __attribute__((aligned(PAGE_SIZE)));
static volatile VirtqUsed qused __attribute__((aligned(PAGE_SIZE)));
static ushort q_last_used;
static ushort q_next_avail;

static struct {
    ushort code;
    uint value;
} kbd_events[KBD_EVENTQ_SIZE];
static uint kbd_head;
static uint kbd_tail;

static int queue_push(ushort code, uint value) {
    uint next = (kbd_head + 1) % KBD_EVENTQ_SIZE;
    if (next == kbd_tail) {
        return 0;
    }
    kbd_events[kbd_head].code = code;
    kbd_events[kbd_head].value = value;
    kbd_head = next;
    return 1;
}

int kbd_pop_event(ushort *code, uint *value) {
    if (kbd_tail == kbd_head) {
        return 0;
    }
    *code = kbd_events[kbd_tail].code;
    *value = kbd_events[kbd_tail].value;
    kbd_tail = (kbd_tail + 1) % KBD_EVENTQ_SIZE;
    return 1;
}

static int virtio_input_try_init_at(uint base) {
    if (REGW(base, VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976) {
        return 0;
    }
    uint version = REGW(base, VIRTIO_MMIO_VERSION);
    uint devid = REGW(base, VIRTIO_MMIO_DEVICE_ID);
    if (devid == 0) {
        return 0;
    }
    INFO("kbd: probe mmio 0x%x version=%d devid=%d", base, (int)version, (int)devid);
    if (devid != VIRTIO_ID_INPUT || version != 2) {
        return 0;
    }

    REGW(base, VIRTIO_MMIO_STATUS) = 0;
    REGW(base, VIRTIO_MMIO_STATUS) = VIRTIO_STATUS_ACKNOWLEDGE;
    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_DRIVER;

    REGW(base, VIRTIO_MMIO_DEVICE_FEATURES_SEL) = 1;
    uint devfeat_hi = REGW(base, VIRTIO_MMIO_DEVICE_FEATURES);
    if (!(devfeat_hi & (1u << VIRTIO_F_VERSION_1_BIT))) {
        INFO("kbd: mmio 0x%x lacks VIRTIO_F_VERSION_1", base);
        return 0;
    }
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES_SEL) = 1;
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES) = (1u << VIRTIO_F_VERSION_1_BIT);
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES_SEL) = 0;
    REGW(base, VIRTIO_MMIO_DRIVER_FEATURES) = 0;
    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_FEATURES_OK;
    if (!(REGW(base, VIRTIO_MMIO_STATUS) & VIRTIO_STATUS_FEATURES_OK)) {
        INFO("kbd: mmio 0x%x rejected FEATURES_OK", base);
        return 0;
    }

    REGW(base, VIRTIO_MMIO_QUEUE_SEL) = 0;
    uint qmax = REGW(base, VIRTIO_MMIO_QUEUE_NUM_MAX);
    if (qmax < VIRTQ_SIZE) {
        INFO("kbd: mmio 0x%x queue too small (%d)", base, (int)qmax);
        return 0;
    }
    REGW(base, VIRTIO_MMIO_QUEUE_NUM) = VIRTQ_SIZE;
    REGW(base, VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint)(uint *)qdesc;
    REGW(base, VIRTIO_MMIO_QUEUE_DESC_HIGH) = 0;
    REGW(base, VIRTIO_MMIO_QUEUE_AVAIL_LOW) = (uint)(uint *)&qavail;
    REGW(base, VIRTIO_MMIO_QUEUE_AVAIL_HIGH) = 0;
    REGW(base, VIRTIO_MMIO_QUEUE_USED_LOW) = (uint)(uint *)&qused;
    REGW(base, VIRTIO_MMIO_QUEUE_USED_HIGH) = 0;

    qavail.flags = 0;
    qavail.idx = 0;
    qavail.used_event = 0;
    ((VirtqUsed *) &qused)->flags = 0;
    ((VirtqUsed *) &qused)->idx = 0;
    ((VirtqUsed *) &qused)->avail_event = 0;
    q_last_used = 0;
    q_next_avail = 0;
    kbd_head = 0;
    kbd_tail = 0;

    for (ushort i = 0; i < VIRTQ_SIZE; i++) {
        qdesc[i].addr = (ulonglong)(uint)&evbuf[i];
        qdesc[i].len = sizeof(VirtioInputEvent);
        qdesc[i].flags = VIRTQ_DESC_F_WRITE;
        qdesc[i].next = 0;
        qavail.ring[i] = i;
    }
    qavail.idx = VIRTQ_SIZE;
    q_next_avail = VIRTQ_SIZE;

    REGW(base, VIRTIO_MMIO_QUEUE_READY) = 1;
    REGW(base, VIRTIO_MMIO_STATUS) |= VIRTIO_STATUS_DRIVER_OK;
    REGW(base, VIRTIO_MMIO_QUEUE_NOTIFY) = 0;

    kbd_mmio_base = base;
    kbd_ready = 1;
    SUCCESS("kbd: virtio-input ready at mmio 0x%x", base);
    return 1;
}

void kbd_init() {
    kbd_ready = 0;
    kbd_mmio_base = 0;
    for (uint i = 0; i < VIRTIO_MMIO_SLOTS; i++) {
        uint base = VIRTIO_MMIO_BASE0 + i * VIRTIO_MMIO_STRIDE;
        if (virtio_input_try_init_at(base)) {
            return;
        }
    }
    INFO("kbd: virtio-input not found; Doom input disabled");
}

void kbd_poll_timer() {
    if (!kbd_ready) {
        return;
    }
    while (qused.idx != q_last_used) {
        uint slot = qused.ring[q_last_used % VIRTQ_SIZE].id % VIRTQ_SIZE;
        q_last_used++;

        ushort type = evbuf[slot].type;
        ushort code = evbuf[slot].code;
        uint value = evbuf[slot].value;
        if (type == 1 && value != 2) {
            (void)queue_push(code, value);
        }

        qavail.ring[q_next_avail % VIRTQ_SIZE] = (ushort)slot;
        __sync_synchronize();
        q_next_avail++;
        qavail.idx = q_next_avail;
    }
    REGW(kbd_mmio_base, VIRTIO_MMIO_QUEUE_NOTIFY) = 0;
    uint isr = REGW(kbd_mmio_base, VIRTIO_MMIO_INTERRUPT_STATUS);
    if (isr) {
        REGW(kbd_mmio_base, VIRTIO_MMIO_INTERRUPT_ACK) = isr;
    }
}
