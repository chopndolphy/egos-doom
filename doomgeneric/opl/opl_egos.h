/* EGOS-specific OPL driver pull API. Companion to opl.h.
 *
 * opl.h is the generic Chocolate Doom OPL interface (OPL_Init, OPL_WriteRegister,
 * etc. - driven by the MUS-to-OPL music player in i_oplmusic.c).
 *
 * This header exposes the one extra hook the EGOS audio mixer needs:
 * OPL_EGOS_Render(buf, nframes) synthesises nframes of stereo S16 music
 * into buf and advances the driver's internal clock + callback queue.
 */

#ifndef OPL_EGOS_H
#define OPL_EGOS_H

int OPL_EGOS_Render(short *buf, int nframes);

#endif /* OPL_EGOS_H */
