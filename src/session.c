/* SPDX-License-Identifier: GPL-3.0-or-later
 * Two threads: one reads the capture process into a queue and replaces that
 * process when it gets stuck, the other sends the queue to the platform. */
#include "session.h"
#include "link.h"
#include "log.h"
#include "rtmp.h"
#include "thread.h"
#include "tls.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef SECOND            /* the tests shorten these */
#define SECOND 1000       /* for reconnecting */
#define QUEUE_MS 3000
#define ACCEPT_MS 10000
#define GIVE_UP_MS 120000 /* without a picture */
#define RELAUNCH_MS 500
#define FIRST_MS 90000    /* for a new capture process to show a picture */
#define PICTURE_MS 25000  /* without one after that, the process is replaced */
#define STALE_MS 3000     /* and the page stops saying Live */
#endif
#define QUEUE_BYTES (8u * 1024 * 1024)
#define RETRY_FOR 300     /* seconds */

typedef struct item { struct item *next; link_header h; int64_t at; int generation; uint8_t data[]; } item;
typedef struct { uint8_t data[1024]; uint32_t len; int unsent; } config;

static struct {
  pthread_mutex_t lock;
  pthread_cond_t change;
  int running;
  volatile int halt;                /* stopped by the user, or failed */
  int again;                        /* the game closed: wait for the next one */
  live_state state;
  live_status status;
  int64_t live_since;
  /* capture */
  int link, generation, picture;
  int64_t picture_at;
  /* queue */
  item *head, **tail;
  size_t bytes;
  int accepting, dropping;
  config video, audio;              /* latest of each */
  /* what to do */
  settings conf;
  account_changed changed;
  void *arg;
} S = {.lock = PTHREAD_MUTEX_INITIALIZER, .change = PTHREAD_COND_INITIALIZER, .link = -1, .tail = &S.head};

static const char *const names[] = {[TWITCH] = "Twitch", [YOUTUBE] = "YouTube", [KICK] = "Kick"};

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void lock(void) { pthread_mutex_lock(&S.lock); }
static void unlock(void) { pthread_mutex_unlock(&S.lock); }

/* With the lock held: sleep until something changes, 20 ms at most. */
static void nap(void) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_nsec += 20000000;
  if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
  pthread_cond_timedwait(&S.change, &S.lock, &t);
}

static void pause_for(int64_t ms) {
  int64_t end = now_ms() + ms;
  lock();
  while (!S.halt && now_ms() < end) nap();
  unlock();
}

static void set_state(live_state s) { lock(); S.state = s; unlock(); }

static void halt_locked(void) {
  S.halt = 1;
  if (S.link >= 0) shutdown(S.link, SHUT_RDWR);
  pthread_cond_broadcast(&S.change);
}

/* The first reason counts; anything after it, or after Stop, is a consequence. */
static void fail(const char *format, const char *name) {
  lock();
  if (!S.halt) {
    snprintf(S.status.message, sizeof(S.status.message), format, name);
    halt_locked();
  }
  unlock();
}

/* No picture for too long. Without a game that is normal, so wait for one. */
static void no_picture(const char *why) {
  if (game_open()) { fail(why, NULL); return; }
  lock();
  if (!S.halt) { S.again = 1; halt_locked(); }
  unlock();
}

/* ---- queue ---- */

static int is_config(const item *i) { return i->h.type == LINK_VIDEO_CONFIG || i->h.type == LINK_AUDIO_CONFIG; }

static void keep_config(const item *i) {
  config *c = i->h.type == LINK_VIDEO_CONFIG ? &S.video : &S.audio;
  if (i->h.len > sizeof(c->data) || (c->len == i->h.len && !memcmp(c->data, i->data, c->len))) return;
  memcpy(c->data, i->data, i->h.len);
  c->len = i->h.len;
  c->unsent = 1;
}

static void push(const link_header *h, const uint8_t *data) {
  item *i = malloc(sizeof(*i) + h->len);
  if (!i) return;
  *i = (item){.h = *h, .at = now_ms()};
  memcpy(i->data, data, h->len);
  lock();
  i->generation = S.generation;
  if (h->type == LINK_VIDEO) { S.picture = 1; S.picture_at = i->at; }
  int full = S.head && (S.bytes + h->len > QUEUE_BYTES || i->at - S.head->at > QUEUE_MS);
  int drop = 0;
  if (is_config(i)) {
    if (!S.accepting) { keep_config(i); drop = 1; }
  } else if (!S.accepting) drop = 1;
  else if (h->type == LINK_VIDEO) {
    if (S.dropping && h->keyframe && !full) S.dropping = 0;
    if (full) S.dropping = 1;
    if (S.dropping) { S.status.dropped++; drop = 1; }
  }
  if (!drop) {
    *S.tail = i;
    S.tail = &i->next;
    S.bytes += h->len;
  }
  pthread_cond_broadcast(&S.change);
  unlock();
  if (drop) free(i);
}

static item *pop(void) {
  lock();
  if (!S.head) nap();
  item *i = S.head;
  if (i) {
    if (!(S.head = i->next)) S.tail = &S.head;
    S.bytes -= i->h.len;
  }
  unlock();
  return i;
}

static void accept_items(int on) {
  lock();
  S.accepting = on;
  S.dropping = 0;
  while (S.head) {
    item *i = S.head;
    S.head = i->next;
    if (is_config(i)) keep_config(i);
    free(i);
  }
  S.tail = &S.head;
  S.bytes = 0;
  if (on) S.video.unsent = S.audio.unsent = 1;
  unlock();
}

/* ---- capture side ---- */

static int accept_capture(int listener) {
  for (int64_t end = now_ms() + ACCEPT_MS; !S.halt && now_ms() < end;) {
    struct pollfd p = {.fd = listener, .events = POLLIN};
    if (poll(&p, 1, 50) > 0) return accept(listener, NULL, NULL);
  }
  return -1;
}

static const char NO_CAPTURE[] = "The PS5 wouldn't start capturing. Open a game, then try again.";

static void read_messages(int fd, uint8_t *buf, int first) {
  link_header h;
  link_start start = {(uint32_t)S.conf.height, (uint32_t)S.conf.accounts[S.status.where].kbps};
  h = (link_header){.type = LINK_START, .len = sizeof(start)};
  if (link_send(fd, &h, &start)) return;
  /* A process stuck inside the system says nothing, so silence ends it too. */
  struct timeval partial = {.tv_sec = 5};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &partial, sizeof(partial));
  for (int64_t end = now_ms() + FIRST_MS;;) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    int64_t left = end - now_ms();
    if (left <= 0) { LOG("session: no picture from capture"); return; }
    if (poll(&p, 1, (int)left) <= 0) continue;
    if (link_recv(fd, &h, buf, LINK_MAX_DATA) != 1) return;
    if (h.type >= LINK_VIDEO_CONFIG && h.type <= LINK_AUDIO) {
      push(&h, buf);
      if (h.type == LINK_VIDEO) end = now_ms() + PICTURE_MS;
      continue;
    }
    if (h.type != LINK_ERROR) return;
#define IS(text) (h.len == sizeof(text) - 1 && !memcmp(buf, text, h.len))
    if (IS(LINK_FAIL_UNSUPPORTED)) fail("GoLive doesn't have capture settings for this console yet.", NULL);
    else if (IS(LINK_FAIL_REFUSED) && first)
      no_picture(NO_CAPTURE);
#undef IS
    return;
  }
}

static void *capture_thread(void *arg) {
  (void)arg;
  uint8_t *buf = malloc(LINK_MAX_DATA);
  int listener = socket(AF_INET, SOCK_STREAM, 0), yes = 1, ever = 0;
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LINK_PORT)};
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (!buf || listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof(a)) || listen(listener, 1))
    fail("GoLive couldn't start capture. Restart the console and send GoLive again.", NULL);
  for (int64_t down = now_ms(); !S.halt;) {
    if (capture_launch()) {
      fail("GoLive couldn't reach the ELF loader, which it needs to start capture. Start the loader, then try again.", NULL);
      break;
    }
    int fd = accept_capture(listener);
    if (fd >= 0) {
      lock();
      S.link = fd;
      S.generation++;
      if (S.halt) shutdown(fd, SHUT_RDWR);
      unlock();
      read_messages(fd, buf, !ever);
      lock();
      S.link = -1;
      if (S.picture) { ever = 1; down = S.picture_at; }
      S.picture = 0;
      unlock();
      close(fd);
    }
    if (now_ms() - down > GIVE_UP_MS) 
      no_picture(ever ? "The PS5 stopped sharing its picture and capture couldn't be restarted." : NO_CAPTURE);
    LOG("session: capture process ended");
    pause_for(RELAUNCH_MS);
  }
  if (listener >= 0) close(listener);
  free(buf);
  return NULL;
}

/* ---- platform side ---- */

/* Sends until something goes wrong. Returns the error. */
static int pump(rtmp *r) {
  int started = 0, need_key = 1, rebase = 1, generation = 0, err = 0;
  int64_t began = now_ms(), shift = 0, last[2] = {-1, -1};
  while (!S.halt && !err) {
    item *i = pop();
    if (!i) continue;
    int video = i->h.type == LINK_VIDEO;
    if (is_config(i)) { keep_config(i); free(i); continue; }
    /* A new capture process has its own clock and starts a new picture. */
    if (i->generation != generation) { generation = i->generation; need_key = rebase = 1; }
    if (video ? need_key && !i->h.keyframe : !started) { free(i); continue; }
    if (video) need_key = 0;
    int64_t ms = (int64_t)(i->h.dts_us / 1000);
    if (rebase) {
      int64_t latest = last[0] > last[1] ? last[0] : last[1], elapsed = started ? now_ms() - began : 0;
      shift = (elapsed > latest ? elapsed : latest + 1) - ms;
      rebase = 0;
    }
    int64_t ts = ms + shift;
    if (ts < last[video]) ts = last[video];
    if (ts < 0) ts = 0;
    config *both[] = {&S.video, &S.audio};
    for (int c = 0; c < 2 && !err; c++) {
      if (!both[c]->unsent || !both[c]->len || (started && (c == 0) != video)) continue;
      link_header h = {.type = c ? LINK_AUDIO_CONFIG : LINK_VIDEO_CONFIG, .len = both[c]->len};
      err = rtmp_send(r, &h, both[c]->data, (uint32_t)ts);
      both[c]->unsent = 0;
    }
    if (!err) err = rtmp_send(r, &i->h, i->data, (uint32_t)ts);
    last[video] = ts;
    started = 1;
    free(i);
  }
  return err;
}

/* Reports errors that trying again cannot fix. */
static int hopeless(int err, const char *name) {
  if (err == RTMP_REFUSED) fail("%s refused the stream. Check the stream key, and that your channel can go live.", name);
  else if (err == NET_CERT) fail("The connection to %s isn't secure, so GoLive stopped. Check the server address and the network.", name);
  else if (err == NET_CLOCK) fail("The PS5's date and time are wrong, so GoLive can't connect securely. Set them in Settings.", name);
  else return 0;
  return 1;
}

static void broadcast(const account *a, const char *name) {
  rtmp_target t = {a->url, a->key, S.conf.height, a->kbps};
  int64_t give_up = 0;
  int delay = 1, live = 0;
  while (!S.halt) {
    int err = 0;
    rtmp *r = rtmp_open(&t, &S.halt, &err);
    if (r) {
      accept_items(1);
      lock();
      S.state = LIVE;
      if (!S.live_since) S.live_since = now_ms();
      unlock();
      LOG("session: connected to %s", name);
      int64_t began = now_ms();
      err = pump(r);
      accept_items(0);
      rtmp_close(r);
      /* A connection that keeps dropping at once must not retry for ever. */
      if (!live || now_ms() - began > 60 * SECOND) { delay = 1; give_up = now_ms() + RETRY_FOR * SECOND; }
      live = 1;
    }
    if (S.halt) return;
    /* After a drop, the platform can hold on to the old connection for a while
     * and refuse the key as already in use. */
    int in_use = !r && live && err == RTMP_REFUSED && now_ms() < give_up;
    if (!in_use && hopeless(err, name)) return;
    LOG("session: %s connection error %d", name, err);
    if (!live) { fail("GoLive couldn't connect to %s. Check the internet connection and the server address.", name); return; }
    if (now_ms() >= give_up) { fail("The connection to %s was lost and didn't come back within 5 minutes.", name); return; }
    set_state(RECONNECTING);
    int64_t left = give_up - now_ms(), wait = delay * SECOND;
    pause_for(wait < left ? wait : left);
    delay = delay < 16 ? delay * 2 : 30;
  }
}

/* One broadcast: from a game being open until Stop, a failure or the game closing. */
static void one_broadcast(void) {
  platform p = S.status.where;
  account *a = &S.conf.accounts[p];
  pthread_t capture;
  while (!S.halt && !game_open()) { set_state(WAITING_GAME); pause_for(SECOND); }
  if (S.halt) return;
  set_state(STARTING);
  int reading = !thread_start(&capture, capture_thread, NULL);
  if (!reading) fail("GoLive ran out of memory.", NULL);
  /* The picture comes first: no broadcast is made that would stay empty. */
  lock();
  while (!S.halt && !S.picture) nap();
  unlock();
  if (!S.halt) {
    int r = account_prepare(p, &S.conf.apps[p], a, S.conf.yt_privacy, S.conf.yt_kids, S.changed, S.arg, &S.halt);
    if (r == READY) broadcast(a, names[p]);
    else if (r == NEED_LOGIN) fail("%s needs you to connect your account again.", names[p]);
    else if (r == LIVE_NOT_ENABLED)
      fail("Live streaming isn't turned on for this %s channel. Turn it on at youtube.com/features. It can take 24 hours.", names[p]);
    else fail("%s couldn't get the stream ready. Check the internet connection, then try again.", names[p]);
  }
  lock();
  halt_locked();
  unlock();
  if (reading) pthread_join(capture, NULL);
  accept_items(0);
}

static void *session_thread(void *arg) {
  (void)arg;
  for (int more = 1; more;) {
    one_broadcast();
    lock();
    if ((more = S.again)) {
      S.again = S.halt = S.picture = 0;
      S.state = WAITING_GAME;
      S.live_since = 0;
      S.status.dropped = 0;
      S.video.len = S.audio.len = 0;
    }
    unlock();
  }
  lock();
  LOG("session: ended%s%s", *S.status.message ? ": " : "", S.status.message);
  memset(&S.conf, 0, sizeof(S.conf)); /* holds keys */
  S.state = *S.status.message ? FAILED : IDLE;
  S.running = 0;
  unlock();
  return NULL;
}

int session_start(platform p, const settings *s, account_changed changed, void *arg) {
  lock();
  int r = S.running ? -1 : 0;
  if (!r) {
    S.running = 1;
    S.halt = S.again = 0;
    S.state = STARTING;
    S.status = (live_status){.where = p};
    S.live_since = 0;
    S.picture = 0;
    S.video.len = S.audio.len = 0;
    S.conf = *s;
    S.changed = changed;
    S.arg = arg;
    if (thread_start(NULL, session_thread, NULL)) { S.running = 0; S.state = IDLE; r = -1; }
  }
  unlock();
  return r;
}

void session_stop(void) {
  lock();
  if (S.running) { S.again = 0; halt_locked(); }
  unlock();
}

void session_status(live_status *out) {
  lock();
  *out = S.status;
  out->state = S.running && S.halt ? STOPPING : S.state == LIVE && (!S.picture || now_ms() - S.picture_at > STALE_MS) ? CAPTURE_RESTART : S.state;
  out->live_seconds = S.live_since ? (now_ms() - S.live_since) / 1000 : 0;
  unlock();
}
