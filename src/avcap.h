/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps5-web-stream, Copyright (C) 2026 heydemoura */
#ifndef GOLIVE_AVCAP_H
#define GOLIVE_AVCAP_H

#include "layout.h"
#include <stdint.h>
#include <stddef.h>

typedef struct {
  int      width, height;
  int      fps;
  int      bitrate;      /* requested video bitrate, kilobits per second */
} avcap_config;

typedef struct {
  size_t   len;          /* encoded bytes in the caller buffer */
  uint64_t pts_us;       /* presentation timestamp, microseconds */
  uint64_t dts_us;
  int      keyframe;     /* 1 if this access unit is an IDR */
} avcap_frame;

/* Load and resolve libSceAvcap2; returns 0 on success. */
int  avcap_load(void);

/* Initialize the capture service (sceAvcap2Initialize). */
int  avcap_init(void);

/* Open video; audio capture/encoding is owned by audio.h. */
int  avcap_open(const avcap_config *cfg, const capture_layout *layout);
/* Resource held by the open video session; pass to audio_capture_open.
 * Returns -1 when video is closed. Audio must close before avcap_close. */
int  avcap_resource_id(void);

/* Read one encoded video access unit into `buf`. Returns:
 *   1  frame produced (fills `fr`)
 *   0  nothing ready yet, try again
 *  <0  fatal error (the SCE return code) */
int  avcap_read_video(uint8_t *buf, size_t bufsize, avcap_frame *fr);

/* Stop and close video only; the shared service stays initialized for audio. */
void avcap_close(void);
/* After every video/audio handle has closed. */
void avcap_terminate(void);

/* Last raw SCE return code seen, for diagnostics. */
int  avcap_last_error(void);

#endif /* GOLIVE_AVCAP_H */
