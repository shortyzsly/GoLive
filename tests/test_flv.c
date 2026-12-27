/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/flv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  static const uint8_t in[] = {0,0,0,1, 0x67,0x64,0,0x2a,9,  0,0,1, 0x68,0xee,  0,0,0,1, 0x65,1,2,3};
  uint8_t out[64], cfg[64], other[64];
  const uint8_t *sps, *pps;
  size_t sl, pl;

  size_t n = annexb_to_avcc(in, sizeof(in), out, sizeof(out), &sps, &sl, &pps, &pl);
  static const uint8_t want[] = {0,0,0,5, 0x67,0x64,0,0x2a,9, 0,0,0,2, 0x68,0xee, 0,0,0,4, 0x65,1,2,3};
  assert(n == sizeof(want) && !memcmp(out, want, n));
  assert(sl == 5 && sps[0] == 0x67 && pl == 2 && pps[0] == 0x68);

  size_t c = avc_decoder_config(cfg, sizeof(cfg), sps, sl, pps, pl);
  assert(c == 11 + 5 + 2 && cfg[0] == 1 && cfg[1] == 0x64 && cfg[3] == 0x2a);
  static const uint8_t changed[] = {0x67,0x64,0,0x20,9};
  assert(avc_decoder_config(other, sizeof(other), changed, 5, pps, pl) == c && memcmp(cfg, other, c));

  assert(!annexb_to_avcc(in, sizeof(in), out, 10, NULL, NULL, NULL, NULL)); /* no room */
  assert(!annexb_to_avcc((const uint8_t *)"\5\6\7", 3, out, sizeof(out), NULL, NULL, NULL, NULL));
  assert(!annexb_to_avcc(in, 0, out, sizeof(out), NULL, NULL, NULL, NULL));
  assert(!avc_decoder_config(cfg, sizeof(cfg), sps, 3, pps, pl)); /* truncated */
  assert(!avc_decoder_config(cfg, 12, sps, sl, pps, pl));
  puts("flv: ok");
}
