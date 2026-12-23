/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GOLIVE_HTTPS_H
#define GOLIVE_HTTPS_H

#include <stddef.h>

typedef struct {
  const char *method, *url;
  const char *bearer;       /* access token, or NULL */
  const char *client_id;    /* sent as Client-Id (Twitch), or NULL */
  const char *type, *body;  /* or NULL */
  const volatile int *stop; /* see tls_connect; or NULL */
} https_call;

/* HTTP status, or a NET_ error. `reply` always ends up a valid string. */
int https_request(const https_call *c, char *reply, size_t cap);

/* Append name=value to a form body, escaped. 0 or -1 when it does not fit. */
int form_add(char *body, size_t cap, const char *name, const char *value);

#endif
