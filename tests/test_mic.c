/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/mic.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* A 440 Hz voice on a clock that runs `drift` faster, delivered in uneven lumps. */
static void run(double drift) {
  static mic_mixer m;
  memset(&m, 0, sizeof(m));
  double phase = 0, owed = 0, last = 0, energy = 0;
  int counted = 0;
  for (int block = 0; block < 2800; block++) { /* a minute */
    owed += 1024 * drift;
    if (block % 3) for (; owed >= 256; owed -= 256) {
      int16_t s[256];
      for (int i = 0; i < 256; i++) { s[i] = (int16_t)(8000 * sin(phase)); phase += 2 * M_PI * 440 / 48000; }
      mic_push(&m, s, 256);
    }
    float pcm[2048] = {0};
    mic_add(&m, pcm, 1024);
    for (int i = 0; i < 1024; i++) {
      assert(pcm[2 * i] == pcm[2 * i + 1]);
      if (block > 20) { /* no clicks: a step is never bigger than the tone's own */
        assert(fabs(pcm[2 * i] - last) < 8000 / 32768.0 * 2 * M_PI * 440 / 48000 * 1.1);
        energy += pcm[2 * i] * pcm[2 * i];
        counted++;
      }
      last = pcm[2 * i];
    }
    if (block > 200) assert(m.in - m.out > 600 && m.in - m.out < 7000);
  }
  assert(fabs(sqrt(energy / counted) - 8000 / 32768.0 / sqrt(2)) < 0.01);
}

int main(void) {
  run(1); run(1.013); run(0.987);

  /* Silent microphone: the game's sound is untouched. It is added, and never overflows. */
  static mic_mixer m;
  float pcm[2048], game[2048];
  for (int i = 0; i < 2048; i++) game[i] = pcm[i] = (float)sin(i) * 0.9f;
  mic_add(&m, pcm, 1024);
  assert(!memcmp(pcm, game, sizeof(pcm)));
  static int16_t loud[12000];
  for (int i = 0; i < 12000; i++) loud[i] = 32767;
  mic_push(&m, loud, 12000);
  for (int k = 0; k < 4; k++) { memcpy(pcm, game, sizeof(pcm)); mic_add(&m, pcm, 1024); }
  for (int i = 0; i < 2048; i++) assert(pcm[i] >= -1 && pcm[i] <= 1 && pcm[i] >= game[i]);
  /* It stops: the voice fades out, then the game's sound is untouched again. */
  for (int k = 0; k < 20; k++) { memcpy(pcm, game, sizeof(pcm)); mic_add(&m, pcm, 1024); }
  assert(!memcmp(pcm, game, sizeof(pcm)));
  puts("mic: ok");
}
