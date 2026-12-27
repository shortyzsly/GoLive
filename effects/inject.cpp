/* SPDX-License-Identifier: GPL-3.0-or-later
 * What the effects helper needs from the PS5. The loading steps follow Common
 * FPS for PS5 by porhe911 and ps5-hud-dualsense-overlay by erickdavestech. */
#include "console.h"
#include "renderer_elf.h" /* the renderer, embedded by the build */
#include "shellui/renderer.hpp"
#include "shellui/shellui_hook_controller.hpp"
#include "shellui/stable_shellui_injector.hpp"
#include "wire.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

using namespace common_fps;
using namespace common_fps::ps5;

extern "C" intptr_t commonfps_stable_resolve(pid_t pid, const char *name);

/* 1 a game is open, 0 none, -1 can't tell. The title ID isn't kept. */
int console_game_open(void) {
  static int (*big_app)(void), (*app_title)(uint32_t, char *);
  static bool loaded;
  if (!loaded) {
    loaded = true;
    if (void *service = dlopen("libSceSystemService.sprx", RTLD_LAZY)) {
      big_app = (int (*)(void))dlsym(service, "sceLncUtilGetAppIdOfRunningBigApp");
      app_title = (int (*)(uint32_t, char *))dlsym(service, "sceLncUtilGetAppTitleId");
    }
  }
  if (!big_app || !app_title) return -1;
  char title[64] = "";
  int id = big_app();
  return id > 0 && !app_title((uint32_t)id, title) && strncmp(title, "NPXS", 4) != 0;
}

/* The interface's process, or -1. The PS5's records differ from the open headers. */
pid_t console_interface(void) {
  int mib[4] = {1, 14, 8, 0}; /* kern.proc.proc */
  const size_t PID = 72, NAME = 447;
  static const char name[] = "SceShellUI";
  size_t size = 0;
  pid_t found = -1;
  if (syscall(202, mib, 4, nullptr, &size, nullptr, 0) || !size) return -1;
  size += size / 4 + 4096;
  uint8_t *all = (uint8_t *)malloc(size);
  if (all && !syscall(202, mib, 4, all, &size, nullptr, 0))
    for (size_t at = 0; at + sizeof(int) <= size && found < 0;) {
      int n;
      memcpy(&n, all + at, sizeof(n));
      if (n <= 0 || (size_t)n > size - at) break;
      if ((size_t)n >= NAME + sizeof(name) && !memcmp(all + at + NAME, name, sizeof(name))) memcpy(&found, all + at + PID, sizeof(found));
      at += (size_t)n;
    }
  free(all);
  return found;
}

/* A file holding "<pid> <text>", written by a renderer. True when it is about `pid`. */
static bool read_record(const char *path, pid_t pid, char text[48]) {
  FILE *f = fopen(path, "r");
  int written = -1;
  if (text) *text = 0;
  if (!f) return false;
  char ignored[48] = "";
  int n = fscanf(f, "%d %47s", &written, text ? text : ignored);
  fclose(f);
  return n >= 1 && written == pid;
}

int console_renderer(pid_t pid) {
  char version[48], ours[8];
  snprintf(ours, sizeof(ours), "v%d", FX_VERSION);
  if (read_record(kMarkerPath, pid, version)) return strcmp(version, ours) ? 2 : 1;
  /* the overlay test, and the FPS overlay this loader comes from */
  return read_record("/system_tmp/golive_overlay.pid", pid, nullptr) || read_record("/system_tmp/hudoverlay_shellui.pid", pid, nullptr) ? 2 : 0;
}

uint64_t console_symbol(pid_t pid, const char *name) { return (uint64_t)commonfps_stable_resolve(pid, name); }

const char *console_load(pid_t pid) {
  static char stage[48], failed[48];
  clear_shellui_hook_protocol_files();
  unlink(kStagePath);
  StableInjectionResult r = inject_shellui_stable(pid, renderer_elf, renderer_elf_len);
  if (!r.auth_changed) return "permission";
  if (!r.attached) return "attach";
  if (r.imports_unresolved) {
    snprintf(stage, sizeof(stage), "missing %.38s", r.first_unresolved ? r.first_unresolved : "function");
    return stage;
  }
  if (!r.elf_loaded) return "load";
  if (!r.pthread_create_ok) return "start";
  if (!r.auth_restored) return "permission restore";
  for (int i = 0; i < 4500; i++, usleep(20000)) { /* 90 seconds */
    ShellUiHookPatchReport report{};
    if (poll_and_apply_shellui_hook(pid, report) == ShellUiHookPollResult::Failed) {
      /* The renderer tries a second way by itself, so this isn't the end yet. */
      if (report.status != ShellUiHookStatus::UnsupportedFirmware) snprintf(failed, sizeof(failed), "patch %d", (int)report.status);
      else if (report.probe || report.main_thread_guard) return "this system version isn't supported";
    }
    if (read_record(kStagePath, pid, stage)) {
      if (!strcmp(stage, "ready")) return nullptr;
    }
    if (i % 50 == 49 && console_interface() != pid) return "the interface restarted";
  }
  return *failed ? failed : *stage ? stage : "no answer";
}

