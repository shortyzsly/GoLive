/* SPDX-License-Identifier: GPL-3.0-or-later
 * Keeps the effects helper running while the overlay, webcam or microphone is on. */
#ifndef GOLIVE_EFFECTS_H
#define GOLIVE_EFFECTS_H

#include "../effects/wire.h"

int effects_start(void);                   /* 0 or -1 */
void effects_want(const uint8_t on[FX_COUNT]);
void effects_status(fx_report *out);
int helper_launch(void);                   /* 0 or -1. Provided by main.c. */

#endif
