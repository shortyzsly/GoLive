/* SPDX-License-Identifier: GPL-3.0-or-later
 * A pretend USB library with a hub, a microphone mixer and a webcam.
 * FAKE is a list of words: none, uncompressed, bulk, old (UVC 1.0), usb3,
 * deaf (only a device reset helps), dead (nothing helps), busy, refuse, few (packets), errors, silent, noend, unplug, garbage. */
#include "usbd.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct usb_device { int id; };
struct usb_handle { int id; };
static struct usb_device devices[] = {{0}, {1}, {2}};
static struct usb_handle handles[] = {{0}, {1}, {2}};
static uint8_t probe[48], frame[4 << 20], config[4096];
static size_t frame_len, at;
static int config_len, open_count, claimed, setting, id, sent, streaming_logged, detached;
static usb_transfer *queue[32];
static int queued;
/* A bulk channel numbers its packets, and the camera and the PS5 must agree. */
static int camera_count, host_count, resets;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int is(const char *word) { const char *f = getenv("FAKE"); return f && strstr(f, word) != NULL; }
static void add(const void *d, int n) { memcpy(config + config_len, d, (size_t)n); config_len += n; }
#define D(...) do { const uint8_t d_[] = {__VA_ARGS__}; assert(d_[0] == sizeof(d_)); add(d_, sizeof(d_)); } while (0)
#define L16(v) (uint8_t)(v), (uint8_t)((v) >> 8)
#define L32(v) L16(v), L16((v) >> 16)

static void frame_type(int uncompressed, int index, int w, int h) {
  D(34, 0x24, uncompressed ? 5 : 7, (uint8_t)index, 0, L16(w), L16(h), L32(1), L32(1), L32(w * h * 2), L32(166666), 2, L32(166666), L32(333333));
}
static void build(int device) {
  config_len = 0;
  D(9, 2, 0, 0, 4, 1, 0, 0x80, 250);
  if (device == 1) { /* a mixer: feedback on the speaker side is not a microphone */
    D(9, 4, 0, 0, 0, 1, 1, 0, 0);
    D(9, 4, 1, 1, 2, 1, 2, 0, 0); D(9, 5, 0x01, 5, L16(200), 1, 0, 0); D(9, 5, 0x81, 0x11, L16(4), 1, 0, 0);
    D(9, 4, 2, 0, 0, 1, 2, 0, 0); D(9, 4, 2, 1, 1, 1, 2, 0, 0); D(9, 5, 0x82, 5, L16(200), 1, 0, 0);
  } else if (is("garbage")) {
    D(9, 4, 0, 0, 0, 14, 1, 0, 0); D(9, 4, 1, 0, 1, 14, 2, 0, 0);
    for (int i = 0; i < 900; i++) config[config_len++] = (uint8_t)(i * 7 + 3);
  } else {
    D(8, 11, 0, 2, 14, 3, 0, 0);
    D(9, 4, 0, 0, 1, 14, 1, 0, 0);
    D(13, 0x24, 1, L16(is("old") ? 0x100 : is("usb3") ? 0x150 : 0x110), L16(13), L32(48000000), 1, 1);
    D(7, 5, 0x83, 3, L16(16), 8);
    D(9, 4, 1, 0, is("bulk") ? 1 : 0, 14, 2, 0, 0);
    D(14, 0x24, 1, 1, L16(200), 0x81, 0, 3, 0, 0, 0, 1, 0);
    if (!is("uncompressed")) {
      D(11, 0x24, 6, 1, 3, 1, 1, 0, 0, 0, 0);
      frame_type(0, 1, 1920, 1080); frame_type(0, 2, 960, 540); frame_type(0, 3, 640, 480);
    }
    D(27, 0x24, 4, 2, 2, 'Y', 'U', 'Y', '2', 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71, 16, 1, 0, 0, 0, 0);
    frame_type(1, 1, 960, 540); frame_type(1, 2, 640, 360);
    if (is("bulk")) { D(7, 5, 0x81, 2, L16(512), 0); }
    else {
      D(9, 4, 1, 1, 2, 14, 2, 0, 0); D(7, 5, 0x84, 2, L16(512), 0); D(7, 5, 0x81, 5, L16(256), 1); /* 0x84: stills */
      D(9, 4, 1, 2, 1, 14, 2, 0, 0); D(7, 5, 0x81, 5, L16(0x1400), 1); /* 3 x 1024 */
      if (is("usb3")) D(6, 0x30, 15, 0, L16(16384));
    }
  }
  config[2] = (uint8_t)config_len; config[3] = (uint8_t)(config_len >> 8);
}

static int f_init(void) { FILE *f = fopen(getenv("FAKE_FRAME") ? getenv("FAKE_FRAME") : "/dev/null", "r"); frame_len = fread(frame, 1, sizeof(frame), f); fclose(f); return 0; }
static int f_list(usb_device ***out) {
  static usb_device *all[4];
  all[0] = &devices[0]; all[1] = &devices[1]; all[2] = is("none") ? NULL : &devices[2]; all[3] = NULL;
  *out = all;
  return is("none") ? 2 : 3;
}
static void f_free(usb_device **l, int unref) { (void)l; assert(unref == 1); }
static int f_describe(usb_device *d, uint8_t out[18]) {
  const uint8_t v[18] = {18, 1, 0, 2, d->id ? 0xef : 9, 2, 1, 64, 0x34, 0x12, (uint8_t)d->id, 0, 0, 1, d->id == 2 ? 1 : 0, 2, 3, 1};
  memcpy(out, v, 18);
  return 0;
}
static int f_speed(usb_device *d) { (void)d; return is("usb3") ? 4 : 3; }
static int f_open(usb_device *d, usb_handle **h) { assert(d->id); open_count++; *h = &handles[d->id]; return 0; }
static void f_close(usb_handle *h) { (void)h; open_count--; }
static int f_active(usb_handle *h, int n) { (void)h; (void)n; return 1; }
static int f_detach(usb_handle *h, int n) { assert(h->id == 2 && n < 2); detached++; return 0; }
static int f_claim(usb_handle *h, int n) { assert(h->id == 2 && detached); if (is("busy")) return (int)0x80240006; claimed |= 1 << n; return 0; }
static int f_release(usb_handle *h, int n) { (void)h; claimed &= ~(1 << n); return 0; }
static int f_setting(usb_handle *h, int n, int s) { assert(h->id == 2 && n == 1 && claimed == 3); setting = s; camera_count = 0; printf("setting %d\n", s); fflush(stdout); return 0; }

static int text(const char *s, uint8_t *out, int cap) {
  int n = 2 + 2 * (int)strlen(s);
  uint8_t b[255] = {(uint8_t)n, 3};
  for (int i = 0; s[i]; i++) b[2 + 2 * i] = (uint8_t)s[i];
  n = n < cap ? n : cap;
  memcpy(out, b, (size_t)n);
  return n;
}
static int f_control(usb_handle *h, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *data, int n, uint32_t timeout) {
  assert(timeout);
  if (type == 0x80 && request == 6 && value == 0x200) { build(h->id); int m = config_len < n ? config_len : n; memcpy(data, config, (size_t)m); return m; }
  if (type == 0x80 && request == 6) {
    assert((value & 0xff) != 3); /* the serial number is never asked for */
    return text(value == 0x301 ? "Pretend" : h->id == 1 ? "Mixer" : "Webcam <1>", data, n);
  }
  assert(h->id == 2 && index == 1 && n == (is("old") ? 26 : is("usb3") ? 48 : 34));
  if (type == 0x21 && request == 1 && value == 0x100) { memcpy(probe, data, (size_t)n); return n; }
  if (type == 0xa1 && request == 0x81) {
    uint32_t payload = is("bulk") ? 20000 : is("usb3") ? 15000 : 3000;
    if (is("refuse")) return (int)0x80240009;
    for (int i = 0; i < 4; i++) probe[22 + i] = (uint8_t)(payload >> 8 * i);
    memcpy(data, probe, (size_t)n);
    return n;
  }
  assert(type == 0x21 && request == 1 && value == 0x200);
  printf("commit format %d frame %d interval %d\n", data[2], data[3], data[4] | data[5] << 8 | data[6] << 16); fflush(stdout);
  return n;
}
static usb_transfer *f_alloc(int packets) { return calloc(1, sizeof(usb_transfer) + (size_t)packets * sizeof(usb_packet)); }
static int f_submit(usb_transfer *t) {
  assert(t->endpoint == 0x81 && (is("bulk") ? t->type == USB_BULK && setting == 0 : t->type == USB_ISO && setting == 2));
  if (is("few") && t->packet_count > 8) return (int)0x8024000b;
  if (!streaming_logged++) { printf("transfer %d x %d\n", t->packet_count, t->packet_count ? (int)t->packets[0].length : t->length); fflush(stdout); }
  pthread_mutex_lock(&lock);
  assert(queued < 32);
  t->actual = 0;
  queue[queued++] = t;
  pthread_mutex_unlock(&lock);
  return 0;
}
static int f_clear(usb_handle *h, uint8_t endpoint) {
  assert(h->id == 2 && claimed == 3 && endpoint == 0x81 && is("bulk"));
  camera_count = host_count = 0;
  return 0;
}
static int f_reset(usb_handle *h) { assert(h->id == 2 && claimed == 3); resets++; camera_count = host_count = 0; return 0; }
static int f_cancel(usb_transfer *t) { t->flags |= 0x80; return 0; }

/* One payload, with the headers a camera sends. */
static uint32_t payload(uint8_t *to, uint32_t cap) {
  if (is("silent")) return 0;
  size_t n = frame_len - at < cap - 12 ? frame_len - at : cap - 12;
  int end = at + n == frame_len;
  to[0] = 12; to[1] = (uint8_t)(0x80 | id | (end && !is("noend") ? 2 : 0));
  memset(to + 2, 0, 10);
  memcpy(to + 12, frame + at, n);
  at += n;
  if (end) { at = 0; id ^= 1; }
  return (uint32_t)n + 12;
}
static int f_events(struct timeval *wait) {
  assert(wait->tv_sec == 0 && wait->tv_usec == 100000);
  usleep(2000);
  pthread_mutex_lock(&lock);
  usb_transfer *t = queued ? queue[0] : NULL;
  if (t) memmove(queue, queue + 1, (size_t)--queued * sizeof(*queue));
  pthread_mutex_unlock(&lock);
  if (!t) return 0;
  sent++;
  t->status = t->flags & 0x80 ? USB_CANCELLED : is("unplug") && sent > 200 ? USB_GONE : USB_DONE;
  if (t->status == USB_DONE && t->type == USB_BULK) {
    if (camera_count != host_count) t->status = USB_FAILED;
    else camera_count = host_count = camera_count + 1;
  }
  if (t->status == USB_DONE && (is("dead") || (is("deaf") && !resets))) t->status = USB_STALLED;
  if (t->status == USB_DONE && t->type == USB_BULK) t->actual = (int)payload(t->buffer, (uint32_t)t->length);
  else if (t->status == USB_DONE)
    for (int i = 0; i < t->packet_count; i++) {
      usb_packet *p = &t->packets[i];
      p->status = is("errors") && (sent * 31 + i) % 97 == 0;
      p->actual = i % 5 == 4 ? 0 : payload(t->buffer + (size_t)i * p->length, p->length);
    }
  t->callback(t);
  return 0;
}

const char *usbd_load(usb_api *u) {
  *u = (usb_api){f_init, f_list, f_free, f_describe, f_speed, f_open, f_close, f_active, f_detach, f_claim, f_release, f_setting, f_control, f_alloc, f_submit, f_cancel, f_events, f_clear, f_reset};
  return NULL;
}
__attribute__((destructor)) static void leftovers(void) { printf("left open %d claimed %d setting %d waiting %d resets %d\n", open_count, claimed, setting, queued, resets); }
