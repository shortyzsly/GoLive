/* SPDX-License-Identifier: GPL-3.0-or-later
 * Where each field sits in the capture request. The system library changes
 * this between firmware families, so a wrong layout must never be guessed. */
#ifndef GOLIVE_LAYOUT_H
#define GOLIVE_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#define LAYOUT_MAX_REQUEST 0x300

typedef struct { uint16_t offset; uint8_t size; uint8_t bytes[16]; } layout_init;

typedef struct {
  uint16_t request_size;
  uint16_t rate, rate_size;              /* bitrate group */
  uint16_t image, image_size, image_item; /* output picture group */
  uint16_t width, paste, mode, color;
  uint8_t  long_tail;                    /* extra fields after the colour group */
  const layout_init *init;               /* NULL when only the groups are needed */
  size_t init_count;
} capture_layout;

/* NULL when no layout was measured for this version. */
const capture_layout *layout_for(uint32_t version);
const capture_layout *layout_current(void);

#endif
