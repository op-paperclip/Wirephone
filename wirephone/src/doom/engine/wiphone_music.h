/* WiPhone glue between FPDoom's music API and the vendored OPL2 synth.
 *
 * All OPL chip / register access happens on the audio mixer task. The Doom
 * engine task only posts play/stop/volume/pause requests, which the mixer task
 * applies before rendering. This keeps the single-threaded dbopl emulator free
 * of cross-core races without a chip-wide lock on the render hot path. */
#ifndef WIPHONE_MUSIC_H
#define WIPHONE_MUSIC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Mixer task: one-time OPL init + GENMIDI load. Safe to call repeatedly. */
void WiPhoneDoomMusicInit(int sampleRate);

/* Engine task: request a song (bare lump name without the "D_" prefix, e.g.
 * "e1m1") or a stop. Applied by the mixer task on its next block. */
void WiPhoneDoomMusicRequestPlay(const char *name, int looping);
void WiPhoneDoomMusicRequestStop(void);

/* Any task: desired volume (0..15) and pause state; applied by the mixer. */
void WiPhoneDoomMusicSetVolume(int volume);
void WiPhoneDoomMusicSetPaused(int paused);

/* Mixer task only: apply pending requests, then render `frames` stereo 16-bit
 * samples of music into `dest` at the sample rate passed to init. */
void WiPhoneDoomMusicServiceAndRender(int16_t *dest, unsigned frames);

/* Read-only diagnostics: whether the OPL synth initialised, whether a song is
 * currently registered, and the peak amplitude rendered since the last read
 * (reset on read). Used by the harness to confirm music output objectively. */
void WiPhoneDoomMusicDiag(int *ready, int *songActive, uint32_t *renderPeak);

#ifdef __cplusplus
}
#endif

#endif /* WIPHONE_MUSIC_H */
