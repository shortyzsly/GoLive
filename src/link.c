/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "link.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

/* Bytes read before end of file, or -1. */
static ssize_t read_all(int fd, void *buf, size_t len) {
  size_t got = 0;
  while (got < len) {
    ssize_t n = read(fd, (uint8_t *)buf + got, len - got);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) return -1;
    if (!n) break;
    got += (size_t)n;
  }
  return (ssize_t)got;
}

static int write_all(int fd, const void *buf, size_t len) {
  for (size_t done = 0; done < len;) {
    ssize_t n = write(fd, (const uint8_t *)buf + done, len - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    done += (size_t)n;
  }
  return 0;
}

/* Both ends come from the same .elf, so the struct itself is the format. */
int link_send(int fd, const link_header *h, const void *data) {
  link_header clean;
  memset(&clean, 0, sizeof(clean)); /* no stray padding bytes */
  clean.type = h->type; clean.keyframe = h->keyframe; clean.len = h->len;
  clean.pts_us = h->pts_us; clean.dts_us = h->dts_us;
  if (h->len > LINK_MAX_DATA) return -1;
  if (write_all(fd, &clean, sizeof(clean))) return -1;
  return h->len ? write_all(fd, data, h->len) : 0;
}

int link_recv(int fd, link_header *h, uint8_t *buf, size_t cap) {
  ssize_t n = read_all(fd, h, sizeof(*h));
  if (!n) return 0;
  if (n != (ssize_t)sizeof(*h) || h->type < LINK_START || h->type > LINK_ERROR ||
      h->len > LINK_MAX_DATA || h->len > cap) return -1;
  return read_all(fd, buf, h->len) == (ssize_t)h->len ? 1 : -1;
}
