/* SPDX-License-Identifier: GPL-3.0-or-later
 * Turns a webcam picture into the one drawn on the screen. */
#ifndef GOLIVE_PICTURE_H
#define GOLIVE_PICTURE_H

#include <stddef.h>
#include <stdint.h>

/* A JPEG or BMP, cut to 16:9 and scaled to FX_WIDTH x FX_HEIGHT RGBA. 0 or -1. */
int picture_scale(const uint8_t *file, size_t n, uint8_t *rgba);
/* The same pixels as an uncompressed PNG, always the same size. */
#define PICTURE_PNG_ROOM (480 * 270 * 4 + 1024)
size_t picture_png(const uint8_t *rgba, uint8_t out[PICTURE_PNG_ROOM]);

#endif
