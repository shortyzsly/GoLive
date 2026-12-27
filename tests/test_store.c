/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/store.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char dir[] = "/tmp/golive-store-XXXXXX";
static char path[128], bad[128], key[128];

/* Reads a whole file. */
static size_t bytes(const char *name, char *out, size_t cap) {
  FILE *f = fopen(name, "r");
  assert(f);
  size_t n = fread(out, 1, cap, f);
  fclose(f);
  return n;
}
static int holds(const char *data, size_t n, const char *text) {
  for (size_t i = 0; i + strlen(text) <= n; i++) if (!memcmp(data + i, text, strlen(text))) return 1;
  return 0;
}

static void put(const char *text) {
  FILE *f = fopen(path, "w");
  assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static int key_ok(const char *in, const char *want) {
  char out[256];
  return !clean_key(in, out, sizeof(out)) && !strcmp(out, want);
}
static int url_ok(const char *in, const char *want) {
  char out[256];
  return !clean_url(in, out, sizeof(out)) && !strcmp(out, want);
}

int main(void) {
  static settings s, t;
  struct stat st;
  char out[256], longtext[400];
  assert(mkdtemp(dir));
  snprintf(path, sizeof(path), "%s/settings", dir);
  snprintf(bad, sizeof(bad), "%s/settings.bad", dir);
  snprintf(key, sizeof(key), "%s.key", dir);

  assert(store_load(dir, &s) == 1);
  assert(s.height == 1080 && s.yt_privacy == YT_UNLISTED && !s.yt_kids);
  assert(!s.overlay && !s.webcam && !s.mic);
  assert(s.look.corner == FX_BOTTOM_LEFT && s.look.size == FX_LARGE && s.look.color[0] == 0xff && s.look.color[2] == 0x47); /* nothing is on until someone turns it on */
  assert(s.accounts[TWITCH].kbps == 6000 && s.accounts[YOUTUBE].kbps == 8000 && s.accounts[KICK].kbps == 8000);

  strcpy(s.accounts[TWITCH].key, "live_a=b=c");
  strcpy(s.accounts[YOUTUBE].access, "token");
  strcpy(s.accounts[YOUTUBE].name, "Sam \xe2\x98\x83");
  s.accounts[YOUTUBE].expires = 1800000000;
  s.height = 720; s.yt_privacy = YT_PRIVATE; s.yt_kids = 1; s.webcam = s.mic = 1;
  s.look = (fx_look){FX_TOP_RIGHT, FX_SMALL, {1, 0x20, 0xff}};
  s.devices[0] = (device){.hash = {0xab, 0, 0xff}, .used = 1798000000, .kind = REMEMBERED};
  s.devices[1] = (device){.hash = {1, 2, 3}, .used = 5, .kind = REMEMBERED};
  assert(!store_save(dir, &s) && !store_load(dir, &t));
  assert(!memcmp(&s, &t, sizeof(s)));
  assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);

  /* Encrypted: nothing readable, a new result each time, and the key kept
   * outside the folder so that a copy of the folder alone can't be read. */
  static char raw[65536], again[65536];
  strcpy(s.apps[TWITCH].id, "twitch-app-id");
  strcpy(s.apps[YOUTUBE].id, "google-app-id"); strcpy(s.apps[YOUTUBE].secret, "google-app-secret");
  assert(!store_save(dir, &s) && !store_load(dir, &t) && !memcmp(&s, &t, sizeof(s)));
  size_t n = bytes(path, raw, sizeof(raw));
  static const char *const hidden[] = {"live_a", "token", "Sam", "app-id", "app-secret", "twitch", "height"};
  for (size_t i = 0; i < sizeof(hidden) / sizeof(*hidden); i++) assert(!holds(raw, n, hidden[i]));
  assert(!store_save(dir, &s) && bytes(path, again, sizeof(again)) == n && memcmp(raw, again, n));
  assert(!stat(key, &st) && st.st_size == 32 && (st.st_mode & 0777) == 0600);

  /* Changed by even one bit, or cut short: refused, and kept aside. */
  for (int cut = 0; cut < 2; cut++) {
    assert(!store_save(dir, &s));
    n = bytes(path, raw, sizeof(raw));
    raw[n - 5] ^= 1;
    FILE *w = fopen(path, "w");
    assert(w && fwrite(raw, 1, cut ? 20 : n, w) == (cut ? 20 : n) && !fclose(w));
    assert(store_load(dir, &t) == 1 && !*t.accounts[TWITCH].key && !*t.apps[TWITCH].id);
    assert(!access(bad, F_OK) && access(path, F_OK));
    store_drop_damaged(dir);
  }
  /* The key is lost or damaged: start again, and saving works. */
  for (int lost = 0; lost < 2; lost++) {
    assert(!store_save(dir, &s));
    if (lost) assert(!unlink(key)); else assert(!truncate(key, 7));
    assert(store_load(dir, &t) == 1 && !*t.accounts[TWITCH].key);
    assert(!store_save(dir, &s) && !store_load(dir, &t) && !memcmp(&s, &t, sizeof(s)));
    store_drop_damaged(dir);
  }
  /* Saved by the first version, which didn't encrypt: read once, then encrypted. */
  put("golive 1\ntwitch.key=live_old\ntwitch.url=rtmps://x/app\nend\n");
  assert(!store_load(dir, &t) && !strcmp(t.accounts[TWITCH].key, "live_old"));
  n = bytes(path, raw, sizeof(raw));
  assert(!holds(raw, n, "live_old") && !store_load(dir, &t) && !strcmp(t.accounts[TWITCH].key, "live_old"));
  assert(!store_save(dir, &s));

  /* A value that would break the format is refused and the old file stays. */
  strcpy(t.accounts[TWITCH].name, "a\nkick.key=stolen");
  assert(store_save(dir, &t) == -1);
  assert(!store_load(dir, &t) && !memcmp(&s, &t, sizeof(s)));

  /* A failed write leaves the old file alone. */
  assert(!chmod(dir, 0500));
  strcpy(t.accounts[TWITCH].key, "new");
  assert(store_save(dir, &t) == -1);
  assert(!chmod(dir, 0700));
  assert(!store_load(dir, &t) && !strcmp(t.accounts[TWITCH].key, "live_a=b=c"));

  /* Cut short (power loss without a rename): defaults, and the file is kept. */
  put("golive 1\ntwitch.key=half");
  assert(store_load(dir, &t) == 1 && !t.accounts[TWITCH].key[0]);
  assert(!access(bad, F_OK) && access(path, F_OK));
  store_drop_damaged(dir);
  assert(access(bad, F_OK));
  /* A damaged file full of zero bytes */
  FILE *f = fopen(path, "w");
  assert(f && fwrite("golive 1\n\0\0\0\n", 1, 13, f) == 13 && !fclose(f));
  assert(store_load(dir, &t) == 1);
  /* Out-of-range numbers are pulled back to safe ones. */
  put("golive 1\nheight=99\ntwitch.kbps=90000\nkick.kbps=-4\nyoutube.privacy=9\ncorner=7\nsize=-1\ncolor=ff00\ncolor=12xx56\ndevice=00ff 5\ndevice=\nfuture=1\nend\n");
  assert(!store_load(dir, &t));
  assert(t.look.corner < FX_CORNERS && t.look.size < FX_SIZES && t.look.color[0] == 0xff && t.look.color[2] == 0x47);
  assert(!t.devices[0].kind);
  assert(t.height == 1080 && t.accounts[TWITCH].kbps == 6000 && t.accounts[KICK].kbps == 1000);
  assert(t.yt_privacy == YT_UNLISTED);

  assert(key_ok("  live_abc\r\n", "live_abc") && key_ok("abcd-efgh?x=1&y=2", "abcd-efgh?x=1&y=2"));
  assert(clean_key("", out, sizeof(out)) && clean_key(" \n", out, sizeof(out)));
  assert(clean_key("ab\ncd", out, sizeof(out)) && clean_key("ab cd", out, sizeof(out)));
  memset(longtext, 'a', sizeof(longtext) - 1); longtext[sizeof(longtext) - 1] = 0;
  assert(clean_key(longtext, out, sizeof(out)));

  assert(url_ok(" rtmps://host.example/app/\n", "rtmps://host.example/app"));
  assert(url_ok("RTMPS://host:443/app//", "rtmps://host:443/app"));
  assert(url_ok("rtmps://host.example", "rtmps://host.example/app")); /* Kick shows it without /app */
  assert(clean_url("rtmp://host/app", out, sizeof(out)) && clean_url("https://host/app", out, sizeof(out)));
  assert(clean_url("rtmps://", out, sizeof(out)) && clean_url("rtmps:///app", out, sizeof(out)));
  assert(clean_url("rtmps://me:pw@host/app", out, sizeof(out)) && clean_url("rtmps://ho st/app", out, sizeof(out)));
  assert(clean_url("rtmps://host:99999/app", out, sizeof(out)) && clean_url("rtmps://host:x/app", out, sizeof(out)));

  unlink(path); unlink(bad); unlink(key); rmdir(dir);
  puts("store: ok");
}
