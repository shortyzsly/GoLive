/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "uvc.h"
#include <stdlib.h>
#include <string.h>

static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }

#define FPS30 333333u

/* The interval nearest 30 pictures a second without going over. */
static uint32_t interval_of(const uint8_t *d) {
  uint32_t best = 0, count = d[25];
  if (!count) { /* a range: shortest, longest, step */
    if (d[0] < 38) return get32(d + 21);
    uint32_t low = get32(d + 26), high = get32(d + 30);
    return low > FPS30 ? low : high < FPS30 ? high : FPS30;
  }
  for (uint32_t i = 0; i < count && 26 + 4 * (i + 1) <= d[0]; i++) {
    uint32_t v = get32(d + 26 + 4 * i);
    if (!best || (best < FPS30 - 100 ? v > best : v >= FPS30 - 100 && v < best)) best = v;
  }
  return best ? best : get32(d + 21);
}

int uvc_parse(const uint8_t *config, size_t n, uvc_camera *cam) {
  int number = -1, setting = 0, kind = 0; /* kind: 1 control, 2 streaming */
  int format_kind = -1, endpoint = -1;
  uint8_t format = 0, pictures = 0; /* pictures: their endpoint, as others may carry stills */
  memset(cam, 0, sizeof(*cam));
  cam->control = cam->stream = 0xff;
  for (size_t at = 0; at + 2 <= n && config[at] >= 2 && at + config[at] <= n; at += config[at]) {
    const uint8_t *d = config + at;
    if (d[1] == 4 && d[0] >= 9) {
      number = d[2]; setting = d[3]; endpoint = -1;
      kind = d[5] == 14 && (d[6] == 1 || d[6] == 2) ? d[6] : 0;
      if (kind == 1 && cam->control == 0xff) cam->control = d[2];
      if (kind == 2 && cam->stream == 0xff) cam->stream = d[2];
    } else if (kind == 1 && number == cam->control && d[1] == 0x24 && d[0] >= 5 && d[2] == 1) {
      cam->version = (uint16_t)get16(d + 3);
    } else if (kind != 2 || number != cam->stream) {
      continue;
    } else if (d[1] == 0x24 && d[0] >= 4) {
      if (d[2] == 1 && d[0] >= 7) pictures = d[6];
      else if (d[2] == 6) { format_kind = UVC_MJPEG; format = d[3]; }
      else if (d[2] == 4 && d[0] >= 21) {
        format = d[3];
        format_kind = !memcmp(d + 5, "YUY2", 4) ? UVC_YUY2 : !memcmp(d + 5, "UYVY", 4) ? UVC_UYVY : !memcmp(d + 5, "NV12", 4) ? UVC_NV12 : -1;
      } else if (d[2] == 16) format_kind = -1; /* H.264 and others */
      else if ((d[2] == 5 || d[2] == 7) && d[0] >= 26 && format_kind >= 0 && (d[2] == 7) == (format_kind == UVC_MJPEG) &&
               cam->mode_count < (int)(sizeof(cam->modes) / sizeof(*cam->modes))) {
        uvc_mode m = {(uvc_kind)format_kind, format, d[3], (int)get16(d + 5), (int)get16(d + 7), interval_of(d)};
        if (m.width >= 16 && m.height >= 16 && m.width <= 8192 && m.height <= 8192 && !(m.width & 1) && !(m.height & 1))
          cam->modes[cam->mode_count++] = m;
      }
    } else if (d[1] == 5 && d[0] >= 7 && (d[2] & 0x80) && (!pictures || d[2] == pictures) && ((d[3] & 3) == 1 || (d[3] & 3) == 2) &&
               cam->setting_count < (int)(sizeof(cam->settings) / sizeof(*cam->settings))) {
      uint32_t size = get16(d + 4);
      endpoint = cam->setting_count;
      cam->settings[cam->setting_count++] = (uvc_setting){(uint8_t)setting, d[2], (d[3] & 3) == 2, (size & 0x7ff) * (1 + ((size >> 11) & 3))};
    } else if (d[1] == 0x30 && d[0] >= 6 && endpoint >= 0 && !cam->settings[endpoint].bulk) {
      if (get16(d + 4)) cam->settings[endpoint].packet = get16(d + 4); /* USB 3: bytes per interval */
      endpoint = -1;
    }
  }
  return cam->control == 0xff || !cam->mode_count || !cam->setting_count ? -1 : 0;
}

int uvc_microphone(const uint8_t *config, size_t n) {
  int version = 0;
  for (size_t at = 0; at + 2 <= n && config[at] >= 2 && at + config[at] <= n; at += config[at]) {
    const uint8_t *d = config + at;
    if (d[1] == 4 && d[0] >= 9) version = d[5] == 1 && d[6] == 2 ? (d[7] == 0x30 ? 3 : d[7] == 0x20 ? 2 : 1) : 0;
    /* sound coming in, not the feedback a speaker sends */
    else if (d[1] == 5 && d[0] >= 7 && version && (d[2] & 0x80) && (d[3] & 3) == 1 && (d[3] >> 4 & 3) != 1) return version;
  }
  return 0;
}

const uvc_mode *uvc_pick(const uvc_camera *cam, int fast) {
  const uvc_mode *best = NULL;
  int64_t least = 0;
  for (int i = 0; i < cam->mode_count; i++) {
    const uvc_mode *m = &cam->modes[i];
    int64_t area = (int64_t)m->width * m->height, cost = llabs(area - 960 * 540);
    if (m->width * 9 != m->height * 16) cost += 100000;
    if (m->kind != UVC_MJPEG) {
      int64_t rate = area * (m->kind == UVC_NV12 ? 3 : 4) / 2 * 10000000 / (m->interval ? m->interval : FPS30);
      cost += INT64_C(1) << 32;
      if (!fast && rate > 21000000) cost += (INT64_C(1) << 33) + area; /* more than USB 2 carries */
    }
    if (!best || cost < least) { best = m; least = cost; }
  }
  return best;
}

const uvc_setting *uvc_fit(const uvc_camera *cam, uint32_t payload) {
  const uvc_setting *best = NULL;
  for (int i = 0; i < cam->setting_count; i++) {
    const uvc_setting *s = &cam->settings[i];
    if (!s->packet) continue;
    if (s->bulk) return s;
    if (!best || (best->packet < payload ? s->packet > best->packet : s->packet >= payload && s->packet < best->packet)) best = s;
  }
  return best;
}

size_t uvc_probe_size(uint16_t version) { return version >= 0x0150 ? 48 : version >= 0x0110 ? 34 : 26; }
void uvc_probe_fill(uint8_t out[UVC_PROBE_MAX], const uvc_mode *m) {
  memset(out, 0, UVC_PROBE_MAX);
  out[0] = 1; /* keep the interval, adjust the rest */
  out[2] = m->format;
  out[3] = m->frame;
  put32(out + 4, m->interval);
}
uint32_t uvc_probe_payload(const uint8_t probe[UVC_PROBE_MAX]) { return get32(probe + 22); }

static void finish(uvc_joiner *j) {
  int good = !j->bad && j->len && (j->whole ? j->len == j->whole : j->len > 4 && j->data[0] == 0xff && j->data[1] == 0xd8);
  if (good) j->done(j->data, j->len);
  j->len = 0;
  j->bad = 0;
}

void uvc_join(uvc_joiner *j, const uint8_t *p, size_t n) {
  if (n < 2 || p[0] < 2 || p[0] > n) return;
  int id = p[1] & 1;
  if (j->id >= 0 && id != j->id) finish(j); /* the last picture had no end mark */
  if (j->id < 0) j->bad = 1;                /* joined part way through a picture */
  j->id = id;
  if (p[1] & 0x40) j->bad = 1;
  size_t body = n - p[0];
  if (body > j->cap - j->len) { j->bad = 1; body = 0; }
  memcpy(j->data + j->len, p + p[0], body);
  j->len += body;
  if (p[1] & 2) { finish(j); j->id = !id; } /* the next one flips */
}

/* The tables every MJPEG picture uses. Many webcams leave them out, which only video decoders accept. */
static const uint8_t TABLES[] = {
  0xff,0xc4,0x01,0xa2,
  0x00, 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0, 0,1,2,3,4,5,6,7,8,9,10,11,
  0x01, 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0, 0,1,2,3,4,5,6,7,8,9,10,11,
  0x10, 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d,
  0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,
  0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
  0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
  0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
  0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,
  0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
  0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,
  0x11, 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77,
  0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,
  0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
  0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,
  0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
  0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,
  0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
  0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa};
_Static_assert(sizeof(TABLES) == 0x1a2 + 2, "four Huffman tables");

static int has_tables(const uint8_t *d, size_t n) {
  for (size_t at = 2; at + 4 <= n && d[at] == 0xff && d[at + 1] != 0xda; at += 2 + (d[at + 2] << 8 | d[at + 3]))
    if (d[at + 1] == 0xc4) return 1;
  return 0;
}

static uint8_t clip(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

size_t uvc_browser_picture(const uvc_mode *m, const uint8_t *d, size_t n, uint8_t **out) {
  if (m->kind == UVC_MJPEG) {
    size_t extra = has_tables(d, n) ? 0 : sizeof(TABLES);
    if (n < 2 || !(*out = malloc(n + extra))) return 0;
    memcpy(*out, d, 2);
    memcpy(*out + 2, TABLES, extra);
    memcpy(*out + 2 + extra, d + 2, n - 2);
    return n + extra;
  }
  size_t w = (size_t)m->width, h = (size_t)m->height, need = m->kind == UVC_NV12 ? w * h * 3 / 2 : w * h * 2;
  if (n < need) return 0;
  size_t step = w > 640 ? 2 : 1, ow = w / step, oh = h / step, row = (ow * 3 + 3) & ~(size_t)3, total = 54 + row * oh;
  uint8_t *b = calloc(1, total);
  if (!b) return 0;
  b[0] = 'B'; b[1] = 'M';
  put32(b + 2, (uint32_t)total); put32(b + 10, 54); put32(b + 14, 40);
  put32(b + 18, (uint32_t)ow); put32(b + 22, (uint32_t)oh); b[26] = 1; b[28] = 24;
  for (size_t y = 0; y < oh; y++) {
    uint8_t *to = b + 54 + row * (oh - 1 - y);
    for (size_t x = 0; x < ow; x++, to += 3) {
      size_t sx = x * step, sy = y * step, pair = sx & ~(size_t)1;
      const uint8_t *line = d + sy * w * 2;
      int Y, U, V;
      if (m->kind == UVC_NV12) { const uint8_t *c = d + w * h + sy / 2 * w + pair; Y = d[sy * w + sx]; U = c[0]; V = c[1]; }
      else if (m->kind == UVC_YUY2) { Y = line[sx * 2]; U = line[pair * 2 + 1]; V = line[pair * 2 + 3]; }
      else { Y = line[sx * 2 + 1]; U = line[pair * 2]; V = line[pair * 2 + 2]; }
      Y = 298 * (Y - 16) + 128; U -= 128; V -= 128;
      to[0] = clip((Y + 516 * U) >> 8); to[1] = clip((Y - 100 * U - 208 * V) >> 8); to[2] = clip((Y + 409 * V) >> 8);
    }
  }
  *out = b;
  return total;
}
