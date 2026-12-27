/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test driver: `get URL`, `post URL BODY`, `publish URL KEY FILE.flv`. */
#include "../src/https.h"
#include "../src/rtmp.h"
#include "../src/tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int publish(const char *url, const char *key, const char *file) {
  int err = 0;
  rtmp_target t = {url, key, 1080, 6000};
  rtmp *r = rtmp_open(&t, NULL, &err);
  if (!r) return err;
  FILE *f = fopen(file, "rb");
  uint8_t tag[11], *body = malloc(1 << 24);
  fseek(f, 13, SEEK_SET);
  while (!err && fread(tag, 11, 1, f) == 1) {
    size_t len = (size_t)(tag[1] << 16 | tag[2] << 8 | tag[3]);
    uint32_t ts = (uint32_t)tag[7] << 24 | tag[4] << 16 | tag[5] << 8 | tag[6];
    if (fread(body, len, 1, f) != 1) break;
    fseek(f, 4, SEEK_CUR);
    int video = tag[0] == 9, skip = video ? 5 : 2;
    if ((!video && tag[0] != 8) || (video && body[1] == 2)) continue;
    link_header h = {.len = (uint32_t)(len - (size_t)skip), .keyframe = video && body[0] >> 4 == 1};
    h.type = body[1] ? (video ? LINK_VIDEO : LINK_AUDIO) : (video ? LINK_VIDEO_CONFIG : LINK_AUDIO_CONFIG);
    h.dts_us = ts * 1000ull;
    h.pts_us = h.dts_us + (video ? (uint64_t)(body[2] << 16 | body[3] << 8 | body[4]) * 1000 : 0);
    err = rtmp_send(r, &h, body + skip, ts);
  }
  fclose(f);
  free(body);
  rtmp_close(r);
  return err;
}

int main(int argc, char **argv) {
  if (argc == 5 && !strcmp(argv[1], "publish")) { printf("%d\n", publish(argv[2], argv[3], argv[4])); return 0; }
  static char reply[100000];
  https_call c = {.method = argc == 4 ? "POST" : "GET", .url = argv[2], .bearer = "tok", .client_id = "cid",
                  .type = argc == 4 ? "application/x-www-form-urlencoded" : NULL, .body = argc == 4 ? argv[3] : NULL};
  int status = https_request(&c, reply, sizeof(reply));
  printf("%d\n%s", status, reply);
}
