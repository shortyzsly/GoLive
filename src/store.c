/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "store.h"
#include "log.h"
#include "vault.h"
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/platform_util.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MARK "golive 2\n"     /* then VAULT_HEAD, then the encrypted text */
#define MAX_TEXT 32768
#define MAX_FILE (MAX_TEXT + 64)
#define KEY_FILE "%s.key"     /* beside the folder, so a copy of the folder alone stays unreadable */

const char *const platform_names[PLATFORM_COUNT] = {"twitch", "youtube", "kick"};
const int platform_max_kbps[PLATFORM_COUNT] = {6000, 17000, 8000};

static const struct { const char *name; size_t offset, size; } fields[] = {
#define TEXT(f) {#f, offsetof(account, f), sizeof(((account *)0)->f)}
  TEXT(url), TEXT(key), TEXT(access), TEXT(refresh), TEXT(name), TEXT(stream_id)
#undef TEXT
};
#define FIELDS (sizeof(fields) / sizeof(fields[0]))

void store_defaults(settings *s) {
  memset(s, 0, sizeof(*s));
  s->height = 1080;
  s->yt_privacy = YT_UNLISTED;
  s->look = (fx_look){FX_BOTTOM_LEFT, FX_LARGE, {0xff, 0xb5, 0x47}};
  s->accounts[TWITCH].kbps = 6000;
  s->accounts[YOUTUBE].kbps = 8000;
  s->accounts[KICK].kbps = 8000;
}

int clean_color(const char *in, uint8_t rgb[3]) {
  unsigned v;
  if (strlen(in) != 6 || strspn(in, "0123456789abcdefABCDEF") != 6 || sscanf(in, "%x", &v) != 1) return -1;
  rgb[0] = (uint8_t)(v >> 16); rgb[1] = (uint8_t)(v >> 8); rgb[2] = (uint8_t)v;
  return 0;
}

/* 64 hex digits and when it was last used */
static void read_device(settings *s, const char *in) {
  device d = {.kind = REMEMBERED};
  int i = 0;
  while (i < DEVICES && s->devices[i].kind) i++;
  if (i == DEVICES || strspn(in, "0123456789abcdef") != 64 || in[64] != ' ') return;
  for (int k = 0; k < 32; k++) {
    unsigned v;
    if (sscanf(in + 2 * k, "%2x", &v) != 1) return;
    d.hash[k] = (uint8_t)v;
  }
  d.used = strtoll(in + 65, NULL, 10);
  s->devices[i] = d;
}

static int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

static void read_line(settings *s, char *line) {
  char *value = strchr(line, '=');
  if (!value) return;
  *value++ = 0;
  if (!strcmp(line, "height")) { s->height = atoi(value) == 720 ? 720 : 1080; return; }
  if (!strcmp(line, "youtube.privacy")) {
    int v = atoi(value);
    s->yt_privacy = v == YT_PUBLIC || v == YT_PRIVATE ? v : YT_UNLISTED;
    return;
  }
  if (!strcmp(line, "overlay")) { s->overlay = atoi(value) == 1; return; }
  if (!strcmp(line, "webcam")) { s->webcam = atoi(value) == 1; return; }
  if (!strcmp(line, "mic")) { s->mic = atoi(value) == 1; return; }
  if (!strcmp(line, "corner")) { s->look.corner = (uint8_t)clamp(atoi(value), 0, FX_CORNERS - 1); return; }
  if (!strcmp(line, "size")) { s->look.size = (uint8_t)clamp(atoi(value), 0, FX_SIZES - 1); return; }
  if (!strcmp(line, "device")) { read_device(s, value); return; }
  if (!strcmp(line, "color")) { clean_color(value, s->look.color); return; }
  if (!strcmp(line, "youtube.kids")) { s->yt_kids = atoi(value) == 1; return; }
  char *field = strchr(line, '.');
  if (!field) return;
  *field++ = 0;
  for (int p = 0; p < PLATFORM_COUNT; p++) {
    if (strcmp(line, platform_names[p])) continue;
    account *a = &s->accounts[p];
    if (!strcmp(field, "kbps")) a->kbps = clamp(atoi(value), 1000, platform_max_kbps[p]);
    app_ids *app = &s->apps[p];
    if (!strcmp(field, "app_id") && strlen(value) < sizeof(app->id)) strcpy(app->id, value);
    if (!strcmp(field, "app_secret") && strlen(value) < sizeof(app->secret)) strcpy(app->secret, value);
    if (!strcmp(field, "expires")) a->expires = strtoll(value, NULL, 10);
    for (size_t i = 0; i < FIELDS; i++)
      if (!strcmp(field, fields[i].name) && strlen(value) < fields[i].size)
        strcpy((char *)a + fields[i].offset, value);
  }
}

/* "golive 1" in plain text, up to "end". 0, or -1 when it is not whole. */
static int from_text(settings *s, char *text) {
  char *line = text, *next;
  for (int first = 1; (next = strchr(line, '\n')); line = next + 1, first = 0) {
    *next = 0;
    if (first ? strcmp(line, "golive 1") : !*line) return -1;
    if (!strcmp(line, "end")) return 0;
    if (!first) read_line(s, line);
  }
  return -1;
}

/* The length, or 0 if a value would break the format. */
static size_t to_text(const settings *s, char out[MAX_TEXT]) {
  size_t n = 0;
#define ADD(...) n += (size_t)snprintf(out + n, MAX_TEXT - n, __VA_ARGS__) /* MAX_TEXT holds every field at its longest */
  ADD("golive 1\nheight=%d\nyoutube.privacy=%d\nyoutube.kids=%d\noverlay=%d\nwebcam=%d\nmic=%d\n", s->height, s->yt_privacy, s->yt_kids,
      s->overlay, s->webcam, s->mic);
  ADD("corner=%d\nsize=%d\ncolor=%02x%02x%02x\n", s->look.corner, s->look.size, s->look.color[0], s->look.color[1], s->look.color[2]);
  for (int i = 0; i < DEVICES; i++) {
    const device *d = &s->devices[i];
    if (d->kind != REMEMBERED) continue;
    ADD("device=");
    for (int k = 0; k < 32; k++) ADD("%02x", d->hash[k]);
    ADD(" %lld\n", (long long)d->used);
  }
  for (int p = 0; p < PLATFORM_COUNT; p++) {
    const char *name = platform_names[p];
    const account *a = &s->accounts[p];
    const app_ids *app = &s->apps[p];
    if (strpbrk(app->id, "\r\n") || strpbrk(app->secret, "\r\n")) return 0;
    ADD("%s.kbps=%d\n%s.expires=%lld\n%s.app_id=%s\n%s.app_secret=%s\n", name, a->kbps, name, (long long)a->expires,
        name, app->id, name, app->secret);
    for (size_t i = 0; i < FIELDS; i++) {
      const char *value = (const char *)a + fields[i].offset;
      if (strpbrk(value, "\r\n")) return 0;
      ADD("%s.%s=%s\n", name, fields[i].name, value);
    }
  }
  ADD("end\n");
#undef ADD
  return n;
}

int store_load(const char *dir, settings *s) {
  char path[256], bad[256], key[256];
  snprintf(path, sizeof(path), "%s/settings", dir);
  snprintf(bad, sizeof(bad), "%s/settings.bad", dir);
  snprintf(key, sizeof(key), KEY_FILE, dir);
  store_defaults(s);
  FILE *f = fopen(path, "r");
  if (!f) return 1;
  uint8_t *data = calloc(1, MAX_FILE + 1);
  if (!data) { fclose(f); return 1; }
  size_t n = fread(data, 1, MAX_FILE, f), front = sizeof(MARK) - 1 + VAULT_HEAD;
  fclose(f);
  int sealed = n > front && !memcmp(data, MARK, sizeof(MARK) - 1), failed;
  if (sealed) failed = vault_open(key, data + sizeof(MARK) - 1, data + front, n - front) || from_text(s, (char *)data + front);
  else failed = from_text(s, (char *)data);
  mbedtls_platform_zeroize(data, MAX_FILE);
  free(data);
  if (failed) {
    rename(path, bad);
    store_defaults(s);
    return 1;
  }
  /* The first version didn't encrypt. */
  if (!sealed && store_save(dir, s)) LOG("saved settings could not be encrypted");
  return 0;
}

void store_drop_damaged(const char *dir) {
  char bad[256];
  snprintf(bad, sizeof(bad), "%s/settings.bad", dir);
  unlink(bad);
}

int store_save(const char *dir, const settings *s) {
  char path[256], part[256], key[256];
  uint8_t head[VAULT_HEAD];
  snprintf(path, sizeof(path), "%s/settings", dir);
  snprintf(part, sizeof(part), "%s/settings.new", dir);
  snprintf(key, sizeof(key), KEY_FILE, dir);
  char *text = malloc(MAX_TEXT);
  if (!text) return -1;
  size_t n = to_text(s, text);
  int fd = -1, failed = !n || (mkdir(dir, 0700) && errno != EEXIST) || vault_seal(key, head, (uint8_t *)text, n);
  if (!failed) {
    unlink(part);
    fd = open(part, O_WRONLY | O_CREAT | O_EXCL, 0600);
  }
  if (fd < 0) failed = 1;
  else {
    failed = write(fd, MARK, sizeof(MARK) - 1) != sizeof(MARK) - 1 || write(fd, head, sizeof(head)) != sizeof(head) ||
             write(fd, text, n) != (ssize_t)n || fsync(fd);
    failed |= close(fd) != 0;
    if (failed || rename(part, path)) { unlink(part); failed = 1; }
  }
  mbedtls_platform_zeroize(text, MAX_TEXT);
  free(text);
  return failed ? -1 : 0;
}

int clean_key(const char *in, char *out, size_t cap) {
  while (*in && (unsigned char)*in <= ' ') in++;
  size_t n = strlen(in);
  while (n && (unsigned char)in[n - 1] <= ' ') n--;
  if (!n || n >= cap) return -1;
  for (size_t i = 0; i < n; i++)
    if (in[i] <= ' ' || in[i] > '~') return -1;
  memcpy(out, in, n);
  out[n] = 0;
  return 0;
}

int clean_url(const char *in, char *out, size_t cap) {
  if (clean_key(in, out, cap) || strncasecmp(out, "rtmps://", 8)) return -1;
  memcpy(out, "rtmps", 5);
  char *host = out + 8;
  size_t n = strlen(out);
  while (n > 8 && out[n - 1] == '/') out[--n] = 0;
  size_t host_len = strcspn(host, "/:");
  size_t address_len = strcspn(host, "/");
  if (!host_len || memchr(host, '@', address_len)) return -1;
  if (host[host_len] == ':') {
    char *end;
    long port = strtol(host + host_len + 1, &end, 10);
    if (end != host + address_len || port < 1 || port > 65535) return -1;
  }
  if (!host[address_len]) { /* no path: every platform here uses /app */
    if (n + 5 > cap) return -1;
    strcpy(out + n, "/app");
  }
  return 0;
}
