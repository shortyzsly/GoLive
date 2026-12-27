/* SPDX-License-Identifier: GPL-3.0-or-later
 * One live stream, from pressing Go live to pressing Stop. */
#ifndef GOLIVE_SESSION_H
#define GOLIVE_SESSION_H

#include "accounts.h"

typedef enum { IDLE, WAITING_GAME, STARTING, LIVE, CAPTURE_RESTART, RECONNECTING, STOPPING, FAILED } live_state;
typedef struct { live_state state; platform where; int64_t live_seconds; uint32_t dropped; char message[160]; } live_status;

int  session_start(platform p, const settings *s, account_changed changed, void *arg); /* -1 while one is running */
void session_stop(void);                    /* returns at once; the state becomes IDLE when done */
void session_status(live_status *out);

/* Starts a new capture process. 0 or -1. Provided by main.c. */
int capture_launch(void);
/* Whether a game is open: 1, 0, or -1 if the console won't say. Provided by main.c. */
int game_open(void);

#endif
