/* SPDX-License-Identifier: GPL-3.0-or-later
 * Messages between GoLive, the effects helper, and the small renderer inside
 * the PS5's interface. All of it stays on this console's loopback address. */
#ifndef GOLIVE_WIRE_H
#define GOLIVE_WIRE_H

#include <stdint.h>

#define FX_VERSION 5
#ifndef FX_MAIN_PORT
#define FX_MAIN_PORT 9472       /* GoLive listens, the helper connects */
#define FX_RENDERER_PORT 9473   /* the helper listens, the renderer connects */
#define FX_MIC_PORT 9474        /* the helper listens, capture connects: plain 48 kHz mono int16 */
#endif

/* The webcam picture as it is sent, which is also its large size on a 1920x1080 screen */
#define FX_WIDTH 480
#define FX_HEIGHT 270
#define FX_RAW_SIZE (FX_WIDTH * FX_HEIGHT * 4)
#define FX_GRAIN 256            /* microphone samples at a time */

#define FX_MAGIC 0x33584647u
enum {
  FX_WANT = 1,  /* GoLive to helper: fx_want */
  FX_REPORT,    /* helper to GoLive: fx_report */
  FX_SHOW,      /* helper to renderer: fx_show */
  FX_CALLS,     /* helper to renderer: addresses of the functions in FX_CALL_NAMES */
  FX_PICTURE,   /* helper to renderer: RGBA pixels, or a PNG of them for FX_DECODE */
  FX_STATE,     /* renderer to helper: fx_state */
  FX_AGAIN,     /* renderer to helper: libraries were loaded, look the functions up again */
  FX_SOUND      /* renderer to helper: FX_GRAIN samples */
};
typedef struct { uint32_t magic, type, len; } fx_header;

/* The overlay is the frame around the webcam. */
enum { FX_OVERLAY, FX_WEBCAM, FX_MIC, FX_COUNT };
enum { FX_OFF, FX_WAITING, FX_WORKING, FX_PROBLEM };
enum { FX_TOP_LEFT, FX_TOP_RIGHT, FX_BOTTOM_LEFT, FX_BOTTOM_RIGHT, FX_CORNERS };
enum { FX_SMALL, FX_MEDIUM, FX_LARGE, FX_SIZES };
typedef struct { uint8_t corner, size, color[3]; } fx_look; /* the webcam's place, and its frame's red, green and blue */
typedef struct { uint8_t on[FX_COUNT]; fx_look look; } fx_want;
typedef struct { uint8_t state[FX_COUNT]; char text[FX_COUNT][120]; } fx_report;

/* Two ways to put a moving picture on the screen. */
enum { FX_NO_METHOD, FX_IN_PLACE, FX_DECODE };
typedef struct { uint8_t overlay, webcam, mic, method; fx_look look; } fx_show;
enum { FX_MIC_CLOSED, FX_MIC_OPEN, FX_MIC_MUTED, FX_MIC_NONE, FX_MIC_FAILED };
typedef struct {
  char stage[32];
  uint32_t rate;                 /* screen updates a second */
  uint32_t pictures;             /* shown so far */
  uint32_t mic;
  int32_t error;                 /* from opening the microphone */
  uint8_t frame, bad_method;     /* the frame is drawn; a method that failed */
} fx_state;

#define FX_CALL_NAMES {"sceAudioInOpen", "sceAudioInInput", "sceAudioInClose", "sceAudioInGetSilentState", "sceAudioOutOpen", \
                       "sceAudioOutOutput", "sceAudioOutClose", "sceUserServiceGetForegroundUser", "sceKernelLoadStartModule"}
enum { CALL_IN_OPEN, CALL_IN_READ, CALL_IN_CLOSE, CALL_IN_SILENT, CALL_OUT_OPEN, CALL_OUT_WRITE, CALL_OUT_CLOSE, CALL_USER, CALL_LOAD, CALL_COUNT };

#endif
