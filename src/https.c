/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "https.h"
#include "tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TIMEOUT_MS 15000
#define MAX_HEAD 16384

/* Tokens come from the network, so they must not be able to add headers. */
static int plain(const char *s) {
  for (; s && *s; s++) if (*s <= ' ' || *s > '~') return 0;
  return 1;
}

/* The value of a header in the reply's head, or NULL. */
static const char *header(const char *head, const char *name) {
  size_t n = strlen(name);
  for (const char *line = head; (line = strstr(line, "\r\n")) && line[2] != '\r';) {
    line += 2;
    if (!strncasecmp(line, name, n) && line[n] == ':') return line + n + 1 + strspn(line + n + 1, " \t");
  }
  return NULL;
}

/* 1 when the whole body is in `out`, 0 when more must be read, -1 when invalid. */
static int body(const char *head, const char *in, size_t len, char *out, size_t cap) {
  const char *chunked = header(head, "Transfer-Encoding"), *length = header(head, "Content-Length");
  char *end;
  size_t done = 0;
  *out = 0;
  if (!chunked || strncasecmp(chunked, "chunked", 7)) {
    if (!length) return !strncmp(head + 8, " 204", 4) ? 1 : -1;
    unsigned long n = strtoul(length, &end, 10);
    if (end == length || n >= cap) return -1;
    if (len < n) return 0;
    memcpy(out, in, n);
    out[n] = 0;
    return 1;
  }
  for (;;) {
    const char *line = memchr(in, '\n', len);
    if (!line) return 0;
    unsigned long n = strtoul(in, &end, 16);
    if (end == in || *in == '-' || n >= cap - done) { *out = 0; return -1; }
    len -= (size_t)(line + 1 - in);
    in = line + 1;
    if (!n) return 1;
    if (len < n + 2) { *out = 0; return 0; }
    memcpy(out + done, in, n);
    done += n;
    out[done] = 0;
    in += n + 2;
    len -= n + 2;
  }
}

int https_request(const https_call *c, char *reply, size_t cap) {
  char host[128], extra[4096] = "", *request = NULL, *in = NULL;
  size_t limit = cap * 2 + MAX_HEAD, got = 0, body_len = c->body ? strlen(c->body) : 0;
  int result = NET_IO;
  *reply = 0;
  if (strncmp(c->url, "https://", 8) || !plain(c->url) || !plain(c->bearer) || !plain(c->client_id)) return NET_IO;
  const char *path = c->url + 8 + strcspn(c->url + 8, "/");
  size_t host_len = (size_t)(path - c->url - 8);
  if (!*path || host_len >= sizeof(host)) return NET_IO;
  memcpy(host, c->url + 8, host_len);
  host[host_len] = 0;

  size_t n = 0;
#define EXTRA(...) do { if (n < sizeof(extra)) n += (size_t)snprintf(extra + n, sizeof(extra) - n, __VA_ARGS__); } while (0)
  if (c->bearer) EXTRA("Authorization: Bearer %s\r\n", c->bearer);
  if (c->client_id) EXTRA("Client-Id: %s\r\n", c->client_id);
  if (c->type) EXTRA("Content-Type: %s\r\n", c->type);
  if (c->body || !strcmp(c->method, "POST")) EXTRA("Content-Length: %zu\r\n", body_len);
#undef EXTRA
  if (n >= sizeof(extra)) return NET_IO;
  size_t request_cap = strlen(c->url) + n + body_len + 256;
  request = malloc(request_cap);
  in = malloc(limit + 1);
  if (!request || !in) goto done;
  int len = snprintf(request, request_cap, "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: GoLive\r\n"
                     "Accept: application/json\r\nConnection: close\r\n%s\r\n%s",
                     c->method, path, host, extra, c->body ? c->body : "");

  tls *t = tls_connect(host, 443, TIMEOUT_MS, c->stop, &result);
  if (!t) goto done;
  result = tls_write(t, request, (size_t)len);
  while (!result) {
    int r = got < limit ? tls_read(t, in + got, limit - got) : 0;
    if (r <= 0) { result = r ? r : NET_IO; break; } /* ended before the reply was whole */
    got += (size_t)r;
    in[got] = 0;
    char *split = strstr(in, "\r\n\r\n");
    if (!split) continue;
    int status = strncmp(in, "HTTP/1.", 7) ? 0 : atoi(in + 9);
    char after = split[4];
    split[4] = 0; /* headers only */
    if (status < 100) { result = NET_IO; break; }
    /* The copy keeps the byte that the terminator replaced. */
    char *head = strdup(in);
    split[4] = after;
    r = head ? body(head, split + 4, got - (size_t)(split + 4 - in), reply, cap) : -1;
    free(head);
    if (r) result = r > 0 ? status : NET_IO;
  }
  tls_close(t);
done:
  free(request);
  free(in);
  if (result < 0) *reply = 0;
  return result;
}

int form_add(char *out, size_t cap, const char *name, const char *value) {
  size_t n = strlen(out);
  int r = snprintf(out + n, cap - n, "%s%s=", n ? "&" : "", name);
  if (r < 0 || (size_t)r >= cap - n) return -1;
  n += (size_t)r;
  for (; *value; value++) {
    unsigned char c = (unsigned char)*value;
    if (n + 4 > cap) return -1;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("-_.~", c)) out[n++] = (char)c;
    else n += (size_t)snprintf(out + n, 4, "%%%02X", c);
  }
  out[n] = 0;
  return 0;
}
