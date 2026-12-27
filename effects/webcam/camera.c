/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "camera.h"
#include "usbd.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TRANSFERS 6
#define MAX_CONFIG 16384
#define LIMIT 1000 /* ms for a request */
#define QUIET 4000 /* ms without a picture before a reset */
#define MAX_RESETS 2
#define MAX_FAILED 60 /* transfers in a row */

static usb_api usb;
static int loaded;
static usb_handle *handle;
static int claimed_control, claimed_stream;
static uint8_t bulk_endpoint; /* 0 when the pictures come another way */
static atomic_int failed_in_a_row, gone;
static int resets;
static uvc_camera cam;
static usb_transfer *transfers[TRANSFERS];
static atomic_int in_flight, stopping;
static pthread_t events_thread;
static int events_running, stuck; /* stuck: the PS5 never gave a transfer back */
static uvc_joiner joiner = {.id = -1};

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* for the two below */
static camera_status now;
static struct { uint8_t *data; size_t len, cap; } newest;
static int64_t last_picture; /* or when the camera was started */

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void say(const char *format, ...) {
  va_list v;
  va_start(v, format);
  pthread_mutex_lock(&mutex);
  vsnprintf(now.message, sizeof(now.message), format, v);
  pthread_mutex_unlock(&mutex);
  va_end(v);
}

void camera_get(camera_status *out) {
  pthread_mutex_lock(&mutex);
  *out = now;
  pthread_mutex_unlock(&mutex);
}

size_t camera_picture(uint8_t **out) {
  pthread_mutex_lock(&mutex);
  size_t n = newest.len ? uvc_browser_picture(&now.mode, newest.data, newest.len, out) : 0;
  pthread_mutex_unlock(&mutex);
  return n;
}

/* Runs on the events thread, like everything the USB library calls back. */
static void keep(const uint8_t *data, size_t n) {
  pthread_mutex_lock(&mutex);
  if (n <= newest.cap) { memcpy(newest.data, data, n); newest.len = n; now.pictures++; last_picture = now_ms(); }
  pthread_mutex_unlock(&mutex);
}

static void arrived(usb_transfer *t) {
  uint32_t good = 0, empty = 0, bad = 0;
  if (t->status == USB_DONE && t->type == USB_ISO) {
    uint8_t *at = t->buffer;
    for (int i = 0; i < t->packet_count; at += t->packets[i++].length) {
      usb_packet *p = &t->packets[i];
      if (p->status || p->actual > p->length) bad++;
      else if (!p->actual) empty++;
      else { good++; uvc_join(&joiner, at, p->actual); }
    }
  } else if (t->status == USB_DONE) {
    if (t->actual > 0 && t->actual <= t->length) { good++; uvc_join(&joiner, t->buffer, (size_t)t->actual); }
  } else bad++;
  int failed = t->status != USB_DONE && t->status != USB_CANCELLED;
  failed_in_a_row = failed ? failed_in_a_row + 1 : 0;
  pthread_mutex_lock(&mutex);
  if (failed) now.failure = t->status;
  now.packets += good; now.empty += empty; now.errors += bad;
  pthread_mutex_unlock(&mutex);
  if (t->status == USB_GONE) { gone = 1; say("The webcam was unplugged."); }
  if (stopping || failed_in_a_row >= MAX_FAILED || t->status == USB_CANCELLED || t->status == USB_GONE || usb.submit(t)) in_flight--;
}

static void *run_events(void *arg) {
  (void)arg;
  for (int after = 0; !stopping || (in_flight && after < 30); after += stopping) {
    struct timeval wait = {.tv_usec = 100000};
    if (usb.events(&wait) < 0) usleep(10000);
  }
  return NULL;
}

static void read_name(usb_handle *h, const uint8_t device[18], char out[96]) {
  uint8_t s[255];
  size_t n = 0;
  for (int which = 14; which <= 15; which++) { /* maker, then product */
    if (!device[which]) continue;
    int got = usb.control(h, 0x80, 6, (uint16_t)(0x300 | device[which]), 0x409, s, sizeof(s), LIMIT);
    if (got < 4 || s[1] != 3) continue;
    if (n && n < 94) out[n++] = ' ';
    for (int i = 2; i + 1 < got && i + 1 < s[0] && n < 94; i += 2) out[n++] = !s[i + 1] && s[i] >= 32 && s[i] < 127 ? (char)s[i] : '?';
  }
  out[n] = 0;
  if (!n) snprintf(out, 96, "USB device %02x%02x:%02x%02x", device[9], device[8], device[11], device[10]);
}

/* Stopping resets how the camera counts packets. The PS5's side must start again
 * too, or every later transfer fails until the camera is replugged. */
static void reset_channel(void) {
  usb.setting(handle, cam.stream, 0);
  if (bulk_endpoint && usb.clear) usb.clear(handle, bulk_endpoint);
}

static int take(int number) {
  if (usb.driver_active(handle, number) == 1) usb.driver_detach(handle, number);
  return usb.claim(handle, number);
}

/* The camera agrees to a mode, then says how much it sends at a time. */
static int agree(const uvc_mode *mode, uint32_t *payload) {
  uint8_t probe[UVC_PROBE_MAX];
  int size = (int)uvc_probe_size(cam.version), r;
  uvc_probe_fill(probe, mode);
  if ((r = usb.control(handle, 0x21, 1, 0x100, cam.stream, probe, size, LIMIT)) < 0) return r;
  if ((r = usb.control(handle, 0xa1, 0x81, 0x100, cam.stream, probe, size, LIMIT)) < 26) return r < 0 ? r : -1;
  if (probe[2] != mode->format || probe[3] != mode->frame) return -1;
  *payload = uvc_probe_payload(probe);
  r = usb.control(handle, 0x21, 1, 0x200, cam.stream, probe, size, LIMIT);
  return r < 0 ? r : 0;
}

/* How many were sent. Fewer packets are tried when the console can't take many. */
static int submit_all(const uvc_setting *s, uint32_t payload, int *error) {
  for (int packets = s->bulk ? 1 : s->packet > 4096 ? 16 : 32; packets >= 1; packets /= 2) {
    size_t each = s->bulk ? payload : s->packet, size = each * (size_t)packets;
    int sent = 0;
    for (int i = 0; i < TRANSFERS; i++) {
      usb_transfer *t = usb.alloc(s->bulk ? 0 : packets);
      uint8_t *buffer = malloc(size);
      if (!t || !buffer) { *error = -11; free(buffer); break; }
      t->handle = handle; t->flags = 0; t->endpoint = s->endpoint; t->type = s->bulk ? USB_BULK : USB_ISO;
      t->timeout = 0; t->length = (int)size; t->callback = arrived; t->user = NULL; t->buffer = buffer;
      t->packet_count = s->bulk ? 0 : packets;
      for (int p = 0; p < t->packet_count; p++) t->packets[p] = (usb_packet){.length = (uint32_t)each};
      in_flight++;
      if ((*error = usb.submit(t))) { in_flight--; free(buffer); break; } /* the small transfer record is left behind */
      transfers[sent++] = t;
    }
    if (sent) return sent;
  }
  return 0;
}

static void start(int fast) {
  const uvc_mode *mode = uvc_pick(&cam, fast);
  uint32_t payload = 0;
  int r;
  claimed_control = !(r = take(cam.control));
  claimed_stream = claimed_control && !(r = take(cam.stream));
  if (!claimed_stream) { say("The PS5 wouldn't hand over the webcam (step claim, error 0x%x).", (unsigned)r); return; }
  const uvc_setting *any = uvc_fit(&cam, 0);
  bulk_endpoint = any && any->bulk ? any->endpoint : 0;
  reset_channel();
  if ((r = agree(mode, &payload)) < 0) { say("The webcam refused the picture size (step agree, error 0x%x).", (unsigned)r); return; }
  const uvc_setting *s = uvc_fit(&cam, payload);
  if (!s || payload > 16u << 20) { say("The webcam asked for something unusual (step fit, %u).", payload); return; }
  if (s->bulk && !payload) payload = 65536;
  if (s->setting && (r = usb.setting(handle, cam.stream, s->setting))) { say("The PS5 couldn't open the picture channel (step setting, error 0x%x).", (unsigned)r); return; }

  size_t area = (size_t)mode->width * (size_t)mode->height, whole = mode->kind == UVC_MJPEG ? 0 : mode->kind == UVC_NV12 ? area * 3 / 2 : area * 2;
  size_t cap = area * 2 + 65536;
  joiner = (uvc_joiner){.kind = mode->kind, .whole = whole, .data = malloc(cap), .cap = cap, .id = -1, .done = keep};
  newest.data = malloc(cap);
  if (!joiner.data || !newest.data) { say("There isn't enough memory."); return; }
  pthread_mutex_lock(&mutex);
  newest.cap = cap;
  now.mode = *mode;
  now.bulk = s->bulk;
  now.resets = resets;
  last_picture = now_ms();
  pthread_mutex_unlock(&mutex);
  if (!submit_all(s, payload, &r)) { say("The PS5 refused the video transfer (step submit, error 0x%x).", (unsigned)r); return; }
  if (pthread_create(&events_thread, NULL, run_events, NULL)) { say("The webcam reader couldn't start."); return; }
  events_running = 1;
  pthread_mutex_lock(&mutex);
  now.running = 1;
  snprintf(now.message, sizeof(now.message), "The webcam is connected. Waiting for its picture.");
  pthread_mutex_unlock(&mutex);
}

/* `again` also resets the whole camera, as replugging it would. */
static void stop(int again) {
  stopping = 1;
  for (int i = 0; i < TRANSFERS; i++) if (transfers[i]) usb.cancel(transfers[i]);
  if (events_running) pthread_join(events_thread, NULL);
  events_running = 0;
  if (handle && claimed_stream) {
    reset_channel();
    if ((again || in_flight) && usb.reset) usb.reset(handle);
    for (int i = 0; i < 20 && in_flight; i++) { /* a reset gives back what cancelling didn't */
      struct timeval wait = {.tv_usec = 100000};
      if (usb.events(&wait) < 0) usleep(10000);
    }
  }
  stuck = in_flight != 0;
  if (handle) {
    if (claimed_stream) usb.release(handle, cam.stream);
    if (claimed_control) usb.release(handle, cam.control);
    claimed_control = claimed_stream = 0;
    usb.close(handle);
  }
  handle = NULL;
  memset(transfers, 0, sizeof(transfers));
  if (stuck) return; /* its memory may still be written to */
  pthread_mutex_lock(&mutex);
  free(joiner.data); free(newest.data);
  joiner.data = NULL;
  memset(&newest, 0, sizeof(newest));
  memset(&now, 0, sizeof(now));
  pthread_mutex_unlock(&mutex);
  stopping = failed_in_a_row = gone = 0;
}

void camera_stop(void) { stop(0); }

static void scan(void) {
  static uint8_t config[MAX_CONFIG];
  usb_device **list = NULL;
  const char *missing;
  int r, fast = 0;
  if (stuck) return;
  if (handle) camera_stop();
  if (stuck) { say("The PS5 is still busy with the webcam. Unplug it, then send this file again."); return; }
  if (!loaded) {
    if ((missing = usbd_load(&usb))) { say("The PS5's USB library isn't available (%s).", missing); return; }
    if ((r = usb.init())) { say("The PS5's USB library didn't start (error 0x%x).", (unsigned)r); return; }
    loaded = 1;
  }
  pthread_mutex_lock(&mutex);
  memset(&now, 0, sizeof(now));
  pthread_mutex_unlock(&mutex);
  int count = usb.list(&list);
  if (count < 0 || !list) { say("The PS5 wouldn't list its USB devices (error 0x%x).", (unsigned)count); return; }
  for (int i = 0; i < count && list[i]; i++) {
    uint8_t device[18] = {0};
    camera_device found = {.camera = 0};
    usb_handle *h = NULL;
    uvc_camera c;
    if (usb.describe(list[i], device) || device[4] == 9 || usb.open(list[i], &h) || !h) continue; /* 9: a hub */
    int n = usb.control(h, 0x80, 6, 0x200, 0, config, 9, LIMIT);
    int total = n >= 4 ? config[2] | config[3] << 8 : 0;
    if (total > 9 && total <= MAX_CONFIG) n = usb.control(h, 0x80, 6, 0x200, 0, config, total, LIMIT);
    if (n > 9) {
      found.microphone = uvc_microphone(config, (size_t)n);
      found.camera = !uvc_parse(config, (size_t)n, &c);
    }
    if (found.camera || found.microphone) {
      read_name(h, device, found.name);
      pthread_mutex_lock(&mutex);
      if (now.device_count < 16) now.devices[now.device_count++] = found;
      pthread_mutex_unlock(&mutex);
    }
    if (found.camera && !handle) { handle = h; cam = c; fast = usb.speed(list[i]) >= 4; }
    else usb.close(h);
  }
  usb.free_list(list, 1);
  if (handle) start(fast);
  else say("No webcam was found. Plug it straight into the PS5.");
}

void camera_scan(void) {
  resets = 0;
  scan();
}

void camera_look(void) {
  pthread_mutex_lock(&mutex);
  int fine = now.pictures && now_ms() - last_picture < 1500;
  pthread_mutex_unlock(&mutex);
  if (!fine) camera_scan();
}

void camera_check(void) {
  pthread_mutex_lock(&mutex);
  int quiet = now.running && now_ms() - last_picture > QUIET, seen = now.pictures > 30;
  pthread_mutex_unlock(&mutex);
  if (seen && !quiet) resets = 0; /* it works, so a later fault gets its own tries */
  if (!handle || !events_running || stuck || gone || (!quiet && failed_in_a_row < MAX_FAILED)) return;
  if (resets >= MAX_RESETS || !usb.reset) { say("The webcam stopped sending its picture. Unplug it and plug it in again."); return; }
  resets++;
  stop(1);
  usleep(1500000); /* it starts up again */
  scan();
}
