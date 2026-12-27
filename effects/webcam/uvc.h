/* SPDX-License-Identifier: GPL-3.0-or-later
 * The USB Video Class: what a webcam offers, and how its pictures arrive.
 * Everything here comes from the device, so every length is checked. */
#ifndef GOLIVE_UVC_H
#define GOLIVE_UVC_H

#include <stddef.h>
#include <stdint.h>

typedef enum { UVC_MJPEG, UVC_YUY2, UVC_UYVY, UVC_NV12 } uvc_kind;
typedef struct { uvc_kind kind; uint8_t format, frame; int width, height; uint32_t interval; /* 100 ns */ } uvc_mode;
typedef struct { uint8_t setting, endpoint; int bulk; uint32_t packet; /* bytes each time */ } uvc_setting;

typedef struct {
  uint8_t control, stream;     /* interface numbers */
  uint16_t version;            /* 0x0100, 0x0110 or 0x0150 */
  uvc_mode modes[96];
  int mode_count;
  uvc_setting settings[32];
  int setting_count;
} uvc_camera;

/* 0 when the configuration has a camera whose pictures can be read. */
int uvc_parse(const uint8_t *config, size_t n, uvc_camera *cam);
/* The audio class version of a microphone in the configuration (1, 2 or 3), or 0. */
int uvc_microphone(const uint8_t *config, size_t n);
/* A mode near 960x540 at up to 30 pictures a second. `fast` is USB 3. */
const uvc_mode *uvc_pick(const uvc_camera *cam, int fast);
/* The smallest setting that carries `payload` bytes, or the largest there is. */
const uvc_setting *uvc_fit(const uvc_camera *cam, uint32_t payload);

#define UVC_PROBE_MAX 48
size_t uvc_probe_size(uint16_t version);
void uvc_probe_fill(uint8_t out[UVC_PROBE_MAX], const uvc_mode *mode);
uint32_t uvc_probe_payload(const uint8_t probe[UVC_PROBE_MAX]);

/* Joins payloads into pictures and calls `done` with each whole one. */
typedef struct {
  uvc_kind kind;
  size_t whole;                /* exact size, or 0 for MJPEG */
  uint8_t *data;
  size_t cap, len;
  int id, bad;                 /* id: -1 until the first payload */
  void (*done)(const uint8_t *data, size_t n);
} uvc_joiner;
void uvc_join(uvc_joiner *j, const uint8_t *payload, size_t n);

/* A picture a browser can show, in `*out` (free it): JPEG or BMP. Its size, or 0. */
size_t uvc_browser_picture(const uvc_mode *mode, const uint8_t *data, size_t n, uint8_t **out);

#endif
