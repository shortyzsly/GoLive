/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "mic.h"
#include "../effects/wire.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TARGET 3360               /* 70 ms waiting, against uneven delivery */
#define FADE (1.0f / 480)         /* 10 ms, so starting and stopping don't click */

void mic_push(mic_mixer *m, const int16_t *samples, size_t n) {
  for (size_t i = 0; i < n; i++) m->samples[m->in++ % MIC_ROOM] = samples[i];
  if (m->in - m->out > MIC_ROOM - 8) m->out = m->in - TARGET; /* far behind: skip ahead */
}

/* The two sounds run on clocks that differ slightly, so the microphone is
 * played a little faster or slower to keep the same amount waiting. */
void mic_add(mic_mixer *m, float *stereo, size_t frames) {
  double waiting = m->in - m->out;
  if (waiting >= TARGET) m->playing = 1;
  double off = (waiting - TARGET) / TARGET, speed = 1 + (off > 0.5 ? 0.5 : off < -0.5 ? -0.5 : off) * 0.06;
  for (size_t i = 0; i < frames; i++) {
    double left = m->in - m->out;
    float s = 0;
    if (left < 600) m->playing = 0; /* fade out while there is still sound to fade */
    if (left >= 2 && (m->playing || m->level > 0)) {
      uint32_t at = (uint32_t)m->out;
      float part = (float)(m->out - at);
      s = ((float)m->samples[at % MIC_ROOM] * (1 - part) + (float)m->samples[(at + 1) % MIC_ROOM] * part) / 32768;
      m->out += speed;
    }
    m->level += m->playing ? FADE : -FADE;
    m->level = m->level < 0 ? 0 : m->level > 1 ? 1 : m->level;
    for (size_t c = 0; c < 2; c++) {
      float v = stereo[2 * i + c] + s * m->level;
      stereo[2 * i + c] = v > 1 ? 1 : v < -1 ? -1 : v;
    }
  }
}

static mic_mixer mixer;
static int fd = -1;

void mic_close(void) {
  if (fd >= 0) close(fd);
  fd = -1;
}

void mic_mix(float *stereo, size_t frames) {
  static time_t tried;
  static uint8_t odd;            /* half a sample left from the last read */
  static size_t have_odd;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  if (fd < 0 && now.tv_sec != tried) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(FX_MIC_PORT)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    tried = now.tv_sec;
    have_odd = 0;
    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a))) mic_close();
  }
  if (fd >= 0) {
    uint8_t raw[8192];
    int16_t s[4096];
    ssize_t n;
    raw[0] = odd;
    while ((n = recv(fd, raw + have_odd, sizeof(raw) - have_odd, MSG_DONTWAIT)) > 0) {
      size_t all = (size_t)n + have_odd;
      for (size_t i = 0; i < all / 2; i++) s[i] = (int16_t)(raw[2 * i] | raw[2 * i + 1] << 8);
      mic_push(&mixer, s, all / 2);
      have_odd = all & 1;
      raw[0] = odd = raw[all - 1];
    }
    if (!n || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) mic_close();
  }
  mic_add(&mixer, stereo, frames);
}
