/* SPDX-License-Identifier: GPL-3.0-or-later
 * Capture process: sends encoded picture and sound to the main process.
 *
 * The system can leave capture stuck for the rest of a process after a game
 * starts or exits, while a new process works at once. So this is a separate
 * program that asks to be replaced instead of trying to recover. */
#include "audio.h"
#include "avcap.h"
#include "flv.h"
#include "layout.h"
#include "link.h"
#include "log.h"
#include "mic.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef RETRY_MS
#define RETRY_MS 2000
#endif
#define OPEN_TRIES 15              /* for a process that never captured */
#ifndef SILENT_MS
#define SILENT_MS 10000            /* without a picture, or without sound */
#endif
#ifndef HANG_S
#define HANG_S 15                  /* stuck inside the system */
#endif
#define OPEN_HANG_S (HANG_S * 5)   /* opening can wait 15 s, four times */
#define REFUSED_MS 45000
#define MUTE_TRIES 3               /* restarts for missing sound before going on without it */
#define AUDIO_BITRATE 160000
#define VIDEO_BUF (2u * 1024 * 1024)
#define EXIT_RESTART 3

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* The main process only speaks again to stop us, so anything readable is the end. */
static int told_to_stop(int fd, int wait_ms) {
  struct pollfd p = {.fd = fd, .events = POLLIN};
  return poll(&p, 1, wait_ms) != 0;
}

static int send_data(int fd, uint8_t type, const void *data, size_t len) {
  link_header h = {.type = type, .len = (uint32_t)len};
  return link_send(fd, &h, data);
}

/* Returns 1 when told to stop, 0 when capture failed. `mute` counts the
 * streams in a row that ended for lack of sound. */
static int stream(int fd, uint8_t *raw, uint8_t *packed, int *pictures, int *mute) {
  audio_capture *sound = audio_capture_open(avcap_resource_id());
  audio_encoder *encoder = audio_encoder_open(AUDIO_BITRATE);
  int stop = 0;
  uint8_t asc[2], config[600], last[600];
  size_t last_len = 0;
  if (!sound || !encoder) goto done;
  if (send_data(fd, LINK_AUDIO_CONFIG, asc, audio_encoder_config(asc))) { stop = 1; goto done; }

  for (uint64_t seen = now_ms(), heard = seen; now_ms() - seen < SILENT_MS;) {
    alarm(HANG_S);
    if (*mute < MUTE_TRIES && now_ms() - heard >= SILENT_MS) {
      LOG("capture: no sound");
      ++*mute;
      break;
    }
    int busy = 0;
    avcap_frame f;
    int r = avcap_read_video(raw, VIDEO_BUF, &f);
    if (r < 0) goto done;
    if (r > 0) {
      const uint8_t *sps, *pps;
      size_t sps_len, pps_len;
      size_t n = annexb_to_avcc(raw, f.len, packed, VIDEO_BUF * 2, &sps, &sps_len, &pps, &pps_len);
      if (!n) { LOG("capture: unreadable picture"); goto done; }
      if (sps && pps) {
        size_t c = avc_decoder_config(config, sizeof(config), sps, sps_len, pps, pps_len);
        if (c && (c != last_len || memcmp(config, last, c))) {
          if (send_data(fd, LINK_VIDEO_CONFIG, config, c)) { stop = 1; goto done; }
          memcpy(last, config, c);
          last_len = c;
        }
      }
      link_header h = {.type = LINK_VIDEO, .keyframe = (uint8_t)f.keyframe, .len = (uint32_t)n,
                       .pts_us = f.pts_us, .dts_us = f.dts_us};
      if (last_len && link_send(fd, &h, packed)) { stop = 1; goto done; }
      if (last_len) ++*pictures;
      seen = now_ms();
      busy = 1;
    }
    /* A few blocks at a time, so sound cannot hold up the picture. */
    for (int i = 0; i < 4; i++) {
      float pcm[AUDIO_PCM_FLOATS];
      uint64_t pts;
      audio_packet p;
      r = audio_capture_read(sound, pcm, &pts);
      if (r < 0) goto done;
      if (!r) break;
      heard = now_ms();
      *mute = 0;
      busy = 1;
      mic_mix(pcm, AUDIO_FRAME_SAMPLES);
      r = audio_encoder_encode(encoder, pcm, pts, &p);
      if (r < 0) goto done;
      if (!r) continue;
      link_header h = {.type = LINK_AUDIO, .len = (uint32_t)p.len, .pts_us = p.pts_us, .dts_us = p.pts_us};
      if (link_send(fd, &h, p.data)) { stop = 1; goto done; }
    }
    if (told_to_stop(fd, busy ? 0 : 2)) { stop = 1; break; }
  }
done:
  alarm(OPEN_HANG_S);
  audio_encoder_close(encoder);
  audio_capture_close(sound);
  return stop;
}

static int capture_run(int fd) {
  link_header h;
  link_start start;
  if (link_recv(fd, &h, (uint8_t *)&start, sizeof(start)) != 1 || h.type != LINK_START ||
      h.len != sizeof(start)) return 1;
  const capture_layout *layout = layout_current();
  if (!layout) {
    send_data(fd, LINK_ERROR, LINK_FAIL_UNSUPPORTED, strlen(LINK_FAIL_UNSUPPORTED));
    return 2;
  }
  avcap_config cfg = {.width = start.height == 720 ? 1280 : 1920, .height = start.height == 720 ? 720 : 1080,
                      .fps = 60, .bitrate = (int)start.kbps};
  uint8_t *raw = malloc(VIDEO_BUF), *packed = malloc(VIDEO_BUF * 2);
  int result = 1, worked = 0, failures = 0, ready = 0, mute = 0;
  uint64_t began = now_ms();
  while (raw && packed) {
    /* A stuck process would keep the capture its replacement needs, and
     * nobody else can end it: the default action of SIGALRM does. */
    alarm(OPEN_HANG_S);
    int pictures = 0;
    int r = ready ? 0 : avcap_load();
    if (!r && !ready) r = avcap_init();
    if (!r) { ready = 1; r = avcap_open(&cfg, layout); }
    int stop = !r && stream(fd, raw, packed, &pictures, &mute);
    avcap_close();
    if (stop) { result = 0; break; }
    if (pictures) {
      worked = 1;
      failures = 0;
    } else {
      LOG("capture: no picture, open result 0x%x", (unsigned)r);
      failures++;
      if (worked && failures == 2) {
        send_data(fd, LINK_ERROR, LINK_FAIL_RESTART, strlen(LINK_FAIL_RESTART));
        result = EXIT_RESTART;
        break;
      }
      if (!worked && (failures == OPEN_TRIES || now_ms() - began > REFUSED_MS)) {
        send_data(fd, LINK_ERROR, LINK_FAIL_REFUSED, strlen(LINK_FAIL_REFUSED));
        break;
      }
    }
    if (told_to_stop(fd, RETRY_MS)) { result = 0; break; }
  }
  avcap_terminate();
  alarm(0);
  free(raw);
  free(packed);
  return result;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  signal(SIGALRM, SIG_DFL);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LINK_PORT)};
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a))) return 1;
  int result = capture_run(fd);
  close(fd);
  return result;
}
