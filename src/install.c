/* SPDX-License-Identifier: GPL-3.0-or-later
 * Follows the Homebrew Launcher's way of adding a tile:
 * https://github.com/ps5-payload-dev/websrv (src/ps5/sys.c) */
#include "install.h"
#include "icon.h" /* assets/, embedded by the build */
#include "json.h"
#include "log.h"
#include "param.h"
#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATH 256

int tile_error;

static void path_to(char *out, const char *root, const char *name) { snprintf(out, PATH, "%s/" TILE_ID "%s", root, name); }

/* 1 ours, 0 someone else's, -1 no such file */
static int is_ours(const char *path) {
  char text[4096], link[256];
  FILE *f = fopen(path, "r");
  if (!f) return errno == ENOENT ? -1 : 0;
  size_t n = fread(text, 1, sizeof(text) - 1, f);
  fclose(f);
  text[n] = 0;
  return !json_get(text, "deeplinkUri", link, sizeof(link)) && !strcmp(link, TILE_LINK);
}

/* Someone else's files, as opposed to an install of ours that was cut short. */
static int holds_other_files(const char *folder) {
  DIR *d = opendir(folder);
  int found = 0;
  if (!d) return 0;
  for (struct dirent *e; (e = readdir(d));)
    if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && strcmp(e->d_name, "sce_sys")) found = 1;
  closedir(d);
  return found;
}

static int write_file(const char *path, const void *data, size_t len) {
  char part[PATH + 8];
  snprintf(part, sizeof(part), "%s.part", path);
  FILE *f = fopen(part, "w");
  if (!f) return -1;
  int bad = fwrite(data, 1, len, f) != len;
  if (fclose(f) || bad || rename(part, path)) { unlink(part); return -1; }
  return 0;
}

tile_result install_tile(const char *app_root, const char *meta_root) {
  char installed[PATH], copied[PATH], param[PATH], icon[PATH], folder[PATH], sys[PATH];
  path_to(installed, meta_root, "/param.json");
  path_to(copied, app_root, "/param.json");
  path_to(param, app_root, "/sce_sys/param.json");
  path_to(icon, app_root, "/sce_sys/icon0.png");
  path_to(folder, app_root, "");
  path_to(sys, app_root, "/sce_sys");

  int meta = is_ours(installed), app = is_ours(copied), source = is_ours(param);
  if (!meta || !app || !source) return TILE_CONFLICT;
  if (meta > 0 || app > 0) return TILE_PRESENT;
  if (source < 0 && holds_other_files(folder)) return TILE_CONFLICT;

  if ((mkdir(folder, 0755) && errno != EEXIST) || (mkdir(sys, 0755) && errno != EEXIST) ||
      write_file(icon, icon_png, icon_png_len) || write_file(param, param_json, param_json_len)) {
    tile_error = errno;
    LOG("tile: files could not be written: %d", tile_error);
    return TILE_ERROR;
  }
  int err = tile_error = tile_register(TILE_ID, app_root);
  if (err) LOG("tile: install failed 0x%x", (unsigned)err);
  return err ? TILE_ERROR : TILE_NEW;
}
