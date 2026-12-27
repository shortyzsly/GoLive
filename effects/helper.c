/* SPDX-License-Identifier: GPL-3.0-or-later
 * The effects helper: the webcam, and the renderer in the PS5's interface that
 * draws it, draws its frame and reads the microphone. A process of its own, so
 * that nothing here can end a stream. */
#include "console.h"
#include "picture.h"
#include "webcam/camera.h"
#include "wire.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef FX_SETTLE
#define FX_SETTLE 5              /* seconds a game, and 2x the interface, must have been there */
#endif
#define MAX_RESTARTS 3           /* of the PS5's interface, before leaving it alone */

static atomic_int want[FX_COUNT], quitting;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER, renderer_lock = PTHREAD_MUTEX_INITIALIZER, mic_lock = PTHREAD_MUTEX_INITIALIZER;
static int main_fd = -1, renderer_fd = -1, mic_fd = -1;
static fx_state state;           /* the renderer's last words, with `lock` */
static fx_look look;             /* with `lock` */
static int64_t state_at;
static atomic_int method = FX_IN_PLACE, showing_webcam;

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int send_all(int fd, const void *data, size_t n) {
  for (const char *p = data; n;) {
    ssize_t sent = send(fd, p, n, 0);
    if (sent <= 0) return -1;
    p += sent; n -= (size_t)sent;
  }
  return 0;
}
static int recv_all(int fd, void *to, size_t n) {
  for (char *p = to; n;) {
    ssize_t got = recv(fd, p, n, 0);
    if (got <= 0) return -1;
    p += got; n -= (size_t)got;
  }
  return 0;
}
static int message(int fd, uint32_t type, const void *data, uint32_t n) {
  fx_header h = {FX_MAGIC, type, n};
  return send_all(fd, &h, sizeof(h)) || (n && send_all(fd, data, n)) ? -1 : 0;
}
static int to_renderer(uint32_t type, const void *data, uint32_t n) {
  pthread_mutex_lock(&renderer_lock);
  int r = renderer_fd < 0 ? -1 : message(renderer_fd, type, data, n);
  if (r && renderer_fd >= 0) shutdown(renderer_fd, SHUT_RDWR); /* half a message: start again */
  pthread_mutex_unlock(&renderer_lock);
  return r;
}

static int listen_on(int port) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
  int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  return fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 2) ? -1 : fd;
}

/* GoLive's wishes. When it goes, so does this process. */
static void *main_thread(void *arg) {
  (void)arg;
  fx_header h;
  fx_want w;
  while (!recv_all(main_fd, &h, sizeof(h)) && h.magic == FX_MAGIC && h.type == FX_WANT && h.len == sizeof(w) && !recv_all(main_fd, &w, sizeof(w))) {
    pthread_mutex_lock(&lock);
    look = w.look;
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < FX_COUNT; i++) want[i] = w.on[i] != 0;
  }
  quitting = 1;
  return NULL;
}

static void send_calls(void) {
  static const char *const names[CALL_COUNT] = FX_CALL_NAMES;
  uint64_t calls[CALL_COUNT];
  pid_t pid = console_interface();
  for (int i = 0; i < CALL_COUNT; i++) calls[i] = pid > 0 ? console_symbol(pid, names[i]) : 0;
  to_renderer(FX_CALLS, calls, sizeof(calls));
}

static void *renderer_thread(void *arg) {
  int listener = (int)(intptr_t)arg;
  for (;;) {
    fx_header h;
    int fd = accept(listener, NULL, NULL), yes = 1;
    if (fd < 0) { usleep(100000); continue; }
    struct timeval limit = {.tv_sec = 3};
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    pthread_mutex_lock(&renderer_lock);
    renderer_fd = fd;
    pthread_mutex_unlock(&renderer_lock);
    send_calls();
    while (!recv_all(fd, &h, sizeof(h)) && h.magic == FX_MAGIC) {
      int16_t sound[FX_GRAIN];
      fx_state s;
      if (h.type == FX_STATE && h.len == sizeof(s) && !recv_all(fd, &s, sizeof(s))) {
        pthread_mutex_lock(&lock);
        state = s;
        state.stage[sizeof(state.stage) - 1] = 0;
        state_at = now_ms();
        pthread_mutex_unlock(&lock);
      } else if (h.type == FX_SOUND && h.len == sizeof(sound) && !recv_all(fd, sound, sizeof(sound))) {
        pthread_mutex_lock(&mic_lock);
        if (mic_fd >= 0 && want[FX_MIC]) send_all(mic_fd, sound, sizeof(sound));
        pthread_mutex_unlock(&mic_lock);
      } else if (h.type == FX_AGAIN && !h.len) send_calls();
      else break;
    }
    pthread_mutex_lock(&renderer_lock);
    renderer_fd = -1;
    pthread_mutex_unlock(&renderer_lock);
    pthread_mutex_lock(&lock);
    state_at = 0;
    pthread_mutex_unlock(&lock);
    close(fd);
  }
  return NULL;
}

/* The capture process connects while a stream runs, so the microphone is only ever read then. */
static void *mic_thread(void *arg) {
  int listener = (int)(intptr_t)arg;
  for (;;) {
    char ignored;
    int fd = accept(listener, NULL, NULL), yes = 1;
    if (fd < 0) { usleep(100000); continue; }
    struct timeval limit = {.tv_sec = 1};
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    pthread_mutex_lock(&mic_lock);
    mic_fd = fd;
    pthread_mutex_unlock(&mic_lock);
    while (recv(fd, &ignored, 1, 0) > 0) {}
    pthread_mutex_lock(&mic_lock);
    mic_fd = -1;
    pthread_mutex_unlock(&mic_lock);
    close(fd);
  }
  return NULL;
}

static void *picture_thread(void *arg) {
  static uint8_t rgba[FX_RAW_SIZE], png[PICTURE_PNG_ROOM];
  uint32_t last = 0;
  (void)arg;
  for (;; usleep(4000)) {
    camera_status c;
    uint8_t *file = NULL;
    if (!showing_webcam) { usleep(50000); continue; }
    camera_get(&c);
    if (c.pictures == last || !c.pictures) continue;
    last = c.pictures;
    size_t n = camera_picture(&file);
    if (n && !picture_scale(file, n, rgba)) {
      if (method == FX_DECODE) to_renderer(FX_PICTURE, png, (uint32_t)picture_png(rgba, png));
      else to_renderer(FX_PICTURE, rgba, sizeof(rgba));
    }
    free(file);
  }
  return NULL;
}

static void put(fx_report *r, int which, int s, const char *text) {
  r->state[which] = (uint8_t)s;
  snprintf(r->text[which], sizeof(r->text[which]), "%s", text);
}

int main(void) {
  static const char *const restart = "Restart the PS5 to use this. ";
  char blocked[120] = "", webcam_blocked[120] = "";
  pthread_t t;
  signal(SIGPIPE, SIG_IGN);
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(FX_MAIN_PORT)};
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int renderers = listen_on(FX_RENDERER_PORT), mics = listen_on(FX_MIC_PORT);
  main_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (renderers < 0 || mics < 0 || main_fd < 0 || connect(main_fd, (struct sockaddr *)&a, sizeof(a))) return 1;
  if (pthread_create(&t, NULL, main_thread, NULL) || pthread_create(&t, NULL, renderer_thread, (void *)(intptr_t)renderers) ||
      pthread_create(&t, NULL, mic_thread, (void *)(intptr_t)mics) || pthread_create(&t, NULL, picture_thread, NULL)) return 1;

  pid_t pid = -1, loaded = -1;
  int game = 0, playing = 0, steady = 0, restarts = 0, camera_on = 0, second = 0;
  int64_t looked = 0, came = 0, pictures_at = 0, reported = 0;
  uint32_t pictures = 0;
  fx_show shown = {0};
  fx_report last = {0};
  for (; !quitting; usleep(100000), second = (second + 1) % 10) {
    int64_t now = now_ms();
    int any = want[FX_WEBCAM] || want[FX_MIC];
    if (!second) { /* once a second */
      pid_t p = console_interface();
      steady = p > 0 && p == pid ? steady + 1 : 0;
      if (p > 0 && loaded > 0 && p != loaded) { /* it crashed, or was restarted */
        loaded = -1;
        restarts++;
        pthread_mutex_lock(&renderer_lock); /* what the old one said no longer counts */
        if (renderer_fd >= 0) shutdown(renderer_fd, SHUT_RDWR);
        pthread_mutex_unlock(&renderer_lock);
        pthread_mutex_lock(&lock);
        state_at = 0;
        pthread_mutex_unlock(&lock);
        if (showing_webcam && method == FX_IN_PLACE) method = FX_DECODE;
        else if (showing_webcam) snprintf(webcam_blocked, sizeof(webcam_blocked), "The PS5's screen can't show the webcam. It's off until you restart GoLive.");
        if (restarts >= MAX_RESTARTS) snprintf(blocked, sizeof(blocked), "%sThe PS5's interface restarted %d times.", restart, restarts);
      }
      pid = p;
      game = console_game_open();
      playing = game == 1 ? playing + 1 : 0;
    }
    pthread_mutex_lock(&lock);
    fx_state s = state;
    fx_look how = look;
    int connected = state_at && now - state_at < 5000;
    pthread_mutex_unlock(&lock);
    if (connected && loaded < 0) { loaded = pid; came = now; }

    if (any && !*blocked && !connected && playing >= FX_SETTLE && steady >= 2 * FX_SETTLE) {
      int there = console_renderer(pid);
      if (there == 2) snprintf(blocked, sizeof(blocked), "%sAnother overlay, or an older one, is loaded.", restart);
      else if (!there && loaded != pid) {
        const char *problem = console_load(pid);
        loaded = pid;
        came = now_ms();
        if (problem) snprintf(blocked, sizeof(blocked), "%sStep: %.60s.", restart, problem);
        continue;
      } else if (!came) came = now;
      else if (now - came > 20000) snprintf(blocked, sizeof(blocked), "%sIts screen part stopped answering.", restart);
    }
    if (connected) came = now;

    if (s.bad_method && s.bad_method == method && connected) {
      if (method == FX_IN_PLACE) method = FX_DECODE;
      else snprintf(webcam_blocked, sizeof(webcam_blocked), "This PS5 can't show a moving picture over a game.");
    }
    int use_camera = want[FX_WEBCAM] && connected && game == 1 && !*webcam_blocked;
    camera_status c = {.running = 0};
    if (use_camera) {
      if (!camera_on || (now - looked > 10000 && (camera_get(&c), !c.running || strstr(c.message, "nplug")))) {
        looked = now;
        camera_scan();
        pictures_at = now_ms();
      }
      camera_on = 1;
      camera_check();
      camera_get(&c);
    } else if (camera_on) {
      camera_stop();
      camera_on = 0;
    }
    showing_webcam = use_camera;

    pthread_mutex_lock(&mic_lock);
    int streaming = mic_fd >= 0;
    pthread_mutex_unlock(&mic_lock);
    fx_show show = {(uint8_t)want[FX_OVERLAY], (uint8_t)use_camera, (uint8_t)(want[FX_MIC] && streaming), (uint8_t)method, how};
    if (!connected) memset(&shown, 0xff, sizeof(shown));
    else if (memcmp(&show, &shown, sizeof(show)) && !to_renderer(FX_SHOW, &show, sizeof(show))) shown = show;

    fx_report r;
    memset(&r, 0, sizeof(r));
    for (int i = 0; i < FX_COUNT; i++) {
      if (!want[i]) continue;
      if (game < 0) put(&r, i, FX_PROBLEM, "GoLive can't tell when a game is open.");
      else if (*blocked) put(&r, i, FX_PROBLEM, blocked);
      else if (!game) put(&r, i, FX_WAITING, "Starts when a game is open.");
      else if (!connected) put(&r, i, FX_WAITING, "Getting ready.");
      else if (i == FX_OVERLAY) {
        if (s.frame) put(&r, i, FX_WORKING, "");
        else if (!strcmp(s.stage, "draw_failed")) put(&r, i, FX_PROBLEM, "The PS5 wouldn't draw the frame.");
        else put(&r, i, FX_WAITING, "Shows with the webcam's picture.");
      }
      else if (i == FX_WEBCAM) {
        if (s.pictures != pictures) { pictures = s.pictures; pictures_at = now; }
        if (*webcam_blocked) put(&r, i, FX_PROBLEM, webcam_blocked);
        else if (c.pictures && now - pictures_at < 3000) put(&r, i, FX_WORKING, "");
        else if (!c.running) put(&r, i, FX_PROBLEM, c.message);
        else put(&r, i, now - pictures_at > 15000 ? FX_PROBLEM : FX_WAITING, now - pictures_at > 15000 ? "The webcam's picture isn't reaching the screen." : "Starting the webcam.");
      } else if (!streaming) put(&r, i, FX_WAITING, "Starts when you go live.");
      else if (s.mic == FX_MIC_OPEN) put(&r, i, FX_WORKING, "");
      else if (s.mic == FX_MIC_MUTED) put(&r, i, FX_PROBLEM, "The microphone is muted on the PS5.");
      else if (s.mic == FX_MIC_NONE) put(&r, i, FX_PROBLEM, "The PS5 has no microphone connected.");
      else if (s.mic == FX_MIC_FAILED) {
        char text[120];
        snprintf(text, sizeof(text), "The PS5 wouldn't open the microphone (error 0x%x).", (unsigned)s.error);
        put(&r, i, FX_PROBLEM, text);
      } else put(&r, i, FX_WAITING, "Opening the microphone.");
    }
    if (memcmp(&r, &last, sizeof(r)) || now - reported > 2000) {
      if (message(main_fd, FX_REPORT, &r, sizeof(r))) break;
      last = r;
      reported = now;
    }
  }
  if (camera_on) camera_stop();
#ifdef __PROSPERO__
  _exit(0); /* its threads still run; see the end of src/main.c */
#endif
  return 0; /* the renderer hides everything once this connection is gone */
}
