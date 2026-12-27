/* SPDX-License-Identifier: GPL-3.0-or-later
 * Saved accounts, app IDs and settings. They are encrypted; see vault.h. */
#ifndef GOLIVE_STORE_H
#define GOLIVE_STORE_H

#include "../effects/wire.h"
#include <stddef.h>
#include <stdint.h>

#ifndef GOLIVE_DATA_DIR
#define GOLIVE_DATA_DIR "/data/golive"
#endif

typedef enum { TWITCH, YOUTUBE, KICK, PLATFORM_COUNT } platform;
enum { YT_UNLISTED, YT_PUBLIC, YT_PRIVATE };

typedef struct {
  char url[256], key[256];           /* where to publish */
  char access[2048], refresh[2048];  /* account login; empty for a pasted key */
  char name[128];                    /* channel name to show */
  char stream_id[128];               /* YouTube's reusable stream */
  int64_t expires;                   /* Unix seconds */
  int kbps;
} account;

/* The app each person registers with Twitch or Google, for account login. */
typedef struct { char id[256], secret[128]; } app_ids;

/* A device paired for remote control. Only a hash of its token is kept, which
 * can't be used to get in. */
#define DEVICES 4
typedef enum { NO_DEVICE, PAIRED_NOW, REMEMBERED } device_kind; /* PAIRED_NOW is never saved */
typedef struct { uint8_t hash[32]; int64_t used; /* Unix seconds */ device_kind kind; } device;

typedef struct {
  account accounts[PLATFORM_COUNT];
  app_ids apps[PLATFORM_COUNT];      /* Kick has none */
  int height;                        /* 720 or 1080 */
  int yt_privacy, yt_kids;
  int overlay, webcam, mic;          /* effects that are on */
  fx_look look;                      /* where the webcam is, and its frame's colour */
  device devices[DEVICES];           /* oldest first, without gaps */
} settings;

extern const char *const platform_names[PLATFORM_COUNT];  /* "twitch", ... */
extern const int platform_max_kbps[PLATFORM_COUNT];

void store_defaults(settings *s);
int store_load(const char *dir, settings *s);        /* 0 loaded, 1 defaults used */
int store_save(const char *dir, const settings *s);  /* 0 or -1; never leaves a partial file */
void store_drop_damaged(const char *dir); /* the copy kept of a damaged file, which can hold keys */

/* Tidy pasted text. 0 on success, -1 when it cannot be a key or address. */
int clean_key(const char *in, char *out, size_t cap);
int clean_url(const char *in, char *out, size_t cap);
int clean_color(const char *in, uint8_t rgb[3]);  /* six hex digits, such as ffb547 */

#endif
