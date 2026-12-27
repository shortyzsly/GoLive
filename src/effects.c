/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "effects.h"
#include "log.h"
#include "thread.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define RETRY 10 /* seconds */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static fx_want want;
static fx_report report;
static int helper = -1, listener = -1;

static int any(void) { return want.on[FX_WEBCAM] || want.on[FX_MIC]; } /* the overlay needs the webcam */

static int tell(void) { /* with the lock held */
  struct { fx_header h; fx_want w; } m = {{FX_MAGIC, FX_WANT, sizeof(fx_want)}, want};
  return helper < 0 || send(helper, &m, sizeof(fx_header) + sizeof(fx_want), 0) != (ssize_t)(sizeof(fx_header) + sizeof(fx_want)) ? -1 : 0;
}

void effects_want(const fx_want *w) {
  pthread_mutex_lock(&lock);
  if (memcmp(&want, w, sizeof(want))) {
    want = *w;
    tell();
  }
  pthread_mutex_unlock(&lock);
}

void effects_status(fx_report *out) {
  pthread_mutex_lock(&lock);
  *out = report;
  for (int i = 0; i < FX_COUNT; i++) {
    if (!want.on[i]) { out->state[i] = FX_OFF; out->text[i][0] = 0; }
    else if (i == FX_OVERLAY && !want.on[FX_WEBCAM]) { out->state[i] = FX_WAITING; strcpy(out->text[i], "Shows when the webcam is on."); }
    else if (out->state[i] == FX_OFF) { out->state[i] = FX_WAITING; strcpy(out->text[i], "Getting ready."); }
  }
  pthread_mutex_unlock(&lock);
}

static int read_all(int fd, void *to, size_t n) {
  for (char *p = to; n;) {
    ssize_t got = recv(fd, p, n, 0);
    if (got <= 0) return -1;
    p += got; n -= (size_t)got;
  }
  return 0;
}

static void *run(void *arg) {
  time_t launched = 0;
  (void)arg;
  for (;;) {
    struct pollfd p = {.fd = listener, .events = POLLIN};
    struct timespec now;
    if (poll(&p, 1, 500) > 0) {
      fx_header h;
      fx_report r;
      int fd = accept(listener, NULL, NULL);
      if (fd < 0) continue;
      pthread_mutex_lock(&lock);
      helper = fd;
      int bad = tell();
      pthread_mutex_unlock(&lock);
      while (!bad && !read_all(fd, &h, sizeof(h)) && h.magic == FX_MAGIC && h.type == FX_REPORT && h.len == sizeof(r) && !read_all(fd, &r, sizeof(r))) {
        for (int i = 0; i < FX_COUNT; i++) r.text[i][sizeof(r.text[i]) - 1] = 0;
        pthread_mutex_lock(&lock);
        report = r;
        pthread_mutex_unlock(&lock);
      }
      pthread_mutex_lock(&lock);
      helper = -1;
      memset(&report, 0, sizeof(report));
      pthread_mutex_unlock(&lock);
      close(fd);
      LOG("effects helper ended");
      continue;
    }
    pthread_mutex_lock(&lock);
    int needed = any();
    pthread_mutex_unlock(&lock);
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!needed || (launched && now.tv_sec - launched < RETRY)) continue;
    launched = now.tv_sec;
    if (helper_launch()) LOG("effects helper could not start");
  }
  return NULL;
}

int effects_start(void) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(FX_MAIN_PORT)};
  int yes = 1;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener < 0) return -1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (bind(listener, (struct sockaddr *)&a, sizeof(a)) || listen(listener, 1)) return -1;
  return thread_start(NULL, run, NULL);
}
