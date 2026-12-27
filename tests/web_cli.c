/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test driver: the real web server with a stand-in session and platforms. */
#include "../src/effects.h"
#include "../src/session.h"
#include "../src/web.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static live_status now;
int session_start(platform p, const settings *s, account_changed changed, void *arg) {
  if (now.state != IDLE && now.state != FAILED) return -1;
  now = (live_status){.state = LIVE, .where = p, .live_seconds = 61, .dropped = 7};
  printf("start %s %d %d\n", platform_names[p], s->height, s->accounts[p].kbps); fflush(stdout);
  account a = s->accounts[p];
  if (*a.access) { strcpy(a.refresh, "refresh-SECRET-2"); changed(p, &a, arg); }
  return 0;
}
void session_stop(void) { now = (live_status){.state = FAILED, .message = "It \"broke\""}; }
void session_status(live_status *out) { *out = now; }

int login_available(platform p, const app_ids *app) { return p != KICK && *app->id && (p == TWITCH || *app->secret); }
int login_start(platform p, const app_ids *app, login *l) {
  printf("login with %zu %zu\n", strlen(app->id), strlen(app->secret)); fflush(stdout);
  if (p == YOUTUBE) return -1;
  *l = (login){.device = "device-SECRET", .user_code = "WXYZ-1234", .url = "https://www.twitch.tv/activate", .interval = 1, .expires_in = 60};
  return 0;
}
int login_poll(platform p, const app_ids *app, login *l, account *a) {
  (void)p; (void)app; (void)l;
  static int n;
  if (n++ < 1) return LOGIN_WAIT;
  strcpy(a->access, "access-SECRET"); strcpy(a->refresh, "refresh-SECRET"); strcpy(a->name, "Sam <b>");
  return LOGIN_DONE;
}
int account_revoke(platform p, const app_ids *app, const account *a) { printf("revoke %s %s\n", platform_names[p], *a->refresh && *app->id ? "ok" : "empty"); fflush(stdout); return 0; }

int effects_start(void) { return 0; }
static uint8_t effects[FX_COUNT];
void effects_want(const fx_want *w) {
  memcpy(effects, w->on, FX_COUNT);
  printf("effects %d %d %d at %d size %d color %02x%02x%02x\n", w->on[FX_OVERLAY], w->on[FX_WEBCAM], w->on[FX_MIC], w->look.corner, w->look.size,
         w->look.color[0], w->look.color[1], w->look.color[2]);
  fflush(stdout);
}
void effects_status(fx_report *out) {
  memset(out, 0, sizeof(*out));
  for (int i = 0; i < FX_COUNT; i++) if (effects[i]) out->state[i] = (uint8_t)(FX_WAITING + i); /* one of each */
  if (effects[FX_MIC]) strcpy(out->text[FX_MIC], "It \"broke\"");
}

int main(int argc, char **argv) {
  (void)argc;
  if (web_start(atoi(argv[1]), argv[2])) { puts("busy"); return 3; }
  puts("ready"); fflush(stdout);
  while (!web_quit()) usleep(50000);
  usleep(300000);
  puts("quit");
}
