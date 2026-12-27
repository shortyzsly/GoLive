/* SPDX-License-Identifier: GPL-3.0-or-later
 * A pretend PS5 for the helper, run by files in $FAKE_DIR: `game` exists while
 * a game is open, and `pid` holds the interface's process number. */
#include "../console.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t renderer = -1, renderer_of = -1;
static const char *file(const char *name) { static char p[2][300]; static int n; char *s = p[n++ & 1]; snprintf(s, 300, "%s/%s", getenv("FAKE_DIR"), name); return s; }
static void stop(void) { if (renderer > 0 && access(file("keep"), F_OK)) { kill(renderer, SIGKILL); waitpid(renderer, NULL, 0); } renderer = -1; }

int console_game_open(void) { return !access(file("game"), F_OK); }
pid_t console_interface(void) {
  int pid = -1;
  FILE *f = fopen(file("pid"), "r");
  if (f) { if (fscanf(f, "%d", &pid) != 1) pid = -1; fclose(f); }
  if (pid != renderer_of) stop(); /* the interface restarted: what was in it is gone */
  return pid;
}
int console_renderer(pid_t pid) { return !access(file("other"), F_OK) ? 2 : (renderer > 0 && renderer_of == pid) || !access(file("keep"), F_OK); }
const char *console_load(pid_t pid) {
  if (!access(file("refuse"), F_OK)) return "patch -5";
  FILE *log = fopen(file("loads"), "a"); fprintf(log, "%d\n", pid); fclose(log);
  unlink(file("marker"));
  atexit(stop);
  renderer_of = pid;
  if (!(renderer = fork())) { for (int fd = 3; fd < 64; fd++) close(fd); /* the real one shares nothing with the helper */ execl(getenv("FAKE_INTERFACE"), "interface", (char *)NULL); _exit(9); }
  for (int i = 0; i < 200 && access(file("marker"), F_OK); i++) usleep(20000);
  return access(file("marker"), F_OK) ? "no answer" : NULL;
}
uint64_t console_symbol(pid_t pid, const char *name) { (void)pid; (void)name; return 1; }
