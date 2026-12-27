/* SPDX-License-Identifier: GPL-3.0-or-later
 * RTMPS publishing client. */
#ifndef GOLIVE_RTMP_H
#define GOLIVE_RTMP_H

#include "link.h"

typedef struct rtmp rtmp;
typedef struct { const char *url, *key; int height, kbps; } rtmp_target;

/* Returns once the platform has accepted the stream. */
rtmp *rtmp_open(const rtmp_target *t, const volatile int *stop, int *err);
/* Sends one LINK_VIDEO_CONFIG, LINK_AUDIO_CONFIG, LINK_VIDEO or LINK_AUDIO
 * message and handles anything the platform sent. 0 or an error. */
int   rtmp_send(rtmp *r, const link_header *h, const uint8_t *data, uint32_t ts_ms);
void  rtmp_close(rtmp *r);

#endif
