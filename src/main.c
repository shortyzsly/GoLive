/* SPDX-License-Identifier: GPL-3.0-or-later
 * Start-up, notifications, and starting capture processes. */
#include "capture_elf.h" /* build/capture.elf and build/helper.elf, embedded by the build */
#include "effects.h"
#include "helper_elf.h"
#include "install.h"
#include "log.h"
#include "session.h"
#include "web.h"
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define LOADER_PORT 9021
#define LOADER_TRIES 3
#define QUIT_SECONDS 20 /* for the platform to be told that the stream ended */

#ifdef __PROSPERO__
#include <ps5/kernel.h>

typedef struct { char unused[45]; char message[3075]; } notify_request;
int sceKernelSendNotificationRequest(int, notify_request *, size_t, int);

static void notify(const char *text) {
  notify_request r = {0};
  snprintf(r.message, sizeof(r.message), "%s", text);
  sceKernelSendNotificationRequest(0, &r, sizeof(r), 0);
}

/* Loaded here rather than linked: when a linked library can't be loaded, the SDK
 * ends the payload before main() runs, and nobody finds out why. */
static struct {
  int (*tile_init)(void), (*tile_all)(void *);
  int (*user_init)(void *), (*browser)(const char *, void *);
  int (*big_app)(void), (*app_title)(uint32_t, char *);
} sys;

static void load_system(void) {
  void *user = dlopen("libSceUserService.sprx", RTLD_LAZY);
  void *service = dlopen("libSceSystemService.sprx", RTLD_LAZY);
  void *tile = dlopen("libSceAppInstUtil.sprx", RTLD_LAZY);
  if (user) sys.user_init = (int (*)(void *))dlsym(user, "sceUserServiceInitialize");
  if (service) {
    sys.browser = (int (*)(const char *, void *))dlsym(service, "sceSystemServiceLaunchWebBrowser");
    sys.big_app = (int (*)(void))dlsym(service, "sceLncUtilGetAppIdOfRunningBigApp");
    sys.app_title = (int (*)(uint32_t, char *))dlsym(service, "sceLncUtilGetAppTitleId");
  }
  if (tile) {
    sys.tile_init = (int (*)(void))dlsym(tile, "sceAppInstUtilInitialize");
    sys.tile_all = (int (*)(void *))dlsym(tile, "sceAppInstUtilAppInstallAll");
  }
  if (sys.user_init) sys.user_init(NULL);
}

static int open_browser(const char *url) { return sys.browser ? sys.browser(url, NULL) : -1; }

/* The title ID only tells a game from the PS5's own apps. It isn't kept or logged. */
int game_open(void) {
  char title[64] = "";
  if (!sys.big_app) return -1;
  int id = sys.big_app();
  if (id <= 0) return 0;
  return !sys.app_title || sys.app_title((uint32_t)id, title) || strncmp(title, "NPXS", 4) != 0;
}

int tile_register(const char *id, const char *app_root) {
  int (*install_one)(const char *, const char *, void *) = NULL;
  uint32_t handle;
  char root[128];
  if (!sys.tile_init) return -1;
  kernel_set_ucred_authid(-1, 0x4801000000000013L); /* may install apps */
  int err = sys.tile_init();
  if (err) return err;
  /* sceAppInstUtilAppInstallTitleDir, which older systems don't have */
  if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
    install_one = (int (*)(const char *, const char *, void *))kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
  if (!install_one) return sys.tile_all ? sys.tile_all(NULL) : -1;
  snprintf(root, sizeof(root), "%s/", app_root);
  return install_one(id, root, NULL);
}

static const char *place(const char *path) { return path; }
static int port(const char *name, int usual) { (void)name; return usual; }

#else /* the Mac test build, kept inside a folder and ports the test chooses */
static void notify(const char *text) { printf("notify: %s\n", text); fflush(stdout); }
static void load_system(void) {}
static int open_browser(const char *url) { printf("browser: %s\n", url); fflush(stdout); return 0; }
int game_open(void) { return 1; }
int tile_register(const char *id, const char *app_root) { (void)id; (void)app_root; return 0; }
static const char *place(const char *path) {
  static char out[4][256];
  static int n;
  char *p = out[n++ % 4];
  snprintf(p, sizeof(out[0]), "%s%s", getenv("GOLIVE_TEST_ROOT"), strrchr(path, '/'));
  return p;
}
static int port(const char *name, int usual) { const char *v = getenv(name); return v ? atoi(v) : usual; }
#endif

/* Hands a program to the ELF loader, which runs it as a new process. */
static int launch_once(const unsigned char *elf, size_t len) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port("GOLIVE_TEST_LOADER", LOADER_PORT))};
  struct timeval limit = {.tv_sec = 5};
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
  int bad = connect(fd, (struct sockaddr *)&a, sizeof(a));
  for (size_t sent = 0; !bad && sent < len;) {
    ssize_t n = write(fd, elf + sent, len - sent);
    if (n <= 0) bad = 1;
    else sent += (size_t)n;
  }
  if (!bad) shutdown(fd, SHUT_WR);
  close(fd);
  return bad ? -1 : 0;
}

static int launch(const unsigned char *elf, size_t len) {
  for (int i = 0; i < LOADER_TRIES; i++) {
    if (i) sleep(1);
    if (!launch_once(elf, len)) return 0;
  }
  return -1;
}
int capture_launch(void) { return launch(capture_elf, capture_elf_len); }
int helper_launch(void) { return launch(helper_elf, helper_elf_len); }

/* The page is usually behind a game, so changes are shown as notifications. */
static void announce(live_state before, const live_status *now) {
  static const char *const names[] = {[TWITCH] = "Twitch", [YOUTUBE] = "YouTube", [KICK] = "Kick"};
  const char *name = names[now->where];
  char text[256];
  switch (now->state) {
    case WAITING_GAME: snprintf(text, sizeof(text), "Ready to stream to %s. It starts when a game is open.", name); break;
    case LIVE: snprintf(text, sizeof(text), before == RECONNECTING ? "Live on %s again" : "Live on %s", name); break;
    case RECONNECTING: snprintf(text, sizeof(text), "Lost the connection to %s. Trying again.", name); break;
    case IDLE: snprintf(text, sizeof(text), "The stream has ended"); break;
    case FAILED: snprintf(text, sizeof(text), "%s", now->message); break;
    default: return;
  }
  notify(text);
}

static void open_page(void) {
  if (open_browser(TILE_LINK)) notify("GoLive couldn't open its page. Open " TILE_LINK " in the PS5's browser.");
}

/* Whether the copy that has the page's port still answers. */
static int other_copy_answers(int at) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)at)};
  struct timeval limit = {.tv_sec = 4};
  static const char ask[] = "GET /alive HTTP/1.1\r\n\r\n";
  char answer;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 1;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
  int yes = !connect(fd, (struct sockaddr *)&a, sizeof(a)) && write(fd, ask, sizeof(ask) - 1) > 0 && read(fd, &answer, 1) == 1;
  close(fd);
  return yes;
}

int main(void) {
  char text[256];
  int waited = 0;
  signal(SIGPIPE, SIG_IGN);
  notify("GoLive is starting.");
  load_system();
  if (web_start(port("GOLIVE_TEST_WEB", WEB_PORT), place(GOLIVE_DATA_DIR))) {
    if (other_copy_answers(port("GOLIVE_TEST_WEB", WEB_PORT))) {
      notify("GoLive is already running.");
      open_page();
    } else notify("An earlier copy of GoLive is stuck, so this one can't start. Restart the PS5, then send it again.");
    return 1;
  }
  open_page();
  switch (install_tile(place("/user/app"), place("/user/appmeta"))) {
    case TILE_NEW: notify("GoLive is ready. It's on your home screen."); break;
    case TILE_PRESENT: notify("GoLive is ready. Open it from the home screen."); break;
    case TILE_CONFLICT: notify("GoLive is ready, but another app uses its home screen place. Open " TILE_LINK " in the browser."); break;
    case TILE_ERROR:
      snprintf(text, sizeof(text), "GoLive is ready, but its home screen tile couldn't be added (error 0x%x). Open " TILE_LINK
               " in the browser.", (unsigned)tile_error);
      notify(text);
      break;
  }
  for (live_state last = IDLE;;) {
    live_status now;
    usleep(250000);
    session_status(&now);
    if (now.state == CAPTURE_RESTART) now.state = LIVE; /* every game switch does this */
    if (now.state != last) announce(last, &now);
    last = now.state;
    if (!web_quit()) continue;
    if (!waited) alarm(QUIT_SECONDS + 10); /* ends this process whatever happens */
    if (++waited < QUIT_SECONDS * 4 && now.state != IDLE && now.state != FAILED) continue;
    /* The effects helper ends by itself once this process is gone. */
    notify("GoLive has quit. Send the payload again to use it.");
    /* Returning would unload the system libraries under threads that still use
     * them. The process could then hang, keeping the page's port. */
    _exit(0);
  }
}
