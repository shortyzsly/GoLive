/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adds the microphone to the game's sound. Used by the capture process. */
#ifndef GOLIVE_MIC_H
#define GOLIVE_MIC_H

#include <stddef.h>
#include <stdint.h>

#define MIC_ROOM 16384            /* samples kept, a third of a second */
typedef struct { int16_t samples[MIC_ROOM]; uint32_t in; double out; int playing; float level; } mic_mixer;

void mic_push(mic_mixer *m, const int16_t *samples, size_t n);
void mic_add(mic_mixer *m, float *stereo, size_t frames);

/* Collects what the helper sent and adds it. Does nothing while the microphone is off. */
void mic_mix(float *stereo, size_t frames);
void mic_close(void);

#endif
