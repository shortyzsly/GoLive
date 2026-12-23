/* SPDX-License-Identifier: GPL-3.0-or-later
 * Live sessions with a fake capture process and a fake platform. */
#define SECOND 4           /* retry waits run 250 times faster */
#define QUEUE_MS 150
#define ACCEPT_MS 300
#define GIVE_UP_MS 1500
#define RELAUNCH_MS 5
#define FIRST_MS 400
#define PICTURE_MS 300
#define STALE_MS 100
#define LINK_PORT 19471
#include "../src/session.c"
#include <assert.h>

enum { RUN, RESTART, HANG_UP, UNSUPPORTED, REFUSED, ABSENT, FREEZE };
static struct { int end, frames; uint8_t config; uint64_t base; } plan[8]; /* what each capture process does */
static volatile int launches, launch_fails;

static void send_item(int fd, int type, int key, uint64_t us, uint32_t seq, int *dead) {
  uint8_t d[1000] = {0};
  memcpy(d, &seq, 4);
  link_header h = {.type = (uint8_t)type, .keyframe = (uint8_t)key, .len = sizeof(d), .pts_us = us, .dts_us = us};
  if (link_send(fd, &h, d)) *dead = 1;
}

static void *capture(void *arg) {
  int n = (int)(intptr_t)arg, fd = socket(AF_INET, SOCK_STREAM, 0), dead = 0;
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LINK_PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  assert(!connect(fd, (struct sockaddr *)&a, sizeof(a)));
  link_header h;
  link_start s;
  if (link_recv(fd, &h, (uint8_t *)&s, sizeof(s)) != 1) { close(fd); return NULL; }
  assert(h.type == LINK_START && s.height == 1080 && s.kbps == 6000);
  const char *why = plan[n].end == UNSUPPORTED ? "unsupported" : plan[n].end == REFUSED ? "refused" : NULL;
  if (!why) {
    h = (link_header){.type = LINK_AUDIO_CONFIG, .len = 2};
    dead = link_send(fd, &h, "\x11\x90");
    h = (link_header){.type = LINK_VIDEO_CONFIG, .len = 1};
    dead |= link_send(fd, &h, &plan[n].config);
    for (int i = 0; !dead && (plan[n].end == RUN || i < plan[n].frames); i++) {
      uint64_t t = plan[n].base + (uint64_t)i * 2000;
      if (plan[n].end == FREEZE && i == plan[n].frames - 1) { /* stuck, with the link still open */
        char c;
        while (read(fd, &c, 1) > 0) ;
        close(fd);
        return NULL;
      }
      send_item(fd, LINK_AUDIO, 0, t, (uint32_t)i, &dead);
      send_item(fd, LINK_VIDEO, i % 10 == 0, t, (uint32_t)i, &dead);
      struct pollfd p = {.fd = fd, .events = POLLIN};
      if (poll(&p, 1, 2)) break;
    }
    if (plan[n].end == RESTART) why = "restart";
  }
  if (why) {
    h = (link_header){.type = LINK_ERROR, .len = (uint32_t)strlen(why)};
    link_send(fd, &h, why);
  }
  close(fd);
  return NULL;
}

int capture_launch(void) {
  if (launch_fails) return -1;
  int n = launches++;
  assert(n < 8);
  if (plan[n].end == ABSENT) return 0;
  pthread_t t;
  pthread_create(&t, NULL, capture, (void *)(intptr_t)n);
  pthread_detach(t);
  return 0;
}

static volatile int game = 1;
int game_open(void) { return game; }

static int prepare_result, prepares, changes;
int account_prepare(platform p, const app_ids *app, account *a, int privacy, int kids, account_changed changed, void *arg, const volatile int *stop) {
  assert(!strcmp(app->id, "app-id"));
  assert(p == TWITCH && privacy == YT_UNLISTED && !kids && stop);
  prepares++;
  strcpy(a->url, "rtmps://x/app"); strcpy(a->key, "k");
  if (changed) changed(p, a, arg);
  return prepare_result;
}
static void on_change(platform p, const account *a, void *arg) { assert(p == TWITCH && *a->key && arg == &changes); changes++; }

/* The platform */
typedef struct { int type, key, conn; uint32_t ts, seq; uint8_t first; } sent;
static sent out[20000];
static volatile int outs, opens, closes, stall, hang_open;
static volatile int send_error, open_error;
static int64_t open_at[64];
struct rtmp { int x; } conn;
rtmp *rtmp_open(const rtmp_target *t, const volatile int *stop, int *err) {
  assert(!strcmp(t->url, "rtmps://x/app") && !strcmp(t->key, "k") && t->height == 1080 && t->kbps == 6000);
  assert(opens < 64);
  open_at[opens++] = now_ms();
  while (hang_open && !*stop) usleep(1000);
  *err = *stop ? NET_STOPPED : open_error;
  return *err ? NULL : &conn;
}
int rtmp_send(rtmp *r, const link_header *h, const uint8_t *d, uint32_t ts) {
  assert(r == &conn && outs < 20000);
  while (stall) usleep(1000);
  if (send_error) return send_error;
  sent *s = &out[outs];
  *s = (sent){.type = h->type, .key = h->keyframe, .conn = opens, .ts = ts, .first = d[0]};
  if (h->len >= 4) memcpy(&s->seq, d, 4);
  outs++;
  return 0;
}
void rtmp_close(rtmp *r) { assert(r == &conn); closes++; }

static settings conf;
static live_status now;
static int state(void) { session_status(&now); return (int)now.state; }
static void wait_state(int want) {
  for (int i = 0; state() != want; i++) {
    if (i > 5000) { printf("stuck in %d (%s) waiting for %d\n", (int)now.state, now.message, want); abort(); }
    usleep(1000);
  }
}
static void wait_outs(int n) { for (int i = 0; outs < n; i++) { assert(i < 5000); usleep(1000); } }
static void begin(void) {
  outs = opens = closes = launches = launch_fails = stall = hang_open = send_error = open_error = prepares = prepare_result = 0;
  assert(!session_start(TWITCH, &conf, on_change, &changes));
}
static void stop_quickly(void) {
  int64_t t = now_ms();
  session_stop();
  wait_state(IDLE);
  assert(now_ms() - t < 2000 && !*now.message);
}
static void plans(int a, int b) {
  memset(plan, 0, sizeof(plan));
  for (int i = 0; i < 8; i++) plan[i].end = i ? b : a, plan[i].frames = 45, plan[i].config = 1, plan[i].base = 90000000;
}
/* Every connection starts with both configs and a keyframe; time never runs
 * backwards; a gap in the picture always ends at a keyframe. */
static void check_output(void) {
  uint32_t last[2] = {0}, seq[2] = {0};
  int conn = 0, started = 0, configs = 0;
  for (int i = 0; i < outs; i++) {
    sent *s = &out[i];
    if (s->conn != conn) { conn = s->conn; started = configs = 0; last[0] = last[1] = 0; assert(!s->ts); }
    int video = s->type == LINK_VIDEO || s->type == LINK_VIDEO_CONFIG;
    assert(s->ts >= last[video] && s->ts < last[video] + 2000);
    last[video] = s->ts;
    if (s->type == LINK_VIDEO_CONFIG) configs |= 1;
    else if (s->type == LINK_AUDIO_CONFIG) configs |= 2;
    else {
      assert(configs == 3 && (started || (video && s->key)));
      if (video && started && s->seq != seq[1] + 1) assert(s->key);
      started = 1;
      seq[video] = s->seq;
    }
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  store_defaults(&conf);
  strcpy(conf.apps[TWITCH].id, "app-id");
  assert(state() == IDLE);

  /* Go live, refuse a second start, stop. */
  plans(RUN, RUN);
  begin();
  assert(session_start(KICK, &conf, NULL, NULL) == -1);
  wait_state(LIVE); wait_outs(100);
  assert(state() == LIVE && now.where == TWITCH && changes == 1 && !now.dropped);
  stop_quickly();
  check_output();
  assert(opens == 1 && closes == 1 && launches == 1);

  /* Capture gets stuck, then dies outright: new processes, same connection. */
  plans(RESTART, RUN);
  plan[1].end = HANG_UP; plan[1].config = 2; plan[1].base = 5000; /* its clock starts over */
  plan[2].config = 2;
  begin();
  wait_state(CAPTURE_RESTART);
  for (int i = 0; launches < 3; i++) { assert(i < 5000); usleep(1000); }
  wait_state(LIVE); wait_outs(outs + 100);
  stop_quickly();
  check_output();
  assert(opens == 1 && launches == 3);
  int configs = 0;
  for (int i = 0; i < outs; i++)
    if (out[i].type == LINK_VIDEO_CONFIG && ++configs == 2) {
      assert(out[i].first == 2);
      while (out[++i].type != LINK_VIDEO) ;
      assert(out[i].key && !out[i].seq);
    }
  assert(configs == 2); /* an unchanged one is not repeated */

  /* Slow upload: video is dropped up to a keyframe, sound is not. */
  plans(RUN, RUN);
  begin();
  wait_outs(50);
  stall = 1; usleep(500000); stall = 0;
  wait_outs(outs + 400);
  stop_quickly();
  check_output();
  assert(now.dropped > 0);
  uint32_t expect = 0; int any = 0;
  for (int i = 0; i < outs; i++)
    if (out[i].type == LINK_AUDIO) { if (any) assert(out[i].seq == expect); any = 1; expect = out[i].seq + 1; }

  /* Connection lost and found again. */
  begin();
  wait_outs(50);
  open_error = NET_CONNECT; send_error = NET_IO;
  wait_state(RECONNECTING);
  usleep(20000); open_error = 0; send_error = 0;
  wait_state(LIVE); wait_outs(outs + 60);
  stop_quickly();
  check_output();
  assert(opens > 2 && launches == 1 && prepares == 1);

  /* Lost for good. */
  begin();
  wait_outs(50);
  open_error = NET_CONNECT; send_error = NET_IO;
  wait_state(FAILED);
  static const int waits[] = {1, 2, 4, 8, 16, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30};
  assert(opens >= 12 && opens <= 15 && open_at[opens - 1] - open_at[0] >= 300 * SECOND && strstr(now.message, "5 minutes"));
  for (int i = 0; i < opens - 2; i++) assert /* the last wait is cut to fit */
   (open_at[i + 1] - open_at[i] >= waits[i] * SECOND - 1);
  assert(!launch_fails && closes == 1);

  /* Refused: no retry, at the start or later. A failure does not block a new start. */
  begin(); open_error = RTMP_REFUSED;
  wait_state(FAILED);
  assert(opens == 1 && strstr(now.message, "Twitch refused"));
  begin(); wait_outs(50); send_error = RTMP_REFUSED;
  wait_state(FAILED);
  assert(opens == 1 && strstr(now.message, "Twitch refused"));
  /* Unreachable at the start is reported at once. */
  begin(); open_error = NET_DNS;
  wait_state(FAILED);
  assert(opens == 1 && strstr(now.message, "internet"));
  begin(); open_error = NET_CLOCK;
  wait_state(FAILED);
  assert(strstr(now.message, "date and time"));

  /* Problems before going live never reach the platform. */
  plans(UNSUPPORTED, UNSUPPORTED);
  begin(); wait_state(FAILED);
  assert(!opens && !prepares && launches == 1 && *now.message);
  plans(REFUSED, REFUSED);
  begin(); wait_state(FAILED);
  assert(!opens && launches == 1 && *now.message);
  plans(RUN, RUN);
  begin(); launch_fails = 1; launches = 0;
  wait_state(FAILED);
  assert(!opens && strstr(now.message, "ELF loader"));
  static const char *const say[] = {[NEED_LOGIN] = "again", [LIVE_NOT_ENABLED] = "youtube.com/features", [NOT_READY] = "Twitch"};
  for (int r = NEED_LOGIN; r <= NOT_READY; r++) {
    begin(); prepare_result = r;
    wait_state(FAILED);
    assert(!opens && strstr(now.message, say[r]));
  }

  /* A slow game start: refused while live keeps trying, but not for ever. */
  plans(RESTART, REFUSED);
  plan[2].end = RUN;
  begin(); wait_outs(50);
  for (int i = 0; launches < 3; i++) { assert(i < 5000); usleep(1000); }
  wait_state(LIVE); wait_outs(outs + 60);
  stop_quickly();
  assert(opens == 1);
  plans(HANG_UP, ABSENT);
  begin(); wait_outs(50);
  wait_state(FAILED);
  assert(launches > 2 && strstr(now.message, "picture"));

  /* Capture freezes while live: the page stops saying Live, and it is replaced. */
  plans(FREEZE, RUN);
  begin(); wait_outs(50);
  wait_state(CAPTURE_RESTART);
  for (int i = 0; launches < 2; i++) { assert(i < 5000); usleep(1000); }
  wait_state(LIVE); wait_outs(outs + 60);
  stop_quickly();
  check_output();
  assert(opens == 1 && launches == 2);
  /* It never shows a picture: replaced, then reported. */
  plans(FREEZE, FREEZE);
  for (int i = 0; i < 8; i++) plan[i].frames = 1;
  begin(); wait_state(FAILED);
  assert(!opens && launches > 1 && strstr(now.message, "wouldn't start"));

  /* The platform still holds the lost connection and refuses the first retry. */
  plans(RUN, RUN);
  begin(); wait_outs(50);
  open_error = RTMP_REFUSED; send_error = NET_IO;
  wait_state(RECONNECTING);
  for (int i = 0; opens < 3; i++) { assert(i < 5000 && state() != FAILED); usleep(1000); }
  open_error = 0; send_error = 0;
  wait_state(LIVE); stop_quickly();
  /* It never lets go: the refusal is what gets reported. */
  begin(); wait_outs(50);
  open_error = RTMP_REFUSED; send_error = NET_IO;
  wait_state(FAILED);
  assert(opens >= 12 && strstr(now.message, "Twitch refused"));

  /* Go live before a game is open: nothing starts until one is. */
  plans(RUN, RUN);
  game = 0;
  begin(); wait_state(WAITING_GAME);
  usleep(50000);
  assert(state() == WAITING_GAME && !launches && !prepares && !opens);
  game = 1;
  wait_state(LIVE); wait_outs(60); stop_quickly();
  check_output();
  /* The game is closed for good while live: wait for the next one, then start again. */
  plans(HANG_UP, ABSENT);
  begin(); wait_outs(50); game = 0;
  wait_state(WAITING_GAME);
  assert(opens == 1 && closes == 1 && !*now.message);
  plans(RUN, RUN); launches = 0; game = 1;
  wait_state(LIVE); wait_outs(outs + 60); stop_quickly();
  check_output();
  assert(opens == 2 && prepares == 2);
  /* Stop while waiting, and a console that can't tell: start as usual. */
  game = 0; begin(); wait_state(WAITING_GAME); stop_quickly();
  game = -1; begin(); wait_state(LIVE); stop_quickly();
  game = 1;

  /* Stop works while anything is happening. */
  plans(ABSENT, ABSENT);
  begin(); usleep(20000); assert(state() == STARTING); stop_quickly();
  plans(RUN, RUN);
  begin(); hang_open = 1; usleep(100000); stop_quickly();
  begin(); wait_outs(50); open_error = NET_CONNECT; send_error = NET_IO; wait_state(RECONNECTING); stop_quickly();
  plans(HANG_UP, ABSENT);
  begin(); wait_state(CAPTURE_RESTART); stop_quickly();
  session_stop(); /* harmless when idle */
  assert(state() == IDLE);
  puts("session: ok");
}
