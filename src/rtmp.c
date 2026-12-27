/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rtmp.h"
#include "tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIMEOUT_MS 10000
#define SEND_CHUNK 4096u
#define MAX_MESSAGE 65536u /* servers only send small ones */
#define AUDIO_KBPS 160

enum { SET_CHUNK = 1, RECEIPT = 3, CONTROL = 4, WINDOW = 5, AUDIO = 8, VIDEO = 9, DATA = 18, COMMAND = 20 };

typedef struct { uint8_t *data; uint32_t len, got; int type, extended; } channel;

struct rtmp {
  tls *net;
  int err;
  uint32_t stream, chunk_in, chunk_out;
  uint32_t window, received, receipted;
  int connected, created, accepted;
  channel in[64];
};

typedef struct { uint8_t b[2048]; size_t n; } amf;

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* Callers keep to short names and 256-byte addresses and keys, well inside b. */
static void raw(amf *a, const void *d, size_t n) {
  if (n > sizeof(a->b) - a->n) return;
  memcpy(a->b + a->n, d, n);
  a->n += n;
}
static void name(amf *a, const char *s) {
  size_t n = strlen(s);
  uint8_t len[2] = {(uint8_t)(n >> 8), (uint8_t)n};
  raw(a, len, 2);
  raw(a, s, n);
}
static void text(amf *a, const char *s) { raw(a, "\2", 1); name(a, s); }
static void null(amf *a) { raw(a, "\5", 1); }
static void number(amf *a, double v) {
  uint8_t b[9] = {0};
  uint64_t bits;
  memcpy(&bits, &v, 8);
  for (int i = 0; i < 8; i++) b[1 + i] = (uint8_t)(bits >> (56 - 8 * i));
  raw(a, b, 9);
}
static void command(amf *a, const char *what, double id) { a->n = 0; text(a, what); number(a, id); }

static int send_message(rtmp *r, int csid, int type, uint32_t stream, uint32_t ts,
                        const void *head, size_t head_len, const void *data, size_t len) {
  size_t total = head_len + len, chunks = total / r->chunk_out + 1, n = 0;
  int extended = ts >= 0xffffff;
  uint32_t short_ts = extended ? 0xffffff : ts;
  uint8_t *out = malloc(16 + total + chunks * 5);
  if (!out) return r->err = NET_IO;
  uint8_t h[12] = {(uint8_t)csid, (uint8_t)(short_ts >> 16), (uint8_t)(short_ts >> 8), (uint8_t)short_ts,
                   (uint8_t)(total >> 16), (uint8_t)(total >> 8), (uint8_t)total, (uint8_t)type,
                   (uint8_t)stream, (uint8_t)(stream >> 8), (uint8_t)(stream >> 16), (uint8_t)(stream >> 24)};
  memcpy(out, h, 12);
  n = 12;
  if (extended) { put32(out + n, ts); n += 4; }
  for (size_t i = 0; i < total;) {
    if (i && i % r->chunk_out == 0) {
      out[n++] = (uint8_t)(0xc0 | csid);
      if (extended) { put32(out + n, ts); n += 4; }
    }
    size_t part = r->chunk_out - i % r->chunk_out;
    const uint8_t *from = i < head_len ? (const uint8_t *)head + i : (const uint8_t *)data + (i - head_len);
    size_t left = i < head_len ? head_len - i : total - i;
    if (part > left) part = left;
    memcpy(out + n, from, part);
    n += part;
    i += part;
  }
  r->err = tls_write(r->net, out, n);
  free(out);
  return r->err;
}

static int send_amf(rtmp *r, int type, uint32_t stream, const amf *a) {
  return send_message(r, type == DATA ? 4 : 3, type, stream, 0, a->b, a->n, NULL, 0);
}

static int read_full(rtmp *r, void *buf, size_t len) {
  for (size_t got = 0; got < len;) {
    int n = tls_read(r->net, (uint8_t *)buf + got, len - got);
    if (n <= 0) return r->err = n ? n : NET_IO;
    got += (size_t)n;
    r->received += (uint32_t)n;
  }
  return 0;
}

/* The text stored under `field` in an AMF object. */
static void find_text(const uint8_t *d, size_t len, const char *field, char *out, size_t cap) {
  size_t n = strlen(field);
  *out = 0;
  for (size_t i = 0; i + n + 5 <= len; i++) {
    if (d[i] || d[i + 1] != n || memcmp(d + i + 2, field, n) || d[i + 2 + n] != 2) continue;
    size_t at = i + 5 + n, size = (size_t)d[at - 2] << 8 | d[at - 1];
    if (size > len - at || size >= cap) return;
    memcpy(out, d + at, size);
    out[size] = 0;
    return;
  }
}

static double read_number(const uint8_t *d) {
  uint64_t bits = (uint64_t)get32(d + 1) << 32 | get32(d + 5);
  double v;
  memcpy(&v, &bits, 8);
  return *d ? -1 : v;
}

static int on_command(rtmp *r, const uint8_t *d, size_t len) {
  size_t n = len > 3 ? (size_t)d[1] << 8 | d[2] : 0;
  if (!n || d[0] != 2 || n + 12 > len) return 0;
  const char *what = (const char *)d + 3;
  double id = read_number(d + 3 + n);
#define IS(s) (n == sizeof(s) - 1 && !memcmp(what, s, n))
  if (IS("_result") && id == 1) r->connected = 1;
  else if (IS("_result") && id == 4) {
    double stream = len >= n + 21 ? read_number(d + len - 9) : -1;
    if (!(stream >= 0 && stream < 4e9)) return r->err = RTMP_PROTOCOL;
    r->stream = (uint32_t)stream;
    r->created = 1;
  } else if (IS("_error") && (id == 1 || id == 4)) return r->err = RTMP_REFUSED;
  else if (IS("onStatus")) {
    char code[64], level[16];
    find_text(d, len, "code", code, sizeof(code));
    find_text(d, len, "level", level, sizeof(level));
    if (!strcmp(code, "NetStream.Publish.Start")) r->accepted = 1;
    else if (strcmp(level, "status")) return r->err = RTMP_REFUSED;
  }
#undef IS
  return 0;
}

/* Reads one chunk and acts on the message it completes. */
static int receive(rtmp *r) {
  uint8_t h[11], first, ext[4];
  if (read_full(r, &first, 1)) return r->err;
  int form = first >> 6, csid = first & 63;
  static const size_t sizes[] = {11, 7, 3, 0};
  if (csid < 2) return r->err = RTMP_PROTOCOL; /* thousands of channels: not a streaming server */
  channel *c = &r->in[csid];
  if (read_full(r, h, sizes[form])) return r->err;
  if (form < 3) c->extended = h[0] == 0xff && h[1] == 0xff && h[2] == 0xff;
  if (form < 2) {
    if (c->got) return r->err = RTMP_PROTOCOL;
    c->len = (uint32_t)h[3] << 16 | (uint32_t)h[4] << 8 | h[5];
    c->type = h[6];
  }
  if (c->len > MAX_MESSAGE) return r->err = RTMP_PROTOCOL;
  if (c->extended && read_full(r, ext, 4)) return r->err;
  if (!c->data && !(c->data = malloc(MAX_MESSAGE))) return r->err = NET_IO;
  uint32_t part = c->len - c->got < r->chunk_in ? c->len - c->got : r->chunk_in;
  if (read_full(r, c->data + c->got, part)) return r->err;
  c->got += part;

  if (r->window && r->received - r->receipted >= r->window) {
    uint8_t b[4];
    put32(b, r->receipted = r->received);
    if (send_message(r, 2, RECEIPT, 0, 0, b, 4, NULL, 0)) return r->err;
  }
  if (c->got < c->len) return 0;
  c->got = 0;
  if (c->type == SET_CHUNK && c->len >= 4) {
    r->chunk_in = get32(c->data) & 0x7fffffff;
    if (!r->chunk_in) return r->err = RTMP_PROTOCOL;
  } else if (c->type == WINDOW && c->len >= 4) r->window = get32(c->data);
  else if (c->type == CONTROL && c->len >= 6 && !c->data[0] && c->data[1] == 6) { /* ping */
    uint8_t b[6] = {0, 7};
    memcpy(b + 2, c->data + 2, 4);
    return send_message(r, 2, CONTROL, 0, 0, b, 6, NULL, 0);
  } else if (c->type == COMMAND) return on_command(r, c->data, c->len);
  return 0;
}

static int publish(rtmp *r, const rtmp_target *t, const char *app) {
  static const uint8_t hello[1 + 1536] = {3};
  uint8_t in[1536], b[4];
  amf a;
  if (tls_write(r->net, hello, sizeof(hello))) return r->err = NET_IO;
  if (read_full(r, in, 1)) return r->err;
  if (in[0] != 3) return r->err = RTMP_PROTOCOL;
  if (read_full(r, in, 1536) || (r->err = tls_write(r->net, in, 1536)) || read_full(r, in, 1536)) return r->err;

  put32(b, SEND_CHUNK);
  if (send_message(r, 2, SET_CHUNK, 0, 0, b, 4, NULL, 0)) return r->err;
  r->chunk_out = SEND_CHUNK;

  command(&a, "connect", 1);
  raw(&a, "\3", 1);
  name(&a, "app"); text(&a, app);
  name(&a, "type"); text(&a, "nonprivate");
  name(&a, "flashVer"); text(&a, "FMLE/3.0 (compatible; GoLive)");
  name(&a, "tcUrl"); text(&a, t->url);
  raw(&a, "\0\0\x09", 3);
  if (send_amf(r, COMMAND, 0, &a)) return r->err;
  while (!r->connected) if (receive(r)) return r->err;

  command(&a, "releaseStream", 2); null(&a); text(&a, t->key);
  if (send_amf(r, COMMAND, 0, &a)) return r->err;
  command(&a, "FCPublish", 3); null(&a); text(&a, t->key);
  if (send_amf(r, COMMAND, 0, &a)) return r->err;
  command(&a, "createStream", 4); null(&a);
  if (send_amf(r, COMMAND, 0, &a)) return r->err;
  while (!r->created) if (receive(r)) return r->err;

  command(&a, "publish", 5); null(&a); text(&a, t->key); text(&a, "live");
  if (send_amf(r, COMMAND, r->stream, &a)) return r->err;
  while (!r->accepted) if (receive(r)) return r->err;

  a.n = 0;
  text(&a, "@setDataFrame"); text(&a, "onMetaData");
  raw(&a, "\x08\0\0\0\x0b", 5);
  name(&a, "width"); number(&a, t->height * 16 / 9);
  name(&a, "height"); number(&a, t->height);
  name(&a, "framerate"); number(&a, 60);
  name(&a, "videocodecid"); number(&a, 7);
  name(&a, "videodatarate"); number(&a, t->kbps);
  name(&a, "audiocodecid"); number(&a, 10);
  name(&a, "audiodatarate"); number(&a, AUDIO_KBPS);
  name(&a, "audiosamplerate"); number(&a, 48000);
  name(&a, "audiosamplesize"); number(&a, 16);
  name(&a, "stereo"); raw(&a, "\1\1", 2);
  name(&a, "encoder"); text(&a, "GoLive");
  raw(&a, "\0\0\x09", 3);
  return send_amf(r, DATA, r->stream, &a);
}

rtmp *rtmp_open(const rtmp_target *t, const volatile int *stop, int *err) {
  char host[128];
  *err = RTMP_PROTOCOL;
  if (strncmp(t->url, "rtmps://", 8) || strlen(t->url) > 255 || strlen(t->key) > 255) return NULL;
  const char *start = t->url + 8;
  size_t host_len = strcspn(start, ":/");
  const char *slash = strchr(start, '/');
  if (!slash || !host_len || host_len >= sizeof(host)) return NULL;
  memcpy(host, start, host_len);
  host[host_len] = 0;
  rtmp *r = calloc(1, sizeof(*r));
  if (!r) { *err = NET_IO; return NULL; }
  r->chunk_in = r->chunk_out = 128;
  r->net = tls_connect(host, start[host_len] == ':' ? atoi(start + host_len + 1) : 443, TIMEOUT_MS, stop, err);
  if (r->net) *err = publish(r, t, slash + 1);
  if (!*err) return r;
  rtmp_close(r);
  return NULL;
}

int rtmp_send(rtmp *r, const link_header *h, const uint8_t *data, uint32_t ts) {
  uint8_t head[5] = {0};
  size_t head_len = 2;
  int video = h->type == LINK_VIDEO || h->type == LINK_VIDEO_CONFIG;
  if (r->err) return r->err;
  if (video) {
    /* 7 is H.264. A picture may be shown later than it is decoded. */
    uint32_t delay = h->type == LINK_VIDEO && h->pts_us > h->dts_us ? (uint32_t)((h->pts_us - h->dts_us) / 1000) : 0;
    head[0] = h->type == LINK_VIDEO && !h->keyframe ? 0x27 : 0x17;
    head[1] = h->type == LINK_VIDEO;
    head[2] = (uint8_t)(delay >> 16); head[3] = (uint8_t)(delay >> 8); head[4] = (uint8_t)delay;
    head_len = 5;
  } else {
    head[0] = 0xaf; /* AAC */
    head[1] = h->type == LINK_AUDIO;
  }
  if (send_message(r, video ? 6 : 4, video ? VIDEO : AUDIO, r->stream, ts, head, head_len, data, h->len)) return r->err;
  while (tls_readable(r->net)) if (receive(r)) return r->err;
  return 0;
}

void rtmp_close(rtmp *r) {
  if (!r) return;
  if (r->net && r->accepted && !r->err) { /* so the stream ends now rather than after a timeout */
    amf a;
    command(&a, "deleteStream", 6); null(&a); number(&a, r->stream);
    send_amf(r, COMMAND, 0, &a);
  }
  if (r->net) tls_close(r->net);
  for (int i = 0; i < 64; i++) free(r->in[i].data);
  free(r);
}
