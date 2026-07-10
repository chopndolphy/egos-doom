#include <string.h>

#include "doomgeneric.h"
#include "doomtype.h"
#include "i_sound.h"
#include "m_misc.h"
#include "w_wad.h"
#include "z_zone.h"
#include "syscall.h"

#include "opl/opl.h"
#include "opl/opl_egos.h"

/*
 * Audio output rate. We pick 44100 Hz because QEMU's coreaudio backend on
 * macOS tends to force the host device to 44.1 kHz regardless of the
 * requested rate (see qemu-project/qemu#1191 for an AC97 case that also
 * applies to virtio-snd). Labeling the stream at 11025 Hz while the backend
 * plays at 44100 Hz produced 4x-fast / higher-pitched output here; matching
 * the host rate end-to-end eliminates any backend resampling pass and makes
 * our own fixed-point resample (DMX sample rate -> EGOS_AUDIO_RATE) the
 * single place rate conversion happens.
 */
#define EGOS_AUDIO_RATE 44100
#define EGOS_AUDIO_CHANNELS 2
/*
 * 1024 frames / 44100 Hz = ~23 ms per mix period. Keeps the number of
 * virtio TX submissions per second modest even at the higher rate.
 */
#define EGOS_MIX_SAMPLES 1024
#define EGOS_MAX_VOICES 16
#define EGOS_MTIME_HZ 10000000ULL

/*
 * Maintain a constant "lead" of audio queued ahead of wall-clock real time so
 * the virtio-snd TX ring never starves between mixer calls. Underrun = audible
 * gaps between periods, which we observed as ~23 ms of signal followed by
 * silence (one virtio period). A small cushion of a few periods eliminates
 * that while keeping new-SFX latency low.
 *
 * EGOS_TARGET_LEAD_SAMPLES: desired in-flight depth (~93 ms at 44100 Hz).
 * EGOS_MAX_BURST_SAMPLES:   hard limit per Update() to avoid long syscalls.
 */
#define EGOS_TARGET_LEAD_SAMPLES (EGOS_MIX_SAMPLES * 4)
#define EGOS_MAX_BURST_SAMPLES   (EGOS_MIX_SAMPLES * 8)

/*
 * Music gain, applied as oplbuf[s] * EGOS_MUSIC_GAIN_NUM / EGOS_MUSIC_GAIN_DEN
 * when summing into mixbuf. Nuked OPL3's output level for a typical Doom song
 * peaks well below int16 full-scale (the instrument levels in GENMIDI +
 * per-voice 6-bit attenuators leave ~12 dB of headroom), and our SFX path
 * sign-extends DMX 8-bit samples into the top of int16, so at 1:1 the music
 * sits noticeably quieter than gunshots and doors. 3:1 (~+9.5 dB) brings the
 * two busses roughly to parity on D_E1M1 without audible clipping — clamp16
 * still catches the rare peak overshoot. Bump the numerator if you want the
 * music louder still; drop it to 2 for a quieter mix.
 */
#define EGOS_MUSIC_GAIN_NUM 3
#define EGOS_MUSIC_GAIN_DEN 1

static unsigned long long egos_read_mtime(void) {
    volatile unsigned int *lo = (volatile unsigned int *)(CLINT_BASE + 0xBFF8);
    volatile unsigned int *hi = (volatile unsigned int *)(CLINT_BASE + 0xBFFC);
    unsigned int h0, l, h1;
    do {
        h0 = *hi;
        l = *lo;
        h1 = *hi;
    } while (h0 != h1);
    return ((unsigned long long)h0 << 32) | (unsigned long long)l;
}
typedef struct {
    const unsigned char *data;
    int len;
    unsigned int pos_fp;   /* 16.16 source position for rate conversion */
    unsigned int step_fp;  /* 16.16 source step per output sample */
    int left;
    int right;
    int active;
} egos_voice_t;

static egos_voice_t voices[EGOS_MAX_VOICES];
static short mixbuf[EGOS_MIX_SAMPLES * EGOS_AUDIO_CHANNELS];

/*
 * Scratch buffer for OPL3 music output, summed into mixbuf below SFX. We want
 * a separate buffer because OPL3_GenerateStream WRITES (not adds) into its
 * destination, so we cannot ask it to render directly into mixbuf without
 * losing the SFX content.
 */
static short oplbuf[EGOS_MIX_SAMPLES * EGOS_AUDIO_CHANNELS];

/*
 * music_active is set by EGOS_PlaySong / EGOS_StopSong. It gates the OPL
 * render+mix pass in EGOS_mix_block so we don't burn CPU on OPL3 synthesis
 * during the menu / gameplay where no song is loaded yet, e.g. before the
 * first level starts.
 */
static int music_active = 0;

/*
 * Wall-clock pacing. We track total samples written vs. a sample count derived
 * from wall-clock (mtime) so we can keep a constant "lead" ahead of realtime.
 * Using MTIME (10 MHz, same source as DG_GetTicksMs) avoids ms-rounding drift.
 */
static unsigned long long egos_aud_start_mtime;
static unsigned long long egos_aud_total_written;  /* cumulative samples written */

static snddevice_t snd_devices[] = { SNDDEVICE_SB };

static inline int clamp16(int v) {
    if (v < -32768) return -32768;
    if (v > 32767) return 32767;
    return v;
}

static void stop_voice(int channel) {
    if (channel < 0 || channel >= EGOS_MAX_VOICES) {
        return;
    }
    voices[channel].active = 0;
    voices[channel].data = NULL;
    voices[channel].len = 0;
    voices[channel].pos_fp = 0;
    voices[channel].step_fp = 0;
}

static void volsep_to_lr(int vol, int sep, int *left, int *right) {
    int l = vol * (254 - sep) / 254;
    int r = vol * sep / 254;
    *left = (l * 256) / 127;
    *right = (r * 256) / 127;
}

static boolean EGOS_Init(boolean use_sfx_prefix) {
    (void)use_sfx_prefix;
    memset(voices, 0, sizeof(voices));
    egos_aud_start_mtime = 0;
    egos_aud_total_written = 0;
    return true;
}

static void EGOS_Shutdown(void) {
    memset(voices, 0, sizeof(voices));
    egos_aud_start_mtime = 0;
    egos_aud_total_written = 0;
}

static int EGOS_GetSfxLumpNum(sfxinfo_t *sfxinfo) {
    char namebuf[16];
    if (sfxinfo == NULL) {
        return 0;
    }
    memset(namebuf, 0, sizeof(namebuf));
    M_snprintf(namebuf, sizeof(namebuf), "ds%s", sfxinfo->name);
    return W_CheckNumForName(namebuf);
}

/*
 * Returns the number of frames the kernel ring actually accepted. If the
 * ring is full (device stalled) the kernel may take fewer bytes than we
 * submitted; the caller uses the returned frame count to advance its
 * wall-clock pacing so we never mark samples as "played" that we didn't
 * actually hand to the ring.
 */
static int EGOS_mix_block(int nframes, int sfx_active) {
    uint nbytes;
    uint wrote;

    if (nframes <= 0 || nframes > EGOS_MIX_SAMPLES) {
        return 0;
    }
    nbytes = (uint)(nframes * EGOS_AUDIO_CHANNELS * (int)sizeof(short));

    memset(mixbuf, 0, (size_t)nframes * EGOS_AUDIO_CHANNELS * sizeof(short));

    if (sfx_active) {
        for (int s = 0; s < nframes; s++) {
            int mix_l = 0;
            int mix_r = 0;

            for (int ch = 0; ch < EGOS_MAX_VOICES; ch++) {
                egos_voice_t *v = &voices[ch];
                if (!v->active) {
                    continue;
                }
                int src_idx = (int)(v->pos_fp >> 16);
                if (src_idx >= v->len) {
                    stop_voice(ch);
                    continue;
                }

                int sample_u8 = v->data[src_idx];
                int sample = (sample_u8 - 128) << 8;
                mix_l += (sample * v->left) / 256;
                mix_r += (sample * v->right) / 256;
                v->pos_fp += v->step_fp;
            }

            mixbuf[s * 2 + 0] = (short)clamp16(mix_l);
            mixbuf[s * 2 + 1] = (short)clamp16(mix_r);
        }
    }

    /*
     * OPL3 music. i_oplmusic schedules note callbacks via OPL_SetCallback,
     * so the music driver advances time only when we pull samples from it.
     * Render exactly nframes of stereo S16 OPL output into oplbuf, then
     * sum into mixbuf with EGOS_MUSIC_GAIN_NUM/DEN so music sits at the
     * same perceived level as SFX. Per-voice level registers (set by
     * I_OPL_SetMusicVolume) are independent of this gain and still let the
     * in-game music volume slider work.
     */
    if (music_active) {
        OPL_EGOS_Render(oplbuf, nframes);
        for (int s = 0; s < nframes * EGOS_AUDIO_CHANNELS; s++) {
            int m = ((int)oplbuf[s] * EGOS_MUSIC_GAIN_NUM) / EGOS_MUSIC_GAIN_DEN;
            mixbuf[s] = (short)clamp16((int)mixbuf[s] + m);
        }
    }

    wrote = sys_audio_write(mixbuf, nbytes);
    return (int)(wrote / (EGOS_AUDIO_CHANNELS * sizeof(short)));
}

static void EGOS_Update(void) {
    unsigned long long mt = egos_read_mtime();

    if (egos_aud_start_mtime == 0ULL) {
        egos_aud_start_mtime = mt;
        egos_aud_total_written = 0;
        return;
    }

    /* Samples of wall-clock time elapsed since start. */
    unsigned long long elapsed = mt - egos_aud_start_mtime;
    unsigned long long real_time_samples =
        (elapsed * (unsigned long long)EGOS_AUDIO_RATE) / EGOS_MTIME_HZ;

    /* Target queue depth ahead of real time. */
    unsigned long long target =
        real_time_samples + (unsigned long long)EGOS_TARGET_LEAD_SAMPLES;

    /*
     * If we've fallen far behind (emulator hitch), skip forward without
     * rendering so SFX don't stretch in wall-clock time. Advancing voice
     * positions mirrors the real-time samples we're "giving up" so sounds
     * still end at the correct wall-clock moment.
     */
    if (egos_aud_total_written + (unsigned long long)EGOS_MAX_BURST_SAMPLES < target) {
        unsigned long long skip =
            target - egos_aud_total_written - (unsigned long long)EGOS_TARGET_LEAD_SAMPLES;
        for (int ch = 0; ch < EGOS_MAX_VOICES; ch++) {
            egos_voice_t *v = &voices[ch];
            if (!v->active) {
                continue;
            }
            unsigned long long advance = (unsigned long long)v->step_fp * skip;
            v->pos_fp += (unsigned int)advance;
            int src_idx = (int)(v->pos_fp >> 16);
            if (src_idx >= v->len) {
                stop_voice(ch);
            }
        }
        egos_aud_total_written += skip;
    }

    /* Render and submit periods until we reach the target depth or burst cap. */
    int bursts = 0;
    while (egos_aud_total_written + (unsigned long long)EGOS_MIX_SAMPLES <= target &&
           bursts < (EGOS_MAX_BURST_SAMPLES / EGOS_MIX_SAMPLES)) {
        int any_active = 0;
        for (int i = 0; i < EGOS_MAX_VOICES; i++) {
            if (voices[i].active) {
                any_active = 1;
                break;
            }
        }
        int accepted = EGOS_mix_block(EGOS_MIX_SAMPLES, any_active);
        /*
         * Only advance the "played" counter by what the kernel actually
         * accepted into the ring; otherwise a stalled device would let us
         * outrun real time, causing perceived gaps / choppy playback.
         */
        egos_aud_total_written += (unsigned long long)accepted;
        if (accepted < EGOS_MIX_SAMPLES) {
            /* Ring is full: stop pushing and let the device drain. */
            break;
        }
        bursts++;
    }
}

static void EGOS_UpdateSoundParams(int channel, int vol, int sep) {
    int left, right;
    if (channel < 0 || channel >= EGOS_MAX_VOICES || !voices[channel].active) {
        return;
    }
    volsep_to_lr(vol, sep, &left, &right);
    voices[channel].left = left;
    voices[channel].right = right;
}

static int EGOS_StartSound(sfxinfo_t *sfxinfo, int channel, int vol, int sep) {
    int left, right;
    int lumpnum;
    const unsigned char *lump;
    unsigned int lumplen;
    int samplerate;
    int nsamples;

    if (channel < 0 || channel >= EGOS_MAX_VOICES || sfxinfo == NULL) {
        return -1;
    }

    lumpnum = EGOS_GetSfxLumpNum(sfxinfo);
    if (lumpnum < 0) {
        return -1;
    }

    lumplen = (unsigned int)W_LumpLength(lumpnum);
    lump = (const unsigned char *)W_CacheLumpNum(lumpnum, PU_STATIC);
    if (lump == NULL) {
        return -1;
    }

    /* DMX dig sound (matches Chocolate Doom i_sdlsound CacheSFX). */
    if (lumplen < 8u || lump[0] != 0x03 || lump[1] != 0x00) {
        return -1;
    }

    samplerate = (int)(lump[2] | (lump[3] << 8));
    nsamples = (int)(lump[4] | (lump[5] << 8) | (lump[6] << 16) | (lump[7] << 24));
    if (samplerate <= 0) {
        samplerate = 11025;
    }
    if (nsamples <= 48 || (unsigned int)(8 + nsamples) > lumplen) {
        return -1;
    }

    /* Skip first/last 16 bytes of PCM like DMX (see i_sdlsound.c). */

    volsep_to_lr(vol, sep, &left, &right);
    voices[channel].data = lump + 8 + 16;
    voices[channel].len = nsamples - 32;
    voices[channel].pos_fp = 0;
    voices[channel].step_fp =
        (unsigned int)(((unsigned long long)samplerate << 16) / EGOS_AUDIO_RATE);
    if (voices[channel].step_fp == 0) {
        voices[channel].step_fp = 1;
    }
    voices[channel].left = left;
    voices[channel].right = right;
    voices[channel].active = 1;
    return channel;
}

static void EGOS_StopSound(int channel) {
    stop_voice(channel);
}

static boolean EGOS_SoundIsPlaying(int channel) {
    if (channel < 0 || channel >= EGOS_MAX_VOICES) {
        return false;
    }
    return voices[channel].active;
}

static void EGOS_CacheSounds(sfxinfo_t *sounds, int num_sounds) {
    (void)sounds;
    (void)num_sounds;
}

sound_module_t DG_sound_module = {
    snd_devices,
    arrlen(snd_devices),
    EGOS_Init,
    EGOS_Shutdown,
    EGOS_GetSfxLumpNum,
    EGOS_Update,
    EGOS_UpdateSoundParams,
    EGOS_StartSound,
    EGOS_StopSound,
    EGOS_SoundIsPlaying,
    EGOS_CacheSounds,
};

/*
 * Music support: thin wrapper around chocolate-doom's music_opl_module
 * (see i_oplmusic.c), which converts MUS->MIDI and drives our software
 * Nuked OPL3 emulator (opl/opl3.c) via the EGOS OPL driver (opl/opl_egos.c).
 *
 * Why wrap instead of using music_opl_module directly?
 *   - We want to flip a local `music_active` flag on PlaySong/StopSong so
 *     EGOS_mix_block can skip the OPL3_GenerateStream pass when no song is
 *     loaded (the menu, level transitions, etc.). That saves real CPU
 *     under qemu-system-riscv32 / TCG, where Nuked OPL3 at 44.1 kHz is
 *     not free.
 *   - We want OPL_SetSampleRate forced to EGOS_AUDIO_RATE so the synth
 *     produces samples at the same rate the mixer pushes them (no second
 *     resampling stage inside opl_egos).
 */
/* music_opl_module is declared (non-const) in i_sound.h, defined (const) in
 * i_oplmusic.c. Chocolate-doom relies on the same loose declaration; we just
 * use the symbol via the i_sound.h declaration we've already included above. */

static boolean EGOS_MusicInit(void) {
    /*
     * Ensure the OPL emulator runs at our output rate; i_oplmusic uses the
     * global snd_samplerate (i_sound.c) which already defaults to 44100,
     * but we set it explicitly to keep the audio chain locked together
     * even if a config var or DEH patch tweaks snd_samplerate later.
     */
    OPL_SetSampleRate(EGOS_AUDIO_RATE);
    return music_opl_module.Init();
}

static void EGOS_MusicShutdown(void) {
    music_active = 0;
    music_opl_module.Shutdown();
}

static void EGOS_SetMusicVolume(int volume) {
    music_opl_module.SetMusicVolume(volume);
}

static void EGOS_PauseMusic(void) {
    music_opl_module.PauseMusic();
}

static void EGOS_ResumeMusic(void) {
    music_opl_module.ResumeMusic();
}

static void *EGOS_RegisterSong(void *data, int len) {
    return music_opl_module.RegisterSong(data, len);
}

static void EGOS_UnRegisterSong(void *handle) {
    music_opl_module.UnRegisterSong(handle);
}

static void EGOS_PlaySong(void *handle, boolean looping) {
    music_opl_module.PlaySong(handle, looping);
    music_active = 1;
}

static void EGOS_StopSong(void) {
    music_opl_module.StopSong();
    music_active = 0;
}

static boolean EGOS_MusicIsPlaying(void) {
    return music_opl_module.MusicIsPlaying();
}

music_module_t DG_music_module = {
    snd_devices,
    arrlen(snd_devices),
    EGOS_MusicInit,
    EGOS_MusicShutdown,
    EGOS_SetMusicVolume,
    EGOS_PauseMusic,
    EGOS_ResumeMusic,
    EGOS_RegisterSong,
    EGOS_UnRegisterSong,
    EGOS_PlaySong,
    EGOS_StopSong,
    EGOS_MusicIsPlaying,
    NULL,
};
