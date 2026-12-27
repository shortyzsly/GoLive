/* SPDX-License-Identifier: GPL-3.0-or-later
 * Account login for Twitch and YouTube, and getting them ready to go live. */
#ifndef GOLIVE_ACCOUNTS_H
#define GOLIVE_ACCOUNTS_H

#include "store.h"

typedef struct {
  char device[512], user_code[32], url[256];
  int interval, expires_in; /* seconds */
} login;

enum { LOGIN_DONE, LOGIN_WAIT, LOGIN_SLOWER, LOGIN_EXPIRED, LOGIN_DENIED, LOGIN_ERROR };
enum { READY, NEED_LOGIN, LIVE_NOT_ENABLED, NOT_READY };

/* Called as soon as an account changes: Twitch's refresh tokens work once, so
 * losing a new one would mean logging in again. */
typedef void (*account_changed)(platform p, const account *a, void *arg);

int login_available(platform p, const app_ids *app); /* 0 until the app's ID has been entered */
int login_start(platform p, const app_ids *app, login *l);       /* 0 or -1 */
int login_poll(platform p, const app_ids *app, login *l, account *a); /* SLOWER has already lengthened interval */

/* Fills in the address and key to publish to. For YouTube it also creates the
 * broadcast. A pasted key is always READY. */
int account_prepare(platform p, const app_ids *app, account *a, int privacy, int kids, account_changed changed, void *arg,
                    const volatile int *stop);
int account_revoke(platform p, const app_ids *app, const account *a); /* 0 or -1 */

#endif
