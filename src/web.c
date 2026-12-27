/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "web.h"
#include "app_page.h" /* web/, embedded by the build */
#include "effects.h"
#include "json.h"
#include "key_page.h"
#include "log.h"
#include "qrcodegen.h"
#include "session.h"
#include "thread.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/sha256.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_HEAD 8192
#define MAX_BODY 8192
#define REQUEST_MS 5000
#define CODE_SECONDS 600
#define REMOTE_CONNECTIONS 12
#define DAY 86400
#define FORGET_DAYS 90 /* without being used */
#define COOKIE_DAYS 400 /* the longest a browser allows */
#define PAIR_CODE 8
#define PAIR_TRIES 5
#define TOKEN 32

typedef struct {
  int fd, console;                    /* console: came from this PS5 */
  char method[8], path[256], *head, *body;
} request;

typedef enum { NO_LOGIN, WAITING, DONE, EXPIRED, DENIED, LOGIN_FAILED } login_state;

static struct {
  pthread_mutex_t lock;
  int port, listener, phones, quitting;
  char dir[128];
  settings conf;
  /* the one login that can be under way */
  int login_id;                       /* changes whenever a login starts or ends */
  login_state login;
  platform login_for;
  enum { BY_ACCOUNT, BY_PHONE, APP_BY_PHONE } way;
  char url[256], user_code[32], code[33];
  int64_t code_ends;
  /* remote control: off unless a code is showing or a device is paired */
  char pair_code[PAIR_CODE + 1];
  int pair_tries, pairings;           /* pairings: how many since GoLive started */
  int64_t pair_ends;
} W = {.lock = PTHREAD_MUTEX_INITIALIZER};

static const char *const labels[] = {[TWITCH] = "Twitch", [YOUTUBE] = "YouTube", [KICK] = "Kick"};
/* Where a pasted key goes. Kick shows each channel its own address. */
static const char *const addresses[] = {[TWITCH] = "rtmps://ingest.global-contribute.live-video.net/app",
                                        [YOUTUBE] = "rtmps://a.rtmps.youtube.com:443/live2", [KICK] = NULL};

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void lock(void) { pthread_mutex_lock(&W.lock); }
static void unlock(void) { pthread_mutex_unlock(&W.lock); }

/* ---- HTTP ---- */

static void send_all(int fd, const char *data, size_t len) {
  while (len) {
    ssize_t n = write(fd, data, len);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    data += n;
    len -= (size_t)n;
  }
}

static void reply(const request *q, int status, const char *type, const char *body, size_t len) {
  char head[640];
  const char *word = status == 200 ? "OK" : status == 404 ? "Not Found" : status == 403 ? "Forbidden" : "Error";
  int n = snprintf(head, sizeof(head),
                   "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n"
                   "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
                   "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                   "img-src 'self'; connect-src 'self'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'\r\n\r\n",
                   status, word, type, len);
  send_all(q->fd, head, (size_t)n);
  send_all(q->fd, body, len);
}
static void say(const request *q, int status, const char *text) { reply(q, status, "text/plain; charset=utf-8", text, strlen(text)); }

/* Copies a header's value. 0, or -1 when it is missing or too long. */
static int header(const request *q, const char *name, char *out, size_t cap) {
  size_t n = strlen(name);
  for (const char *line = strstr(q->head, "\r\n"); line; line = strstr(line, "\r\n")) {
    line += 2;
    if (strncasecmp(line, name, n) || line[n] != ':') continue;
    line += n + 1;
    line += strspn(line, " \t");
    size_t len = strcspn(line, "\r\n");
    if (len >= cap) return -1;
    memcpy(out, line, len);
    out[len] = 0;
    return 0;
  }
  return -1;
}

/* Reads more, up to the deadline: bytes, or 0 when there will be no more. */
static size_t read_some(int fd, char *buf, size_t cap, int64_t deadline) {
  int64_t left = deadline - now_ms();
  struct pollfd p = {.fd = fd, .events = POLLIN};
  if (left <= 0 || poll(&p, 1, (int)left) <= 0) return 0;
  ssize_t n = read(fd, buf, cap);
  return n > 0 ? (size_t)n : 0;
}

/* 0 when `q` is complete. Otherwise the status to answer with, or -1 for none. */
static int read_request(request *q, char *buf) {
  int64_t deadline = now_ms() + REQUEST_MS;
  size_t got = 0, want = 0;
  char *end = NULL, length[16], *stop;
  while (!end) {
    size_t n = read_some(q->fd, buf + got, MAX_HEAD - got, deadline);
    if (!n) return got == MAX_HEAD ? 413 : -1;
    got += n;
    buf[got] = 0;
    end = strstr(buf, "\r\n\r\n");
  }
  *end = 0;
  q->head = buf;
  q->body = end + 4;
  size_t have = got - (size_t)(q->body - buf);
  char version[16];
  if (sscanf(buf, "%7s %255s %15s", q->method, q->path, version) != 3 || strncmp(version, "HTTP/1.", 7) || *q->path != '/') return 400;
  if (!header(q, "Content-Length", length, sizeof(length))) {
    if (!*length || strspn(length, "0123456789") != strlen(length)) return 400;
    want = strtoul(length, &stop, 10);
    if (want > MAX_BODY) return 413;
  }
  while (have < want) {
    size_t n = read_some(q->fd, q->body + have, want - have, deadline);
    if (!n) return -1;
    have += n;
  }
  q->body[want] = 0;
  return strlen(q->body) == want ? 0 : 400;
}

/* One field of a form. 0, or -1 when it is missing, malformed or too long. */
static int field(const request *q, const char *name, char *out, size_t cap) {
  size_t n = strlen(name), len = 0;
  *out = 0;
  for (const char *p = q->body; *p; p += strcspn(p, "&"), p += *p == '&') {
    if (strncmp(p, name, n) || p[n] != '=') continue;
    for (p += n + 1; *p && *p != '&'; p++) {
      unsigned c = (unsigned char)*p;
      if (c == '+') c = ' ';
      if (c == '%') {
        if (sscanf(p + 1, "%2x", &c) != 1 || !p[1] || !p[2] || !c) { *out = 0; return -1; }
        p += 2;
      }
      if (len + 1 >= cap) { *out = 0; return -1; }
      out[len++] = (char)c;
    }
    out[len] = 0;
    return 0;
  }
  return -1;
}

static int platform_field(const request *q, platform *p) {
  char name[16];
  if (field(q, "platform", name, sizeof(name))) return -1;
  for (int i = 0; i < PLATFORM_COUNT; i++) if (!strcmp(name, platform_names[i])) { *p = (platform)i; return 0; }
  return -1;
}

/* ---- accounts ---- */

/* With the lock held. */
static int save(void) {
  int r = store_save(W.dir, &W.conf);
  if (r) LOG("settings could not be saved");
  return r;
}
static void end_login(login_state s) {
  W.login_id++;
  W.login = s;
  *W.code = *W.url = *W.user_code = 0;
}
static void check_code_age(void) {
  if (W.login == WAITING && W.way != BY_ACCOUNT && now_ms() >= W.code_ends) end_login(EXPIRED);
}

/* The session renewed its login. */
static void on_account_changed(platform p, const account *a, void *arg) {
  (void)arg;
  lock();
  int kbps = W.conf.accounts[p].kbps;
  W.conf.accounts[p] = *a;
  W.conf.accounts[p].kbps = kbps;
  save();
  unlock();
}

static const char *const BAD_KEY = "That doesn't look like a stream key. Copy it again and paste only the key.";
static const char *const BAD_URL = "The server URL must start with rtmps://. Copy it again from Kick.";

/* With the lock held. NULL, or what is wrong. */
static const char *save_key(platform p, const request *q) {
  char text[512];
  account a = {.kbps = W.conf.accounts[p].kbps};
  if (field(q, "key", text, sizeof(text)) || clean_key(text, a.key, sizeof(a.key))) return BAD_KEY;
  if (addresses[p]) strcpy(a.url, addresses[p]);
  else if (field(q, "url", text, sizeof(text)) || clean_url(text, a.url, sizeof(a.url))) return BAD_URL;
  account old = W.conf.accounts[p];
  W.conf.accounts[p] = a;
  if (!save()) return NULL;
  W.conf.accounts[p] = old;
  return "GoLive couldn't save the key. Check that the console has free space.";
}

/* An account login only works with the app it was made with. With the lock held. */
static const char *app_in_use(platform p) {
  return *W.conf.accounts[p].access ? "Disconnect the account first. It was connected with the current app ID." : NULL;
}

static const char *save_app(platform p, const request *q) {
  char text[512];
  app_ids app = {.id = ""}, old = W.conf.apps[p];
  if (app_in_use(p)) return app_in_use(p);
  if (p == KICK || field(q, "id", text, sizeof(text)) || clean_key(text, app.id, sizeof(app.id)))
    return "That doesn't look like a client ID. Copy it again and paste only the ID.";
  if (p == YOUTUBE && (field(q, "secret", text, sizeof(text)) || clean_key(text, app.secret, sizeof(app.secret))))
    return "That doesn't look like a client secret. Copy it again from Google.";
  W.conf.apps[p] = app;
  if (!save()) return NULL;
  W.conf.apps[p] = old;
  return "GoLive couldn't save the app ID. Check that the console has free space.";
}

static void *login_thread(void *arg) {
  int id = (int)(intptr_t)arg;
  lock();
  platform p = W.login_for;
  account a = {.kbps = W.conf.accounts[p].kbps};
  app_ids app = W.conf.apps[p];
  unlock();
  login l;
  int r = login_start(p, &app, &l) ? LOGIN_ERROR : LOGIN_WAIT;
  int64_t ends = now_ms() + (int64_t)l.expires_in * 1000;
  lock();
  if (W.login_id == id && r == LOGIN_WAIT) { strcpy(W.url, l.url); strcpy(W.user_code, l.user_code); }
  while (W.login_id == id && (r == LOGIN_WAIT || r == LOGIN_SLOWER)) {
    unlock();
    for (int64_t next = now_ms() + l.interval * 1000; now_ms() < next;) {
      usleep(100000);
      lock();
      int cancelled = W.login_id != id;
      unlock();
      if (cancelled) return NULL;
    }
    r = now_ms() < ends ? login_poll(p, &app, &l, &a) : LOGIN_EXPIRED;
    lock();
  }
  if (W.login_id == id) {
    if (r == LOGIN_DONE) {
      int kbps = W.conf.accounts[p].kbps;
      W.conf.accounts[p] = a;
      W.conf.accounts[p].kbps = kbps;
      save();
    }
    end_login(r == LOGIN_DONE ? DONE : r == LOGIN_EXPIRED ? EXPIRED : r == LOGIN_DENIED ? DENIED : LOGIN_FAILED);
  }
  unlock();
  memset(&a, 0, sizeof(a));
  return NULL;
}

typedef struct { platform p; app_ids app; account a; } ended;
static void *revoke_thread(void *arg) {
  ended *e = arg;
  if (account_revoke(e->p, &e->app, &e->a)) LOG("%s did not confirm the disconnect", labels[e->p]);
  memset(e, 0, sizeof(*e));
  free(e);
  return NULL;
}

/* This console's address on the home network. Nothing is sent. */
static int home_address(char *out, socklen_t cap) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(9)};
  socklen_t len = sizeof(a);
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  inet_pton(AF_INET, "192.0.2.1", &a.sin_addr); /* reserved for documentation */
  int bad = fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) || getsockname(fd, (struct sockaddr *)&a, &len) ||
            !a.sin_addr.s_addr || !inet_ntop(AF_INET, &a.sin_addr, out, cap);
  if (fd >= 0) close(fd);
  return bad ? -1 : 0;
}

static int code_seconds(void) {
#ifdef GOLIVE_TEST
  const char *s = getenv("GOLIVE_TEST_CODE_SECONDS");
  if (s) return atoi(s);
#endif
  return CODE_SECONDS;
}

/* `out` holds n + 1. */
static void random_letters(char *out, int n) {
  static const char letters[] = "abcdefghijklmnopqrstuvwxyz234567"; /* 32, so every byte is fair */
  arc4random_buf(out, (size_t)n);
  for (int i = 0; i < n; i++) out[i] = letters[out[i] & 31];
  out[n] = 0;
}

static void start_login(const request *q) {
  platform p;
  char way[16], address[INET_ADDRSTRLEN];
  if (platform_field(q, &p) || field(q, "way", way, sizeof(way))) { say(q, 400, "Unknown request."); return; }
  int app = !strcmp(way, "app"), phone = app || !strcmp(way, "phone");
  if (app && p == KICK) { say(q, 400, "Kick has no account login. Use a stream key."); return; }
  lock();
  int available = login_available(p, &W.conf.apps[p]);
  unlock();
  if (!phone && (strcmp(way, "account") || !available)) { say(q, 400, "Account login isn't available here. Use a stream key."); return; }
  if (phone && home_address(address, sizeof(address))) { say(q, 409, "The PS5 isn't connected to a network."); return; }
  lock();
  end_login(WAITING);
  W.login_for = p;
  W.way = app ? APP_BY_PHONE : phone ? BY_PHONE : BY_ACCOUNT;
  int id = W.login_id;
  if (phone) {
    random_letters(W.code, 32);
    W.code_ends = now_ms() + (int64_t)code_seconds() * 1000;
    snprintf(W.url, sizeof(W.url), "http://%s:%d/k/%s", address, W.port, W.code);
  }
  unlock();
  if (!phone && thread_start(NULL, login_thread, (void *)(intptr_t)id)) {
    lock();
    end_login(LOGIN_FAILED);
    unlock();
  }
  say(q, 200, "");
}

/* ---- remote control ---- */

/* With the lock held. Is a code showing on the PS5? */
static int pairing(void) {
  if (*W.pair_code && now_ms() >= W.pair_ends) *W.pair_code = 0;
  return *W.pair_code != 0;
}

static void start_pairing(const request *q) {
  char address[INET_ADDRSTRLEN];
  if (home_address(address, sizeof(address))) { say(q, 409, "The PS5 isn't connected to a network."); return; }
  lock();
  random_letters(W.pair_code, PAIR_CODE);
  W.pair_tries = 0;
  W.pair_ends = now_ms() + (int64_t)code_seconds() * 1000;
  unlock();
  say(q, 200, "");
}

static int64_t today(void) {
  int64_t now = time(NULL);
#ifdef GOLIVE_TEST
  if (getenv("GOLIVE_TEST_DAYS")) now += atoi(getenv("GOLIVE_TEST_DAYS")) * (int64_t)DAY;
#endif
  return now;
}

/* These five are called with the lock held. */
static int device_count(void) {
  int n = 0;
  while (n < DEVICES && W.conf.devices[n].kind) n++;
  return n;
}
static void drop_device(int i) {
  device *d = W.conf.devices;
  memmove(d + i, d + i + 1, (size_t)(DEVICES - 1 - i) * sizeof(*d));
  memset(d + DEVICES - 1, 0, sizeof(*d));
}
static void forget_unused(void) {
  int dropped = 0;
  for (int i = device_count() - 1; i >= 0; i--)
    if (W.conf.devices[i].kind == REMEMBERED && today() - W.conf.devices[i].used > FORGET_DAYS * (int64_t)DAY) { drop_device(i); dropped = 1; }
  if (dropped) save();
}
static void add_device(const char *token, int remember) {
  if (device_count() == DEVICES) drop_device(0);
  device *d = &W.conf.devices[device_count()];
  mbedtls_sha256((const unsigned char *)token, TOKEN, d->hash, 0);
  d->used = today();
  d->kind = remember ? REMEMBERED : PAIRED_NOW;
  W.pairings++;
  save(); /* also when it isn't remembered: it may have replaced one that was */
}
static int known_device(const char *token) {
  unsigned char hash[32];
  int found = -1;
  mbedtls_sha256((const unsigned char *)token, TOKEN, hash, 0);
  forget_unused();
  for (int i = 0; i < DEVICES; i++)
    if (W.conf.devices[i].kind && !mbedtls_ct_memcmp(W.conf.devices[i].hash, hash, sizeof(hash))) found = i;
  if (found < 0) return 0;
  device *d = &W.conf.devices[found];
  if (d->kind == REMEMBERED && today() - d->used > DAY) { d->used = today(); save(); } /* once a day is enough */
  return 1;
}

static void end_pairing(const request *q, int devices_too) {
  int failed = 0;
  lock();
  *W.pair_code = 0;
  if (devices_too) {
    memset(W.conf.devices, 0, sizeof(W.conf.devices));
    failed = save();
  }
  unlock();
  say(q, failed ? 500 : 200, failed ? "The devices are disconnected, but GoLive couldn't save that. They may return after a restart." : "");
}

static int is_paired(const request *q) {
  char cookies[2048], *rest = cookies;
  int found = 0;
  if (header(q, "Cookie", cookies, sizeof(cookies))) return 0;
  for (char *c; (c = strsep(&rest, ";"));) {
    c += strspn(c, " ");
    if (strncmp(c, "golive=", 7) || strlen(c + 7) != TOKEN) continue;
    lock();
    found |= known_device(c + 7);
    unlock();
  }
  return found;
}

/* ---- console pages ---- */

typedef struct { char b[8192]; size_t n; } text;
__attribute__((format(printf, 2, 3))) static void add(text *t, const char *format, ...) {
  va_list v;
  va_start(v, format);
  int n = vsnprintf(t->b + t->n, sizeof(t->b) - t->n, format, v);
  va_end(v);
  if (n > 0 && (size_t)n < sizeof(t->b) - t->n) t->n += (size_t)n;
}
static void add_string(text *t, const char *name, const char *value) {
  add(t, "\"%s\":", name);
  json_quote(value, t->b, sizeof(t->b));
  t->n = strlen(t->b);
}

/* With the lock held. */
static void apply_effects(void) {
  if (W.quitting) return;
  effects_want(&(fx_want){.on = {[FX_OVERLAY] = W.conf.overlay != 0, [FX_WEBCAM] = W.conf.webcam != 0, [FX_MIC] = W.conf.mic != 0}, .look = W.conf.look});
}

static void status_page(const request *q) {
  static const char *const states[] = {[IDLE] = "idle", [WAITING_GAME] = "waiting", [STARTING] = "starting", [LIVE] = "live", [CAPTURE_RESTART] = "capture",
                                       [RECONNECTING] = "reconnecting", [STOPPING] = "stopping", [FAILED] = "failed"};
  static const char *const logins[] = {[NO_LOGIN] = "none", [WAITING] = "waiting", [DONE] = "done", [EXPIRED] = "expired",
                                       [DENIED] = "denied", [LOGIN_FAILED] = "failed"};
  live_status now;
  text t = {.n = 0};
  session_status(&now);
  add(&t, "{\"state\":\"%s\",\"platform\":\"%s\",\"seconds\":%lld,\"dropped\":%u,", states[now.state],
      platform_names[now.where], (long long)now.live_seconds, (unsigned)now.dropped);
  add_string(&t, "message", now.message);
  lock();
  check_code_age();
  static const char *const effects[] = {[FX_OVERLAY] = "overlay", [FX_WEBCAM] = "webcam", [FX_MIC] = "mic"};
  static const char *const effect_states[] = {[FX_OFF] = "off", [FX_WAITING] = "waiting", [FX_WORKING] = "working", [FX_PROBLEM] = "problem"};
  fx_report fx;
  effects_status(&fx);
  add(&t, ",\"effects\":{");
  for (int i = 0; i < FX_COUNT; i++) {
    add(&t, "%s\"%s\":{\"state\":\"%s\",", i ? "," : "", effects[i], effect_states[fx.state[i] <= FX_PROBLEM ? fx.state[i] : FX_PROBLEM]);
    add_string(&t, "text", fx.text[i]);
    add(&t, "}");
  }
  add(&t, "}");
  const fx_look *l = &W.conf.look;
  add(&t, ",\"look\":{\"corner\":%d,\"size\":%d,\"color\":\"%02x%02x%02x\"}", l->corner, l->size, l->color[0], l->color[1], l->color[2]);
  add(&t, ",\"height\":%d,\"privacy\":%d,\"kids\":%s,\"accounts\":{", W.conf.height, W.conf.yt_privacy, W.conf.yt_kids ? "true" : "false");
  for (int p = 0; p < PLATFORM_COUNT; p++) {
    const account *a = &W.conf.accounts[p];
    add(&t, "%s\"%s\":{\"kind\":\"%s\",\"login\":%s,\"kbps\":%d,\"max\":%d,", p ? "," : "", platform_names[p],
        *a->access ? "account" : *a->key ? "key" : "", login_available((platform)p, &W.conf.apps[p]) ? "true" : "false", a->kbps, platform_max_kbps[p]);
    add_string(&t, "name", a->name);
    add(&t, "}");
  }
  add(&t, "},\"login\":{\"state\":\"%s\",\"kind\":\"%s\",\"platform\":\"%s\",", logins[W.login], W.way == BY_PHONE ? "phone" : W.way == APP_BY_PHONE ? "app" : "account",
      platform_names[W.login_for]);
  add_string(&t, "url", W.url);
  add(&t, ",");
  add_string(&t, "code", W.user_code);
  /* Only the PS5's own screen shows a pairing code. */
  char address[INET_ADDRSTRLEN], url[64] = "";
  int show = q->console && pairing();
  if (show && !home_address(address, sizeof(address))) snprintf(url, sizeof(url), "http://%s:%d", address, W.port);
  add(&t, "},\"remote\":{\"here\":%s,\"paired\":%d,\"pairings\":%d,\"code\":\"%s\",\"url\":\"%s\"}}", q->console ? "false" : "true", device_count(), W.pairings,
      show ? W.pair_code : "", url);
  unlock();
  reply(q, 200, "application/json", t.b, t.n);
}

static void qr_page(const request *q) {
  char url[sizeof(W.url)];
  lock();
  check_code_age();
  strcpy(url, W.url);
  unlock();
  enum { VERSION = 15, SIZE = VERSION * 4 + 17 };
  uint8_t code[qrcodegen_BUFFER_LEN_FOR_VERSION(VERSION)], work[qrcodegen_BUFFER_LEN_FOR_VERSION(VERSION)];
  size_t cap = 512 + SIZE * SIZE * 20, n = 0;
  char *svg = malloc(cap);
  if (!svg || !*url || !qrcodegen_encodeText(url, work, code, qrcodegen_Ecc_MEDIUM, 1, VERSION, qrcodegen_Mask_AUTO, true)) {
    free(svg);
    say(q, 404, "No code.");
    return;
  }
  int size = qrcodegen_getSize(code);
  n = (size_t)snprintf(svg, cap, "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"-4 -4 %d %d\" shape-rendering=\"crispEdges\">"
                       "<path fill=\"#fff\" d=\"M-4-4h%dv%dh-%dz\"/><path d=\"", size + 8, size + 8, size + 8, size + 8, size + 8);
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++)
      if (qrcodegen_getModule(code, x, y)) n += (size_t)snprintf(svg + n, cap - n, "M%d %dh1v1h-1z", x, y);
  n += (size_t)snprintf(svg + n, cap - n, "\"/></svg>");
  reply(q, 200, "image/svg+xml", svg, n);
  free(svg);
}

static void change_settings(const request *q) {
  char v[16];
  lock();
  settings old = W.conf;
  if (!field(q, "height", v, sizeof(v))) W.conf.height = atoi(v) == 720 ? 720 : 1080;
  if (!field(q, "privacy", v, sizeof(v))) {
    int n = atoi(v);
    W.conf.yt_privacy = n == YT_PUBLIC || n == YT_PRIVATE ? n : YT_UNLISTED;
  }
  if (!field(q, "kids", v, sizeof(v))) W.conf.yt_kids = atoi(v) == 1;
  if (!field(q, "overlay", v, sizeof(v))) W.conf.overlay = atoi(v) == 1;
  if (!field(q, "webcam", v, sizeof(v))) W.conf.webcam = atoi(v) == 1;
  if (!field(q, "mic", v, sizeof(v))) W.conf.mic = atoi(v) == 1;
  if (!field(q, "corner", v, sizeof(v)) && atoi(v) >= 0 && atoi(v) < FX_CORNERS) W.conf.look.corner = (uint8_t)atoi(v);
  if (!field(q, "size", v, sizeof(v)) && atoi(v) >= 0 && atoi(v) < FX_SIZES) W.conf.look.size = (uint8_t)atoi(v);
  if (!field(q, "color", v, sizeof(v))) clean_color(v, W.conf.look.color);
  for (int p = 0; p < PLATFORM_COUNT; p++)
    if (!field(q, platform_names[p], v, sizeof(v))) {
      int n = atoi(v), max = platform_max_kbps[p];
      W.conf.accounts[p].kbps = n < 1000 ? 1000 : n > max ? max : n;
    }
  int failed = save();
  if (failed) W.conf = old;
  apply_effects();
  unlock();
  say(q, failed ? 500 : 200, failed ? "GoLive couldn't save the settings." : "");
}

/* What was switched on stays saved for next time. */
static void quit(const request *q) {
  lock();
  W.quitting = 1;
  end_login(NO_LOGIN);
  effects_want(&(fx_want){.look = W.conf.look});
  unlock();
  session_stop();
  say(q, 200, "");
}
int web_quit(void) {
  lock();
  int q = W.quitting;
  unlock();
  return q;
}

static void go_live(const request *q) {
  platform p;
  if (web_quit()) { say(q, 409, "GoLive is quitting."); return; }
  if (platform_field(q, &p)) { say(q, 400, "Unknown platform."); return; }
  lock();
  settings s = W.conf;
  unlock();
  if (!*s.accounts[p].access && !*s.accounts[p].key) say(q, 409, "Connect an account first.");
  else if (session_start(p, &s, on_account_changed, NULL)) say(q, 409, "GoLive is already streaming.");
  else say(q, 200, "");
  memset(&s, 0, sizeof(s));
}

static void disconnect(const request *q) {
  platform p;
  live_status now;
  if (platform_field(q, &p)) { say(q, 400, "Unknown platform."); return; }
  session_status(&now);
  if (now.where == p && now.state != IDLE && now.state != FAILED) { say(q, 409, "Stop the stream first."); return; }
  ended *old = malloc(sizeof(*old));
  lock();
  if (old) *old = (ended){p, W.conf.apps[p], W.conf.accounts[p]};
  W.conf.accounts[p] = (account){.kbps = W.conf.accounts[p].kbps};
  if (W.login_for == p && W.login != WAITING) end_login(NO_LOGIN);
  int failed = save();
  store_drop_damaged(W.dir);
  unlock();
  if (old && *old->a.access) {
    if (thread_start(NULL, revoke_thread, old)) free(old);
  } else free(old);
  say(q, failed ? 500 : 200, failed ? "GoLive couldn't delete the saved login." : "");
}

static void enter_key(const request *q) {
  platform p;
  if (platform_field(q, &p)) { say(q, 400, "Unknown platform."); return; }
  lock();
  const char *problem = save_key(p, q);
  unlock();
  say(q, problem ? 400 : 200, problem ? problem : "");
}

static void enter_app(const request *q, int remove) {
  platform p;
  if (platform_field(q, &p)) { say(q, 400, "Unknown platform."); return; }
  lock();
  const char *problem = app_in_use(p);
  int status = problem ? 409 : 400;
  if (!problem && !remove) problem = save_app(p, q);
  else if (!problem) {
    W.conf.apps[p] = (app_ids){.id = ""};
    if (save()) problem = "GoLive couldn't remove the app ID.";
    store_drop_damaged(W.dir);
  }
  if (!problem && W.login_for == p) end_login(NO_LOGIN);
  unlock();
  say(q, problem ? status : 200, problem ? problem : "");
}

/* ---- phone page ---- */

static void phone_html(const request *q, int status, const char *name, const char *body) {
  size_t cap = key_page_len + strlen(body) + 64, n = 0;
  char *out = malloc(cap);
  if (!out) return;
  for (size_t i = 0; i < key_page_len;) {
    const char *at = (const char *)key_page + i, *with = NULL;
    size_t left = key_page_len - i, skip = 0;
    if (left > 12 && !memcmp(at, "{{PLATFORM}}", 12)) { with = name; skip = 12; }
    else if (left > 8 && !memcmp(at, "{{BODY}}", 8)) { with = body; skip = 8; }
    if (with) { n += (size_t)snprintf(out + n, cap - n, "%s", with); i += skip; }
    else { out[n++] = *at; i++; }
  }
  reply(q, status, "text/html; charset=utf-8", out, n);
  free(out);
}

static void phone_page(const request *q) {
  char body[4096];
  int post = !strcmp(q->method, "POST");
  const char *problem = NULL;
  lock();
  check_code_age();
  int good = W.login == WAITING && W.way != BY_ACCOUNT && strlen(W.code) == 32 && !strcmp(q->path + 3, W.code);
  platform p = W.login_for;
  int app = W.way == APP_BY_PHONE;
  if (good && post && !(problem = app ? save_app(p, q) : save_key(p, q))) end_login(DONE);
  unlock();
  const char *name = good ? labels[p] : "";
  if (!good) {
    phone_html(q, 404, name, "<h1>This link has ended</h1><p>Start again from GoLive on the PS5 to get a new code.</p>");
    return;
  }
  if (post && !problem) {
    if (app) snprintf(body, sizeof(body), "<h1>%s login is ready</h1><p>Close this page. On the PS5, choose Scan QR next to %s to connect your account.</p>", name, name);
    else snprintf(body, sizeof(body), "<h1>%s is connected</h1><p>You can close this page and go live from the PS5.</p>", name);
    phone_html(q, 200, name, body);
    return;
  }
  if (app) {
    static const char *const steps[] = {
      [TWITCH] = "<li>Open <a href=\"https://dev.twitch.tv/console/apps\">dev.twitch.tv/console/apps</a> and register an application.</li>"
                 "<li>For the redirect URL, enter http://localhost. For the client type, choose Public.</li><li>Copy the Client ID.</li>",
      [YOUTUBE] = "<li>Open <a href=\"https://console.cloud.google.com/\">console.cloud.google.com</a>, create a project and enable YouTube Data API v3.</li>"
                  "<li>Set up the consent screen and add yourself as a test user.</li>"
                  "<li>Create an OAuth client ID of the type TVs and Limited Input devices.</li><li>Copy its client ID and client secret.</li>"};
    snprintf(body, sizeof(body),
             "<h1>Set up %s login</h1><p>This uses an app you register yourself. It's free, and you only do it once.</p><ol>%s</ol>"
             "<p>Only do this on a Wi-Fi network you trust. What you enter goes straight to the PS5 and is encrypted when it's saved, "
             "but it isn't encrypted on the way.</p>"
             "%s%s%s<form method=\"post\" autocomplete=\"off\">"
             "<label for=\"id\">Client ID</label><input id=\"id\" name=\"id\" type=\"text\" required autocapitalize=\"none\" spellcheck=\"false\">%s"
             "<button>Save on the PS5</button></form>",
             name, steps[p], problem ? "<p role=\"alert\">" : "", problem ? problem : "", problem ? "</p>" : "",
             p == YOUTUBE ? "<label for=\"secret\">Client secret</label><input id=\"secret\" name=\"secret\" type=\"password\" required "
                            "autocapitalize=\"none\" spellcheck=\"false\">" : "");
    phone_html(q, problem ? 400 : 200, name, body);
    return;
  }
  snprintf(body, sizeof(body),
           "<h1>Connect %s to GoLive</h1>"
           "<p>Only do this on a Wi-Fi network you trust. Your key goes straight to the PS5, but it isn't encrypted on the way.</p>"
           "%s%s%s<form method=\"post\" autocomplete=\"off\">%s"
           "<label for=\"key\">Stream key</label><input id=\"key\" name=\"key\" type=\"password\" required autocapitalize=\"none\" spellcheck=\"false\">"
           "<button>Save on the PS5</button></form>",
           name, problem ? "<p role=\"alert\">" : "", problem ? problem : "", problem ? "</p>" : "",
           addresses[p] ? "" : "<label for=\"url\">Server URL</label><input id=\"url\" name=\"url\" type=\"text\" required "
                               "autocapitalize=\"none\" spellcheck=\"false\" placeholder=\"rtmps://\">");
  phone_html(q, problem ? 400 : 200, name, body);
}

/* What an unpaired device gets: a place for the code, or why there is none. */
static void pair_page(const request *q) {
  char typed[64], code[PAIR_CODE + 1] = "", token[TOKEN + 1] = "", keep[4], body[1536];
  int post = !strcmp(q->method, "POST"), n = 0;
  int remember = !post || (!field(q, "remember", keep, sizeof(keep)) && !strcmp(keep, "1"));
  if (post && !field(q, "code", typed, sizeof(typed)))
    for (const char *c = typed; *c; c++)
      if (isalnum((unsigned char)*c)) { if (n < PAIR_CODE) code[n] = (char)tolower((unsigned char)*c); n++; }
  lock();
  if (pairing() && post) {
    if (n == PAIR_CODE && !mbedtls_ct_memcmp(code, W.pair_code, PAIR_CODE)) {
      random_letters(token, TOKEN);
      add_device(token, remember);
      *W.pair_code = 0;
    } else if (++W.pair_tries >= PAIR_TRIES) *W.pair_code = 0;
  }
  int open = pairing();
  unlock();
  if (*token) {
    char head[320], age[32] = "";
    if (remember) snprintf(age, sizeof(age), "; Max-Age=%d", COOKIE_DAYS * DAY);
    int len = snprintf(head, sizeof(head), "HTTP/1.1 303 See Other\r\nLocation: /\r\nSet-Cookie: golive=%s; Path=/; HttpOnly; SameSite=Strict%s\r\n"
                       "Cache-Control: no-store\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", token, age);
    send_all(q->fd, head, (size_t)len);
    return;
  }
  if (!open) {
    phone_html(q, 403, "a device", "<h1>Remote control is off</h1><p>On the PS5, open GoLive and choose <strong>Remote control</strong>. "
                                   "Then load this page again and enter the code it shows.</p>");
    return;
  }
  snprintf(body, sizeof(body),
           "<h1>Control GoLive from this device</h1>"
           "<p>Only do this on a network you trust. The connection to the PS5 isn't encrypted.</p>"
           "%s<form method=\"post\" action=\"/pair\" autocomplete=\"off\">"
           "<label for=\"code\">Code shown on the PS5</label><input id=\"code\" name=\"code\" type=\"text\" required autofocus "
           "autocapitalize=\"none\" autocorrect=\"off\" spellcheck=\"false\">"
           "<label class=\"check\"><input name=\"remember\" type=\"checkbox\" value=\"1\"%s>Remember this device</label>"
           "<p>Turn this off on a computer that other people use.</p><button>Connect</button></form>",
           post ? "<p role=\"alert\">That code isn't right. Check it on the PS5 and try again.</p>" : "", remember ? " checked" : "");
  phone_html(q, post ? 400 : 200, "a device", body);
}

/* ---- routing ---- */

/* Opened by its own address, not through a name that another web page controls. */
static int right_host(const request *q, char want[64]) {
  char host[64], address[INET_ADDRSTRLEN] = "127.0.0.1";
  struct sockaddr_in a;
  socklen_t len = sizeof(a);
  if (!q->console && (getsockname(q->fd, (struct sockaddr *)&a, &len) || !inet_ntop(AF_INET, &a.sin_addr, address, sizeof(address)))) return 0;
  snprintf(want, 64, "http://%s:%d", address, W.port);
  return !header(q, "Host", host, sizeof(host)) && !strcmp(host, want + 7);
}

/* The page itself, on the console or a paired device, not another web page open there. */
static int allowed(const request *q) {
  char want[64], value[96];
  if (!right_host(q, want) || (!q->console && !is_paired(q))) return 0;
  if (!strcmp(q->method, "GET")) return 1;
  if (header(q, "X-GoLive", value, sizeof(value)) || strcmp(value, "1")) return 0;
  if (!strstr(q->head, "\nOrigin:") && !strstr(q->head, "\norigin:")) return 1;
  return !header(q, "Origin", value, sizeof(value)) && !strcmp(value, want);
}

static void route(request *q) {
  int get = !strcmp(q->method, "GET");
  if (!get && strcmp(q->method, "POST")) { say(q, 405, "Not supported."); return; }
  q->path[strcspn(q->path, "?")] = 0;
  if (!strncmp(q->path, "/k/", 3)) { phone_page(q); return; }
#define IS(s) (!strcmp(q->path, s))
  if (!allowed(q)) {
    char want[64];
    if (!q->console && right_host(q, want) && (get ? IS("/") : IS("/pair"))) pair_page(q);
    else say(q, 403, "Open GoLive on the PS5 itself, or pair this device there.");
    return;
  }
  /* A paired device can't let others in. */
  if (!q->console && !strncmp(q->path, "/api/remote/", 12)) { say(q, 403, "Do this on the PS5."); return; }
  if (get) {
    if (IS("/")) reply(q, 200, "text/html; charset=utf-8", (const char *)app_page, app_page_len);
    else if (IS("/api/status")) status_page(q);
    else if (IS("/qr.svg")) qr_page(q);
    else say(q, 404, "Not found.");
  } else if (IS("/api/live")) go_live(q);
  else if (IS("/api/stop")) { session_stop(); say(q, 200, ""); }
  else if (IS("/api/quit")) quit(q);
  else if (IS("/api/settings")) change_settings(q);
  else if (IS("/api/key")) enter_key(q);
  else if (IS("/api/app")) enter_app(q, 0);
  else if (IS("/api/app/remove")) enter_app(q, 1);
  else if (IS("/api/login")) start_login(q);
  else if (IS("/api/login/cancel")) { lock(); end_login(NO_LOGIN); unlock(); say(q, 200, ""); }
  else if (IS("/api/disconnect")) disconnect(q);
  else if (IS("/api/remote/start")) start_pairing(q);
  else if (IS("/api/remote/cancel")) end_pairing(q, 0);
  else if (IS("/api/remote/stop")) end_pairing(q, 1);
  else say(q, 404, "Not found.");
#undef IS
}

static void *serve(void *arg) {
  request *q = arg;
  char *buf = malloc(MAX_HEAD + MAX_BODY + 1);
  if (buf) {
    int problem = read_request(q, buf);
    if (!problem) route(q);
    else if (problem > 0) say(q, problem, problem == 413 ? "Too large." : "Bad request.");
    memset(buf, 0, MAX_HEAD + MAX_BODY); /* may hold a key */
    free(buf);
  }
  shutdown(q->fd, SHUT_WR);
  close(q->fd);
  if (!q->console) { lock(); W.phones--; unlock(); }
  free(q);
  return NULL;
}

static void *accept_thread(void *arg) {
  (void)arg;
  for (;;) {
    struct sockaddr_in from;
    socklen_t len = sizeof(from);
    int fd = accept(W.listener, (struct sockaddr *)&from, &len);
    if (fd < 0) { usleep(100000); continue; }
    int console = from.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    /* Other devices cannot use up the connections the console needs. */
    lock();
    int full = !console && W.phones >= REMOTE_CONNECTIONS;
    if (!console && !full) W.phones++;
    unlock();
    struct timeval limit = {.tv_sec = REQUEST_MS / 1000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    request *q = full ? NULL : calloc(1, sizeof(*q));
    if (q) { q->fd = fd; q->console = console; }
    if (!q || thread_start(NULL, serve, q)) {
      if (!console && !full) { lock(); W.phones--; unlock(); }
      free(q);
      close(fd);
    }
  }
  return NULL;
}

int web_start(int port, const char *dir) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
  int yes = 1;
  W.port = port;
  snprintf(W.dir, sizeof(W.dir), "%s", dir);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  W.listener = socket(AF_INET, SOCK_STREAM, 0);
  if (W.listener < 0) return -1;
  setsockopt(W.listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (bind(W.listener, (struct sockaddr *)&a, sizeof(a)) || listen(W.listener, 16)) { close(W.listener); return -1; }
  store_load(dir, &W.conf);
  forget_unused();
  if (effects_start()) LOG("effects are not available");
  apply_effects();
  if (thread_start(NULL, accept_thread, NULL)) { close(W.listener); return -1; }
  return 0;
}
