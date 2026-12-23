/* SPDX-License-Identifier: GPL-3.0-or-later
 * Messages between the main process and the capture process, over loopback. */
#ifndef GOLIVE_LINK_H
#define GOLIVE_LINK_H

#include <stddef.h>
#include <stdint.h>

#ifndef LINK_PORT
#define LINK_PORT 9471
#endif
#define LINK_MAX_DATA (4u * 1024 * 1024)

enum {
  LINK_START = 1,     /* to capture: link_start */
  LINK_STOP,          /* to capture: no data */
  LINK_VIDEO_CONFIG,  /* AVCDecoderConfigurationRecord */
  LINK_AUDIO_CONFIG,  /* AudioSpecificConfig */
  LINK_VIDEO,         /* one picture, length-prefixed NAL units */
  LINK_AUDIO,         /* one raw AAC frame */
  LINK_ERROR          /* one of the LINK_FAIL_ texts, no terminator */
};

#define LINK_FAIL_UNSUPPORTED "unsupported" /* no capture layout for this console */
#define LINK_FAIL_REFUSED     "refused"     /* the system would not start capture */
#define LINK_FAIL_RESTART     "restart"     /* capture is stuck; start a new process */

typedef struct { uint8_t type, keyframe; uint32_t len; uint64_t pts_us, dts_us; } link_header;
typedef struct { uint32_t height, kbps; } link_start;

int link_send(int fd, const link_header *h, const void *data);              /* 0 or -1 */
int link_recv(int fd, link_header *h, uint8_t *buf, size_t cap);            /* 1 message, 0 closed, -1 invalid */

#endif
