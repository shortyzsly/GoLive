/* SPDX-License-Identifier: GPL-3.0-or-later
 * The publishing client against a scripted server held in memory. */
#include "../src/rtmp.h"
#include "../src/tls.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t in[1 << 16], *out;
static size_t in_len, in_pos, out_len, out_cap;
static char host[128];
static int port, closed;

struct tls { int x; } conn;
tls *tls_connect(const char *h, int p, int ms, const volatile int *stop, int *err) {
  (void)ms; (void)stop; (void)err;
  snprintf(host, sizeof(host), "%s", h);
  port = p; closed = 0;
  return &conn;
}
int tls_write(tls *t, const void *d, size_t n) {
  assert(t == &conn);
  if (out_len + n > out_cap) assert((out = realloc(out, out_cap = (out_len + n) * 2)));
  memcpy(out + out_len, d, n);
  out_len += n;
  return 0;
}
int tls_read(tls *t, void *d, size_t n) {
  assert(t == &conn);
  if (in_pos == in_len) return NET_IO;
  if (n > in_len - in_pos) n = in_len - in_pos;
  if (n > 7) n = 7; /* short reads */
  memcpy(d, in + in_pos, n);
  in_pos += n;
  return (int)n;
}
int tls_readable(tls *t) { (void)t; return in_pos < in_len; }
void tls_close(tls *t) { assert(t == &conn); closed = 1; }

static void raw(const void *d, size_t n) { memcpy(in + in_len, d, n); in_len += n; }
/* One server message in chunks of `size`. */
static void message(int csid, int type, const void *data, size_t len, size_t size) {
  uint8_t h[12] = {(uint8_t)csid, 0, 0, 0, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len, (uint8_t)type, 0, 0, 0, 0};
  raw(h, 12);
  for (size_t i = 0; i < len; i += size) {
    uint8_t next = (uint8_t)(0xc0 | csid);
    if (i) raw(&next, 1);
    raw((const uint8_t *)data + i, len - i < size ? len - i : size);
  }
}
#define CONNECT_OK "\2\0\7_result\0\x3f\xf0\0\0\0\0\0\0\5\5"
#define STREAM_IS_1 "\2\0\7_result\0\x40\x10\0\0\0\0\0\0\5\0\x3f\xf0\0\0\0\0\0\0"
static void status(const char *code) {
  uint8_t b[400] = "\2\0\x08onStatus\0\0\0\0\0\0\0\0\0\5\3\0\4code\2\0";
  size_t n = 30;
  b[n++] = (uint8_t)strlen(code);
  memcpy(b + n, code, strlen(code)); n += strlen(code);
  memcpy(b + n, "\0\7padding\2\0\xc8", 13); n += 12; /* pushes the message past one 128-byte chunk */
  memset(b + n, 'x', 200); n += 200;
  memcpy(b + n, "\0\0\x09", 3); n += 3;
  message(5, 20, b, n, 128);
}
static void hello(void) {
  static uint8_t s[1 + 1536 * 2] = {3};
  in_len = in_pos = out_len = 0;
  raw(s, sizeof(s));
  message(2, 5, "\0\x26\x25\xa0", 4, 128);
  message(2, 6, "\0\x26\x25\xa0\2", 5, 128);
  message(3, 20, CONNECT_OK, sizeof(CONNECT_OK) - 1, 128);
  message(3, 20, STREAM_IS_1, sizeof(STREAM_IS_1) - 1, 128);
}

/* Decode what the client sent. */
typedef struct { int type; uint32_t ts, stream; size_t len; uint8_t *data; } got;
static size_t pos, chunk;
static int next(got *g) {
  if (pos >= out_len) return 0;
  uint8_t *p = out + pos;
  assert(p[0] >> 6 == 0);
  uint32_t ts = p[1] << 16 | p[2] << 8 | p[3];
  size_t len = (size_t)(p[4] << 16 | p[5] << 8 | p[6]);
  g->type = p[7]; g->len = len;
  g->stream = p[8] | p[9] << 8;
  int csid = p[0] & 63, ext = ts == 0xffffff;
  pos += 12;
  if (ext) { ts = (uint32_t)out[pos] << 24 | out[pos+1] << 16 | out[pos+2] << 8 | out[pos+3]; pos += 4; }
  g->ts = ts;
  g->data = malloc(len + 1);
  for (size_t i = 0; i < len; i += chunk) {
    if (i) {
      assert(out[pos++] == (0xc0 | csid));
      if (ext) { assert((uint32_t)(out[pos] << 24 | out[pos+1] << 16 | out[pos+2] << 8 | out[pos+3]) == ts); pos += 4; }
    }
    size_t n = len - i < chunk ? len - i : chunk;
    memcpy(g->data + i, out + pos, n);
    pos += n;
  }
  assert(pos <= out_len);
  if (g->type == 1) chunk = (size_t)(g->data[0] << 24 | g->data[1] << 16 | g->data[2] << 8 | g->data[3]);
  return 1;
}
static int has(const got *g, const char *text) {
  for (size_t i = 0; i + strlen(text) <= g->len; i++) if (!memcmp(g->data + i, text, strlen(text))) return 1;
  return 0;
}

int main(void) {
  rtmp_target t = {"rtmps://live.example:1443/app/x", "se-cret", 1080, 6000};
  int err = 0;
  hello(); status("NetStream.Publish.Start");
  rtmp *r = rtmp_open(&t, NULL, &err);
  assert(r && !err && !strcmp(host, "live.example") && port == 1443);

  static uint8_t big[10000];
  for (size_t i = 0; i < sizeof(big); i++) big[i] = (uint8_t)(i * 7);
  link_header h = {.type = LINK_VIDEO_CONFIG, .len = 20};
  assert(!rtmp_send(r, &h, big, 0));
  h = (link_header){.type = LINK_AUDIO_CONFIG, .len = 2};
  assert(!rtmp_send(r, &h, (const uint8_t *)"\x11\x90", 0));
  message(2, 5, "\0\0\0\x64", 4, 128); /* wants a receipt every 100 bytes */
  message(2, 4, "\0\6\1\2\3\4", 6, 128); /* ping */
  h = (link_header){.type = LINK_VIDEO, .keyframe = 1, .len = sizeof(big), .pts_us = 50000, .dts_us = 0};
  assert(!rtmp_send(r, &h, big, 0x1000005));
  h = (link_header){.type = LINK_AUDIO, .len = 9};
  assert(!rtmp_send(r, &h, big, 40));

  pos = 1 + 1536 * 2; chunk = 128;
  assert(out[0] == 3);
  got g;
  int step = 0, receipts = 0;
  while (next(&g)) {
    if (g.type == 20 && has(&g, "connect")) {
      assert(step++ == 0 && has(&g, "app/x") && has(&g, "rtmps://live.example:1443/app/x") && has(&g, "GoLive"));
      assert(!has(&g, "se-cret"));
    } else if (g.type == 20 && has(&g, "createStream")) assert(step++ == 1);
    else if (g.type == 20 && has(&g, "publish") && has(&g, "live")) assert(step++ == 2 && has(&g, "se-cret") && g.stream == 1);
    else if (g.type == 18) assert(step++ == 3 && has(&g, "@setDataFrame") && has(&g, "onMetaData") && g.stream == 1);
    else if (g.type == 9 && g.data[1] == 0) assert(step++ == 4 && g.data[0] == 0x17 && g.len == 25);
    else if (g.type == 8 && g.data[1] == 0) assert(step++ == 5 && g.data[0] == 0xaf && g.len == 4);
    else if (g.type == 9) {
      assert(step++ == 6 && g.data[0] == 0x17 && g.data[1] == 1 && g.data[4] == 50); /* 50 ms later on screen */
      assert(g.ts == 0x1000005 && g.len == sizeof(big) + 5 && !memcmp(g.data + 5, big, sizeof(big)));
    } else if (g.type == 4) assert(step++ == 7 && !memcmp(g.data, "\0\7\1\2\3\4", 6));
    else if (g.type == 3) { assert(g.len == 4 && g.data[2]); receipts++; }
    else if (g.type == 8) assert(step++ == 8 && g.ts == 40 && g.data[1] == 1);
    free(g.data);
  }
  assert(step == 9 && receipts);

  /* The platform ends the stream. */
  status("NetStream.Publish.BadName");
  assert(rtmp_send(r, &h, big, 60) == RTMP_REFUSED);
  rtmp_close(r);
  assert(closed);

  hello(); status("NetStream.Publish.BadName");
  assert(!rtmp_open(&t, NULL, &err) && err == RTMP_REFUSED && closed);
  hello(); /* server hangs up before accepting */
  assert(!rtmp_open(&t, NULL, &err) && err == NET_IO && closed);

  in_len = in_pos = 0; /* not an RTMP server */
  for (int i = 0; i < 100; i++) raw("HTTP/1.1 400 Bad Request 400 400", 32);
  assert(!rtmp_open(&t, NULL, &err) && err == RTMP_PROTOCOL);

  hello(); /* absurd message length */
  raw("\3\0\0\0\xff\xff\xff\x14\0\0\0\0", 12);
  assert(!rtmp_open(&t, NULL, &err) && err == RTMP_PROTOCOL);

  t.url = "rtmp://live.example/app";
  assert(!rtmp_open(&t, NULL, &err) && err == RTMP_PROTOCOL);
  free(out);
  puts("rtmp: ok");
}
