//
// OPL driver for EGOS: single-threaded, pull-based.
//
// Based on chocolate-doom's opl_sdl.c but stripped of all SDL dependencies:
// our Doom port is single-threaded inside a plain user ELF, so we do not
// need mutexes or an audio-thread callback. Instead the mixer in
// i_egossound.c pulls samples from us via OPL_EGOS_Render() at whatever
// cadence it chooses, and we advance the synth's internal clock + run
// queued callbacks inline as we emit samples.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opl3.h"

#include "opl.h"
#include "opl_internal.h"
#include "opl_queue.h"

typedef struct {
    unsigned int rate;        /* timer base rate (Hz) */
    unsigned int enabled;
    unsigned int value;
    uint64_t expire_time;     /* microseconds since startup */
} opl_timer_t;

static opl_callback_queue_t *callback_queue;
static uint64_t current_time;   /* us since OPL_EGOS_Init */
static int opl_paused;
static uint64_t pause_offset;   /* us of time "spent paused" (ignored by cb queue) */

/* Nuked OPL3 chip instance. */
static opl3_chip opl_chip;
static int opl_opl3mode;

/* Last register selected via the register port (combined with 0x100 for OPL3). */
static int register_num = 0;

/* DMX-style timers, handled here because OPL3 core does not implement them. */
static opl_timer_t timer1 = { 12500, 0, 0, 0 };
static opl_timer_t timer2 = { 3125, 0, 0, 0 };

/*
 * Advance current_time by `us` microseconds, running any callbacks whose
 * scheduled time has come. Callbacks may themselves enqueue more callbacks
 * (I_OPL music player does this constantly), so we drain in a loop.
 */
static void AdvanceTime(uint64_t us) {
    opl_callback_t cb;
    void *cb_data;

    current_time += us;
    if (opl_paused) {
        pause_offset += us;
    }

    while (!OPL_Queue_IsEmpty(callback_queue) &&
           current_time >= OPL_Queue_Peek(callback_queue) + pause_offset) {
        if (!OPL_Queue_Pop(callback_queue, &cb, &cb_data)) {
            break;
        }
        cb(cb_data);
    }
}

static int OPL_EGOS_Init(unsigned int port_base) {
    (void)port_base;

    callback_queue = OPL_Queue_Create();
    if (callback_queue == NULL) {
        return 0;
    }
    current_time = 0;
    pause_offset = 0;
    opl_paused = 0;

    OPL3_Reset(&opl_chip, opl_sample_rate);
    opl_opl3mode = 0;
    register_num = 0;
    timer1.enabled = 0;
    timer2.enabled = 0;
    return 1;
}

static void OPL_EGOS_Shutdown(void) {
    if (callback_queue != NULL) {
        OPL_Queue_Destroy(callback_queue);
        callback_queue = NULL;
    }
}

static unsigned int OPL_EGOS_PortRead(opl_port_t port) {
    unsigned int result = 0;

    if (port == OPL_REGISTER_PORT_OPL3) {
        return 0xff;
    }

    if (timer1.enabled && current_time > timer1.expire_time) {
        result |= 0x80;
        result |= 0x40;
    }
    if (timer2.enabled && current_time > timer2.expire_time) {
        result |= 0x80;
        result |= 0x20;
    }
    return result;
}

static void OPLTimer_CalculateEndTime(opl_timer_t *timer) {
    if (timer->enabled) {
        int tics = 0x100 - (int)timer->value;
        timer->expire_time = current_time +
            ((uint64_t)tics * OPL_SECOND) / timer->rate;
    }
}

static void WriteRegister(unsigned int reg_num, unsigned int value) {
    switch (reg_num) {
    case OPL_REG_TIMER1:
        timer1.value = value;
        OPLTimer_CalculateEndTime(&timer1);
        break;
    case OPL_REG_TIMER2:
        timer2.value = value;
        OPLTimer_CalculateEndTime(&timer2);
        break;
    case OPL_REG_TIMER_CTRL:
        if (value & 0x80) {
            timer1.enabled = 0;
            timer2.enabled = 0;
        } else {
            if ((value & 0x40) == 0) {
                timer1.enabled = (value & 0x01) != 0;
                OPLTimer_CalculateEndTime(&timer1);
            }
            if ((value & 0x20) == 0) {
                timer2.enabled = (value & 0x02) != 0;
                OPLTimer_CalculateEndTime(&timer2);
            }
        }
        break;
    case OPL_REG_NEW:
        opl_opl3mode = value & 0x01;
        /* fallthrough: also forward to the chip */
    default:
        OPL3_WriteRegBuffered(&opl_chip, (Bit16u)reg_num, (Bit8u)value);
        break;
    }
}

static void OPL_EGOS_PortWrite(opl_port_t port, unsigned int value) {
    if (port == OPL_REGISTER_PORT) {
        register_num = (int)value;
    } else if (port == OPL_REGISTER_PORT_OPL3) {
        register_num = (int)(value | 0x100);
    } else if (port == OPL_DATA_PORT) {
        WriteRegister((unsigned int)register_num, value);
    }
}

static void OPL_EGOS_SetCallback(uint64_t us, opl_callback_t cb, void *data) {
    OPL_Queue_Push(callback_queue, cb, data,
                   current_time - pause_offset + us);
}

static void OPL_EGOS_ClearCallbacks(void) {
    OPL_Queue_Clear(callback_queue);
}

static void OPL_EGOS_Lock(void) {}
static void OPL_EGOS_Unlock(void) {}

static void OPL_EGOS_SetPaused(int paused) {
    opl_paused = paused;
}

static void OPL_EGOS_AdjustCallbacks(float factor) {
    OPL_Queue_AdjustCallbacks(callback_queue, current_time, factor);
}

/*
 * Pre-playback delay used during OPL detection (OPL_Detect). We simply
 * advance our internal clock by `us` microseconds, running any callbacks
 * that would fire in that span. Because no samples are being produced yet,
 * this is a pure bookkeeping operation.
 */
static void OPL_EGOS_Delay(uint64_t us) {
    AdvanceTime(us);
}

opl_driver_t opl_egos_driver = {
    "EGOS",
    OPL_EGOS_Init,
    OPL_EGOS_Shutdown,
    OPL_EGOS_PortRead,
    OPL_EGOS_PortWrite,
    OPL_EGOS_SetCallback,
    OPL_EGOS_ClearCallbacks,
    OPL_EGOS_Lock,
    OPL_EGOS_Unlock,
    OPL_EGOS_SetPaused,
    OPL_EGOS_AdjustCallbacks,
    OPL_EGOS_Delay,
};

/*
 * Render `nframes` stereo S16 frames of OPL music into `buf`, advancing the
 * driver's internal clock and firing any callbacks that come due as we go.
 *
 * Returns the number of frames written (always nframes, unless the driver
 * is uninitialised or the rate is invalid, in which case 0 and buf is
 * untouched).
 *
 * Single-threaded pull API used by the EGOS mixer: the MUS->OPL player
 * schedules its next event by calling OPL_SetCallback(us, ...). While
 * emitting frames we check the front of the callback queue; if the next
 * callback falls within the span we're about to render, we emit up to that
 * point, advance time, run the callback (which may emit more register
 * writes), then continue.
 */
int OPL_EGOS_Render(short *buf, int nframes) {
    if (callback_queue == NULL || opl_sample_rate == 0 || nframes <= 0) {
        return 0;
    }

    int filled = 0;
    while (filled < nframes) {
        uint64_t chunk_frames;

        if (opl_paused || OPL_Queue_IsEmpty(callback_queue)) {
            chunk_frames = (uint64_t)(nframes - filled);
        } else {
            uint64_t next_us = OPL_Queue_Peek(callback_queue) + pause_offset;
            if (next_us <= current_time) {
                chunk_frames = 0;
            } else {
                uint64_t dus = next_us - current_time;
                /* ceil-divide so we never undershoot the callback time */
                chunk_frames = (dus * opl_sample_rate + OPL_SECOND - 1) /
                               OPL_SECOND;
            }
            if (chunk_frames > (uint64_t)(nframes - filled)) {
                chunk_frames = (uint64_t)(nframes - filled);
            }
        }

        if (chunk_frames > 0) {
            /* OPL3_GenerateStream takes Bit16s * and a sample count that is
             * the number of stereo sample pairs (frames). */
            OPL3_GenerateStream(&opl_chip,
                                (Bit16s *)(buf + filled * 2),
                                (Bit32u)chunk_frames);
            filled += (int)chunk_frames;
        }

        /* Advance clock and run any callbacks that are now due. */
        uint64_t dus = (chunk_frames * OPL_SECOND) / opl_sample_rate;
        if (dus == 0 && chunk_frames == 0) {
            /*
             * Callback fires exactly at current_time (or a sub-sample in the
             * past). Run it without advancing.
             */
            AdvanceTime(0);
        } else {
            AdvanceTime(dus);
        }
    }

    return filled;
}
