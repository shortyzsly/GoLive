/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test driver: `login|prepare|revoke PLATFORM DIR [PRIVACY KIDS]`. */
#include "../src/accounts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static settings s;
static const char *dir;

static void changed(platform p, const account *a, void *arg) {
  (void)arg;
  s.accounts[p] = *a;
  if (store_save(dir, &s)) puts("save failed");
}

int main(int argc, char **argv) {
  platform p = !strcmp(argv[2], "youtube") ? YOUTUBE : !strcmp(argv[2], "twitch") ? TWITCH : KICK;
  dir = argv[3];
  store_load(dir, &s);
  account a = s.accounts[p];
  if (!strcmp(argv[1], "login")) {
    login l = {0};
    int r = login_start(p, &s.apps[p], &l);
    printf("%d %d", login_available(p, &s.apps[p]), r);
    if (!r) printf(" %s %s %d %d", l.user_code, l.url, l.interval, l.expires_in);
    puts("");
    while (!r && ((r = login_poll(p, &s.apps[p], &l, &a)) == LOGIN_WAIT || r == LOGIN_SLOWER)) { printf("wait %d\n", l.interval); r = 0; }
    printf("%d\n", r);
    if (!r) changed(p, &a, NULL);
  } else if (!strcmp(argv[1], "prepare"))
    printf("%d\n", account_prepare(p, &s.apps[p], &a, argc > 4 ? atoi(argv[4]) : 0, argc > 5 ? atoi(argv[5]) : 0, changed, NULL, NULL));
  else printf("%d\n", account_revoke(p, &s.apps[p], &a));
}
