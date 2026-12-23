/* SPDX-License-Identifier: GPL-3.0-or-later */
#undef NDEBUG
#include "../src/install.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[64], app[96], meta[96];
static int registered, refuse;

int tile_register(const char *id, const char *app_root) {
  assert(!strcmp(id, TILE_ID) && !strcmp(app_root, app));
  registered++;
  return refuse;
}

static char *in(const char *base, const char *name) {
  static char path[4][256];
  static int n;
  char *p = path[n++ % 4];
  snprintf(p, sizeof(path[0]), "%s/" TILE_ID "/%s", base, name);
  return p;
}
static void put(const char *path, const char *text) {
  FILE *f = fopen(path, "w");
  assert(f && fputs(text, f) >= 0 && !fclose(f));
}
static size_t get(const char *path, char *out, size_t cap) {
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  size_t n = fread(out, 1, cap - 1, f);
  out[n] = 0;
  fclose(f);
  return n;
}
static void fresh(void) {
  strcpy(root, "/tmp/golive-tile-XXXXXX");
  assert(mkdtemp(root));
  snprintf(app, sizeof(app), "%s/app", root);
  snprintf(meta, sizeof(meta), "%s/appmeta", root);
  assert(!mkdir(app, 0755) && !mkdir(meta, 0755));
  registered = refuse = 0;
}
static void done(void) {
  char cmd[96];
  snprintf(cmd, sizeof(cmd), "rm -r '%s'", root);
  assert(!strncmp(root, "/tmp/golive-tile-", 17) && !system(cmd));
}

int main(void) {
  char text[4096];

  /* First run */
  fresh();
  assert(install_tile(app, meta) == TILE_NEW && registered == 1);
  assert(get(in(app, "sce_sys/param.json"), text, sizeof(text)));
  assert(strstr(text, "\"" TILE_ID "\"") && strstr(text, "\"" TILE_LINK "\"") && strstr(text, "\"GoLive\""));
  assert(get(in(app, "sce_sys/icon0.png"), text, sizeof(text)) > 100 && !memcmp(text, "\x89PNG", 4));

  /* The system copies the description here once the tile exists */
  assert(!mkdir(in(meta, ""), 0755));
  get(in(app, "sce_sys/param.json"), text, sizeof(text));
  put(in(meta, "param.json"), text);
  put(in(app, "sce_sys/icon0.png"), "untouched");
  assert(install_tile(app, meta) == TILE_PRESENT && registered == 1);
  assert(get(in(app, "sce_sys/icon0.png"), text, sizeof(text)) == 9);
  done();

  /* Someone else's app, in each place it can be found */
  const char *other = "{\"titleId\":\"" TILE_ID "\",\"deeplinkUri\":\"http://127.0.0.1:94700\"}";
  for (int where = 0; where < 3; where++) {
    fresh();
    assert(!mkdir(in(app, ""), 0755) && !mkdir(in(app, "sce_sys"), 0755) && !mkdir(in(meta, ""), 0755));
    const char *path = where == 0 ? in(meta, "param.json") : where == 1 ? in(app, "param.json") : in(app, "sce_sys/param.json");
    put(path, where == 1 ? "not even json" : other);
    assert(install_tile(app, meta) == TILE_CONFLICT && !registered);
    assert(get(path, text, sizeof(text)) && !strcmp(text, where == 1 ? "not even json" : other));
    assert(access(in(app, "sce_sys/icon0.png"), F_OK));
    done();
  }

  /* An app folder with no description is not ours either */
  fresh();
  assert(!mkdir(in(app, ""), 0755));
  put(in(app, "eboot.bin"), "x");
  assert(install_tile(app, meta) == TILE_CONFLICT && !registered);
  done();

  /* A refused install is tried again next time */
  fresh();
  refuse = 5;
  assert(install_tile(app, meta) == TILE_ERROR && tile_error == 5);
  refuse = 0;
  assert(install_tile(app, meta) == TILE_NEW && registered == 2);
  done();

  /* No room, or nowhere to write */
  fresh();
  assert(install_tile("/nonexistent", meta) == TILE_ERROR && tile_error == ENOENT && !registered);
  done();
  puts("install: ok");
  return 0;
}
