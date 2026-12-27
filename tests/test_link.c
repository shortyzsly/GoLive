/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/link.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static uint8_t raw[256];
static size_t raw_len;

/* Capture what link_send puts on the wire. */
static void encode(const link_header *h, const void *data) {
  int s[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
  assert(!link_send(s[0], h, data));
  raw_len = (size_t)read(s[1], raw, sizeof(raw));
  close(s[0]); close(s[1]);
}

static void *drip(void *arg) {
  int fd = *(int *)arg;
  for (size_t i = 0; i < raw_len; i++) { assert(write(fd, raw + i, 1) == 1); usleep(200); }
  close(fd);
  return NULL;
}

static int recv_raw(link_header *h, uint8_t *buf, size_t cap) {
  int s[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
  assert(write(s[0], raw, raw_len) == (ssize_t)raw_len);
  close(s[0]);
  int r = link_recv(s[1], h, buf, cap);
  close(s[1]);
  return r;
}

int main(void) {
  link_header h = {.type = LINK_VIDEO, .keyframe = 1, .len = 5, .pts_us = 1ull << 40, .dts_us = 77}, got;
  uint8_t buf[64];

  encode(&h, "hello");
  int s[2];
  pthread_t t;
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
  pthread_create(&t, NULL, drip, &s[0]);
  assert(link_recv(s[1], &got, buf, sizeof(buf)) == 1);
  assert(got.type == LINK_VIDEO && got.keyframe == 1 && got.len == 5);
  assert(got.pts_us == 1ull << 40 && got.dts_us == 77 && !memcmp(buf, "hello", 5));
  assert(link_recv(s[1], &got, buf, sizeof(buf)) == 0); /* closed between messages */
  pthread_join(t, NULL);
  close(s[1]);

  raw_len--;                          /* cut off inside the data */
  assert(recv_raw(&got, buf, sizeof(buf)) == -1);
  raw_len = 3;                        /* cut off inside the header */
  assert(recv_raw(&got, buf, sizeof(buf)) == -1);

  encode(&h, "hello");
  assert(recv_raw(&got, buf, 4) == -1); /* larger than the buffer */

  h.type = 99;
  encode(&h, "hello");
  assert(recv_raw(&got, buf, sizeof(buf)) == -1);

  h.type = LINK_VIDEO;
  h.len = LINK_MAX_DATA + 1;
  assert(link_send(1, &h, "x") == -1);

  h = (link_header){.type = LINK_STOP};
  encode(&h, NULL);
  assert(recv_raw(&got, buf, sizeof(buf)) == 1 && got.type == LINK_STOP && !got.len);
  puts("link: ok");
}
