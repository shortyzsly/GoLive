/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps5-web-stream, Copyright (C) 2026 heydemoura */
#include "flv.h"
#include <string.h>

static void w8(uint8_t **p, uint32_t v)  { *(*p)++ = v & 0xff; }
static void w16(uint8_t **p, uint32_t v) { w8(p, v >> 8); w8(p, v); }
static void w32(uint8_t **p, uint32_t v) { w8(p, v >> 24); w8(p, v >> 16); w8(p, v >> 8); w8(p, v); }

/* A three-byte start code expands by one byte per NAL, so inlen+16 is
 * not a valid general bound. Every output write is checked instead. */
static size_t start_code(const uint8_t *in, size_t len, size_t i) {
  if (len - i >= 3 && in[i] == 0 && in[i+1] == 0) {
    if (in[i+2] == 1) return 3;
    if (len - i >= 4 && in[i+2] == 0 && in[i+3] == 1) return 4;
  }
  return 0;
}

size_t
annexb_to_avcc(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap,
               const uint8_t **sps, size_t *sps_len,
               const uint8_t **pps, size_t *pps_len) {
  if (sps) *sps = NULL;
  if (pps) *pps = NULL;
  if (sps_len) *sps_len = 0;
  if (pps_len) *pps_len = 0;
  if (!in || !out) return 0;
  size_t i = 0, o = 0;
  while (i < inlen && !start_code(in, inlen, i)) {
    if (in[i] != 0) return 0; /* Annex-B permits leading zero bytes only. */
    i++;
  }
  while (i < inlen) {
    size_t sc = start_code(in, inlen, i);
    if (!sc) return 0;
    size_t begin = i + sc;
    i = begin;
    while (i < inlen && !start_code(in, inlen, i)) i++;
    size_t end = i;
    while (end > begin && in[end-1] == 0) end--;
    size_t n = end - begin;
    if (!n) continue;
    if ((in[begin] & 0x80) || n > UINT32_MAX ||
        outcap - o < 4 || n > outcap - o - 4) return 0;
    int type = in[begin] & 31;
    if (type == 7) {
      if (sps) *sps = in + begin;
      if (sps_len) *sps_len = n;
    } else if (type == 8) {
      if (pps) *pps = in + begin;
      if (pps_len) *pps_len = n;
    }
    uint8_t *p = out + o;
    w32(&p, (uint32_t)n);
    memcpy(p, in + begin, n);
    o += 4 + n;
  }
  return o;
}

size_t
avc_decoder_config(uint8_t *out, size_t outcap,
                   const uint8_t *sps, size_t sps_len,
                   const uint8_t *pps, size_t pps_len) {
  if (!out || !sps || !pps || sps_len < 4 || !pps_len ||
      sps_len > UINT16_MAX || pps_len > UINT16_MAX ||
      (sps[0] & 31) != 7 || (pps[0] & 31) != 8 ||
      outcap < 11 + sps_len + pps_len) return 0;
  uint8_t *p = out;
  w8(&p, 1);
  w8(&p, sps[1]); w8(&p, sps[2]); w8(&p, sps[3]);
  w8(&p, 0xff); w8(&p, 0xe1);
  w16(&p, (uint32_t)sps_len);
  memcpy(p, sps, sps_len); p += sps_len;
  w8(&p, 1);
  w16(&p, (uint32_t)pps_len);
  memcpy(p, pps, pps_len); p += pps_len;
  return (size_t)(p - out);
}
