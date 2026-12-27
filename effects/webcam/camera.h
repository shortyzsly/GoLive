/* SPDX-License-Identifier: GPL-3.0-or-later
 * Finds a webcam and keeps its newest picture. */
#ifndef GOLIVE_CAMERA_H
#define GOLIVE_CAMERA_H

#include "uvc.h"

typedef struct { char name[96]; int camera, microphone; /* microphone: audio class version */ } camera_device;
typedef struct {
  camera_device devices[16];
  int device_count, running;
  char message[200];           /* what happened, for the person testing */
  uvc_mode mode;
  uint32_t pictures, packets, empty, errors;
  int bulk, failure, resets;   /* kind of channel, last USB status that failed, and resets tried */
} camera_status;

void camera_scan(void);        /* look at what is plugged in and (re)start the first webcam */
void camera_look(void);        /* the same, but a picture that is arriving is left alone */
void camera_check(void);       /* call often: resets a webcam that has gone quiet */
void camera_stop(void);        /* also turns its light off */
void camera_get(camera_status *out);
size_t camera_picture(uint8_t **out); /* for a browser; free it. 0 when there is none */

#endif
