/* SPDX-License-Identifier: GPL-3.0-or-later
 * Go Live Webcam Test: shows the webcam on a page that only this PS5 can open. */
#include "../../src/json.h"
#include "camera.h"
#include "webcam_page.h" /* page.html, embedded by the build */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define PORT 9475
#define PAGE "http://127.0.0.1:9475"
#define IDLE_SECONDS 60 /* the camera never stays on behind a closed page */

#ifdef __PROSPERO__
typedef struct { char unused[45]; char message[3075]; } notify_request;
int sceKernelSendNotificationRequest(int, notify_request *, size_t, int);
static void notify(const char *text) {
  static notify_request r;
  memset(&r, 0, sizeof(r));
  snprintf(r.message, sizeof(r.message), "%s", text);
  sceKernelSendNotificationRequest(0, &r, sizeof(r), 0);
}
static int open_page(void) {
  void *user = dlopen("libSceUserService.sprx", RTLD_LAZY), *service = dlopen("libSceSystemService.sprx", RTLD_LAZY);
  int (*user_init)(void *) = user ? (int (*)(void *))dlsym(user, "sceUserServiceInitialize") : NULL;
  int (*browser)(const char *, void *) = service ? (int (*)(const char *, void *))dlsym(service, "sceSystemServiceLaunchWebBrowser") : NULL;
  if (user_init) user_init(NULL);
  return browser ? browser(PAGE, NULL) : -1;
}
#else
static void notify(const char *text) { printf("notify: %s\n", text); fflush(stdout); }
static int open_page(void) { return 0; }
#endif

static int port = PORT;

static void send_all(int fd, const void *data, size_t n) {
  for (const char *p = data; n;) {
    ssize_t sent = write(fd, p, n);
    if (sent <= 0) return;
    p += sent; n -= (size_t)sent;
  }
}
static void reply(int fd, int status, const char *type, const void *body, size_t n) {
  char head[512];
  int len = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nCross-Origin-Resource-Policy: same-origin\r\nContent-Security-Policy: default-src 'none'; "
                     "style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src 'self'; connect-src 'self'; frame-ancestors 'none'\r\n\r\n",
                     status, status == 200 ? "OK" : "Error", type, n);
  send_all(fd, head, (size_t)len);
  send_all(fd, body, n);
}

static void send_status(int fd) {
  static const char *const kinds[] = {[UVC_MJPEG] = "MJPEG", [UVC_YUY2] = "YUY2", [UVC_UYVY] = "UYVY", [UVC_NV12] = "NV12"};
  camera_status s;
  char out[8192];
  camera_check();
  camera_get(&s);
  size_t n = (size_t)snprintf(out, sizeof(out), "{\"running\":%s,\"pictures\":%u,\"packets\":%u,\"empty\":%u,\"errors\":%u,\"bulk\":%s,\"failure\":%d,\"resets\":%d,\"width\":%d,\"height\":%d,\"kind\":\"%s\",\"message\":",
                              s.running ? "true" : "false", s.pictures, s.packets, s.empty, s.errors, s.bulk ? "true" : "false", s.failure, s.resets, s.mode.width, s.mode.height, kinds[s.mode.kind]);
  json_quote(s.message, out, sizeof(out));
  strcat(out, ",\"devices\":[");
  for (int i = 0; i < s.device_count; i++) {
    n = strlen(out);
    snprintf(out + n, sizeof(out) - n, "%s{\"camera\":%s,\"microphone\":%d,\"name\":", i ? "," : "", s.devices[i].camera ? "true" : "false", s.devices[i].microphone);
    json_quote(s.devices[i].name, out, sizeof(out));
    n = strlen(out);
    snprintf(out + n, sizeof(out) - n, "}");
  }
  n = strlen(out);
  snprintf(out + n, sizeof(out) - n, "]}");
  reply(fd, 200, "application/json", out, strlen(out));
}

/* 0 when the person chose to finish. */
static int answer(int fd) {
  char q[4096], host[64];
  size_t n = 0;
  struct timeval limit = {.tv_sec = 2};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
  do {
    ssize_t got = read(fd, q + n, sizeof(q) - 1 - n);
    if (got <= 0) return 1;
    n += (size_t)got;
    q[n] = 0;
  } while (!strstr(q, "\r\n\r\n") && n < sizeof(q) - 1);
  /* Only the page itself, not another web page open on the console. */
  snprintf(host, sizeof(host), "\r\nHost: 127.0.0.1:%d\r\n", port);
  int post = !strncmp(q, "POST ", 5);
  if (!strstr(q, host) || (post && !strstr(q, "\r\nX-GoLive: 1\r\n") && !strstr(q, "\r\nx-golive: 1\r\n"))) { reply(fd, 403, "text/plain", "No.", 3); return 1; }
  if (!strncmp(q, "GET / ", 6)) reply(fd, 200, "text/html; charset=utf-8", webcam_page, webcam_page_len);
  else if (!strncmp(q, "GET /status ", 12)) send_status(fd);
  else if (!strncmp(q, "GET /picture", 12)) {
    uint8_t *data = NULL;
    size_t size = camera_picture(&data);
    if (size) reply(fd, 200, data[0] == 'B' ? "image/bmp" : "image/jpeg", data, size);
    else reply(fd, 404, "text/plain", "", 0);
    free(data);
  } else if (!strncmp(q, "POST /scan ", 11)) { camera_look(); reply(fd, 200, "text/plain", "", 0); }
  else if (!strncmp(q, "POST /restart ", 14)) { camera_scan(); reply(fd, 200, "text/plain", "", 0); }
  else if (!strncmp(q, "POST /finish ", 13)) { reply(fd, 200, "text/plain", "", 0); return 0; }
  else reply(fd, 404, "text/plain", "", 0);
  return 1;
}

int main(int argc, char **argv) {
  struct sockaddr_in a = {.sin_family = AF_INET};
  int yes = 1;
#ifndef __PROSPERO__
  if (argc > 1) port = atoi(argv[1]);
#else
  (void)argc; (void)argv;
#endif
  signal(SIGPIPE, SIG_IGN);
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* the picture never leaves this console */
  int listener = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof(a)) || listen(listener, 8)) {
    notify("Go Live Webcam Test is already running.");
    open_page();
    return 1;
  }
  notify("Go Live Webcam Test is starting.");
  camera_scan();
  if (open_page()) notify("Go Live Webcam Test is ready. Open " PAGE " in the PS5's browser.");
  struct pollfd p = {.fd = listener, .events = POLLIN};
  int idle = IDLE_SECONDS;
#ifndef __PROSPERO__
  if (getenv("WEBCAM_TEST_IDLE")) idle = atoi(getenv("WEBCAM_TEST_IDLE"));
#endif
  for (int go = 1; go && poll(&p, 1, idle * 1000) > 0;) {
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) continue;
    go = answer(fd);
    close(fd);
  }
  camera_stop();
  notify("Go Live Webcam Test has finished. The webcam is off.");
  return 0;
}
