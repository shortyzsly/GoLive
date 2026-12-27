/* SPDX-License-Identifier: GPL-3.0-or-later
 * The capture process loop, with the console's capture calls replaced. */
#define RETRY_MS 5
#define SILENT_MS 50
#define HANG_S 1
#define main capture_process_main
#include "../src/capture_main.c"
#undef main
#include <assert.h>
#include <pthread.h>
#include <sys/wait.h>

static const capture_layout some_layout = {.request_size = 0x2e0};
static const capture_layout *layout = &some_layout;
static int open_results[64], opens, closes, frames_left, read_error, sps_change, hang;
static volatile int sound;

const capture_layout *layout_current(void) { return layout; }
int avcap_load(void) { return 0; }
int avcap_init(void) { return 0; }
int avcap_resource_id(void) { return 0xb4; }
void avcap_terminate(void) {}
void avcap_close(void) { closes++; }
int avcap_open(const avcap_config *c, const capture_layout *l) {
  assert(l == layout && c->height == 1080 && c->width == 1920 && c->fps == 60 && c->bitrate == 6000);
  return open_results[opens++];
}
int avcap_read_video(uint8_t *buf, size_t cap, avcap_frame *f) {
  static uint64_t t = 1000000;
  while (hang) pause();
  if (!frames_left) return read_error;
  frames_left--;
  uint8_t au[] = {0,0,0,1,0x67,0x64,0,0x2a,1, 0,0,0,1,0x68,0xee, 0,0,0,1,0x65,7,8};
  if (sps_change && frames_left == 0) au[8] = 2;
  assert(cap > sizeof(au));
  memcpy(buf, au, sizeof(au));
  t += 16683;
  *f = (avcap_frame){.len = sizeof(au), .pts_us = t, .dts_us = t, .keyframe = 1};
  return 1;
}
struct audio_capture { int x; } ac;
struct audio_encoder { int x; } ae;
audio_capture *audio_capture_open(int id) { assert(id == 0xb4); return &ac; }
void audio_capture_close(audio_capture *a) { assert(a == &ac); }
int audio_capture_read(audio_capture *a, float *p, uint64_t *t) { (void)a; (void)p; (void)t; return sound; }
audio_encoder *audio_encoder_open(unsigned b) { (void)b; return &ae; }
void audio_encoder_close(audio_encoder *a) { assert(a == &ae); }
int audio_encoder_encode(audio_encoder *a, const float *p, uint64_t t, audio_packet *k) { (void)a; (void)p; (void)t; (void)k; return 0; }
size_t audio_encoder_config(uint8_t out[2]) { out[0] = 0x11; out[1] = 0x90; return 2; }

static int far_end, result;
static void *process(void *arg) { result = capture_run(*(int *)arg); close(*(int *)arg); return NULL; }

static pthread_t begin(int *near) {
  static int s[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
  opens = closes = 0;
  link_start st = {1080, 6000};
  link_header h = {.type = LINK_START, .len = sizeof(st)};
  assert(!link_send(s[0], &h, &st));
  pthread_t t;
  pthread_create(&t, NULL, process, &s[1]);
  far_end = s[1];
  *near = s[0];
  return t;
}

/* Reads for `ms`, or until `n` opens when that comes first. */
static void drain(int fd, int ms, int n) {
  static uint8_t buf[65536];
  for (uint64_t end = now_ms() + (uint64_t)ms; now_ms() < end && opens < n;) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    if (poll(&p, 1, 5) > 0) assert(read(fd, buf, sizeof(buf)) > 0);
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  int fd;

  /* Stuck inside the system: the process ends itself so it cannot block the next one. */
  pid_t child = fork();
  if (!child) {
    hang = 1;
    pthread_join(begin(&fd), NULL);
    _exit(0);
  }
  int how = 0;
  for (int i = 0; !waitpid(child, &how, WNOHANG); i++) {
    if (i == 400) { kill(child, SIGKILL); assert(!"never ended"); }
    usleep(10000);
  }
  assert(WIFSIGNALED(how) && WTERMSIG(how) == SIGALRM);

  link_header h;
  uint8_t buf[4096];
  pthread_t t;

  /* No layout: says so and never touches capture. */
  layout = NULL;
  t = begin(&fd);
  assert(link_recv(fd, &h, buf, sizeof(buf)) == 1 && h.type == LINK_ERROR && !memcmp(buf, "unsupported", h.len));
  pthread_join(t, NULL);
  assert(!opens);
  close(fd);
  layout = &some_layout;

  /* Works, then fails, then two failed opens: asks for a new process. */
  open_results[0] = 0; open_results[1] = open_results[2] = -1;
  frames_left = 3; sps_change = 1; read_error = -5;
  t = begin(&fd);
  int audio_cfg = 0, video_cfg = 0, video = 0;
  while (link_recv(fd, &h, buf, sizeof(buf)) == 1 && h.type != LINK_ERROR) {
    if (h.type == LINK_AUDIO_CONFIG) audio_cfg++;
    if (h.type == LINK_VIDEO_CONFIG) { video_cfg++; assert(video == (video_cfg == 1 ? 0 : 2)); }
    if (h.type == LINK_VIDEO) { assert(video_cfg && h.keyframe); video++; }
  }
  assert(audio_cfg == 1 && video_cfg == 2 && video == 3);
  assert(h.type == LINK_ERROR && h.len == 7 && !memcmp(buf, "restart", 7));
  pthread_join(t, NULL);
  assert(result == 3 && opens == 3 && closes == 3);
  close(fd);

  /* A new process that can never open gives up with "refused". */
  for (int i = 0; i < 64; i++) open_results[i] = -1;
  t = begin(&fd);
  assert(link_recv(fd, &h, buf, sizeof(buf)) == 1 && h.type == LINK_ERROR && !memcmp(buf, "refused", 7));
  pthread_join(t, NULL);
  assert(opens == OPEN_TRIES);
  close(fd);

  /* It opens but no picture ever comes: that is refused too. */
  for (int i = 0; i < 64; i++) open_results[i] = 0;
  frames_left = 0; read_error = 0;
  t = begin(&fd);
  do assert(link_recv(fd, &h, buf, sizeof(buf)) == 1); while (h.type == LINK_AUDIO_CONFIG);
  assert(h.type == LINK_ERROR && !memcmp(buf, "refused", 7));
  pthread_join(t, NULL);
  close(fd);

  /* Sound that stops brings a fresh start; a console with none still streams. */
  sps_change = 0; frames_left = 1 << 30; sound = 1;
  t = begin(&fd);
  drain(fd, 200, 99); assert(opens == 1);
  sound = 0;
  drain(fd, 3000, 1 + MUTE_TRIES); assert(opens == 1 + MUTE_TRIES);
  drain(fd, 300, 99); assert(opens == 1 + MUTE_TRIES);
  close(fd);
  pthread_join(t, NULL);

  /* Stops when the main process goes away. */
  open_results[0] = 0; frames_left = 0; read_error = 0;
  t = begin(&fd);
  usleep(20000);
  close(fd);
  pthread_join(t, NULL);
  assert(result == 0 && closes == 1);
  puts("capture process: ok");
}
