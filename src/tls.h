/* SPDX-License-Identifier: GPL-3.0-or-later
 * Encrypted connections. The server's certificate and name are always checked. */
#ifndef GOLIVE_TLS_H
#define GOLIVE_TLS_H

#include <stddef.h>

enum { NET_DNS = -101, NET_CONNECT, NET_CERT, NET_CLOCK, NET_IO, NET_STOPPED,
       RTMP_REFUSED, RTMP_PROTOCOL };

typedef struct tls tls;

/* `stop`, when not NULL, ends any wait soon after it becomes nonzero. */
tls *tls_connect(const char *host, int port, int timeout_ms, const volatile int *stop, int *err);
int  tls_write(tls *t, const void *data, size_t len);  /* 0 once everything is sent, or NET_ error */
int  tls_read(tls *t, void *buf, size_t cap);          /* bytes, 0 at the end, or NET_ error */
int  tls_readable(tls *t);                             /* 1 when tls_read has something to report */
void tls_close(tls *t);

#endif
