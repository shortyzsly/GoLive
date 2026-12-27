/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "picture.h"
#include "wire.h"
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_MAX_DIMENSIONS 8192
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#include "../third_party/stb/stb_image.h"
#pragma clang diagnostic pop

int picture_scale(const uint8_t *file, size_t n, uint8_t *rgba) {
  int w, h, kinds;
  if (n > 32u << 20) return -1;
  uint8_t *p = stbi_load_from_memory(file, (int)n, &w, &h, &kinds, 4);
  if (!p) return -1;
  /* The largest 16:9 part, from the middle */
  int cw = w, ch = w * FX_HEIGHT / FX_WIDTH;
  if (ch > h) { ch = h; cw = h * FX_WIDTH / FX_HEIGHT; }
  int ox = (w - cw) / 2, oy = (h - ch) / 2;
  for (int y = 0; y < FX_HEIGHT; y++) {
    int y0 = oy + y * ch / FX_HEIGHT, y1 = oy + (y + 1) * ch / FX_HEIGHT;
    if (y1 <= y0) y1 = y0 + 1;
    for (int x = 0; x < FX_WIDTH; x++, rgba += 4) {
      int x0 = ox + x * cw / FX_WIDTH, x1 = ox + (x + 1) * cw / FX_WIDTH;
      if (x1 <= x0) x1 = x0 + 1;
      uint32_t r = 0, g = 0, b = 0, count = (uint32_t)((x1 - x0) * (y1 - y0));
      for (int sy = y0; sy < y1; sy++)
        for (const uint8_t *s = p + 4 * ((size_t)sy * (size_t)w + (size_t)x0), *end = s + 4 * (x1 - x0); s < end; s += 4) { r += s[0]; g += s[1]; b += s[2]; }
      rgba[0] = (uint8_t)(r / count); rgba[1] = (uint8_t)(g / count); rgba[2] = (uint8_t)(b / count); rgba[3] = 255;
    }
  }
  stbi_image_free(p);
  return 0;
}

static uint32_t crc(const uint8_t *d, size_t n) {
  static uint32_t table[256];
  if (!table[1])
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
      table[i] = c;
    }
  uint32_t c = ~0u;
  while (n--) c = table[(c ^ *d++) & 255] ^ c >> 8;
  return ~c;
}
static uint8_t *put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (24 - 8 * i)); return p + 4; }
static uint8_t *chunk(uint8_t *p, const char *type, uint32_t n) { /* its data is already in place */
  put32(p, n);
  memcpy(p + 4, type, 4);
  return put32(p + 8 + n, crc(p + 4, n + 4));
}

size_t picture_png(const uint8_t *rgba, uint8_t out[PICTURE_PNG_ROOM]) {
  static uint8_t raw[FX_HEIGHT * (1 + FX_WIDTH * 4)];
  memcpy(out, "\x89PNG\r\n\x1a\n", 8);
  uint8_t *p = out + 8, *d = p + 8;
  d = put32(put32(d, FX_WIDTH), FX_HEIGHT);
  memcpy(d, "\x08\x06\0\0\0", 5);
  p = chunk(p, "IHDR", 13);
  uint32_t a = 1, b = 0;
  for (int y = 0; y < FX_HEIGHT; y++) memcpy(raw + y * (1 + FX_WIDTH * 4) + 1, rgba + y * FX_WIDTH * 4, FX_WIDTH * 4);
  for (size_t i = 0; i < sizeof(raw);) { /* 5552 bytes can't overflow */
    for (size_t end = i + 5552 < sizeof(raw) ? i + 5552 : sizeof(raw); i < end; i++) { a += raw[i]; b += a; }
    a %= 65521; b %= 65521;
  }
  d = p + 8;
  *d++ = 0x78; *d++ = 1;
  for (size_t at = 0; at < sizeof(raw);) {
    size_t n = sizeof(raw) - at < 65535 ? sizeof(raw) - at : 65535;
    *d++ = at + n == sizeof(raw);
    d[0] = (uint8_t)n; d[1] = (uint8_t)(n >> 8); d[2] = (uint8_t)~n; d[3] = (uint8_t)(~n >> 8);
    memcpy(d + 4, raw + at, n);
    d += 4 + n;
    at += n;
  }
  d = put32(d, b << 16 | a);
  p = chunk(p, "IDAT", (uint32_t)(d - p - 8));
  p = chunk(p, "IEND", 0);
  return (size_t)(p - out);
}
