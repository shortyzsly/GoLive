/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "accounts.h"
#include "https.h"
#include "json.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FORM "application/x-www-form-urlencoded"
#define REPLY 32768
#define REFRESH_EARLY 300 /* seconds */
#define YT "https://youtube.googleapis.com/youtube/v3/"

static const struct {
  const char *scope_name, *scope;
  const char *device, *token, *revoke, *link, *problem; /* last two: reply fields */
} apps[] = {
  [TWITCH] = {"scopes", "channel:read:stream_key", "https://id.twitch.tv/oauth2/device",
              "https://id.twitch.tv/oauth2/token", "https://id.twitch.tv/oauth2/revoke", "verification_uri", "message"},
  [YOUTUBE] = {"scope", "https://www.googleapis.com/auth/youtube",
               "https://oauth2.googleapis.com/device/code", "https://oauth2.googleapis.com/token",
               "https://oauth2.googleapis.com/revoke", "verification_url", "error"},
};

int login_available(platform p, const app_ids *app) {
  return p != KICK && *app->id && (p == TWITCH || *app->secret);
}

static int post_form(const char *url, const char *form, char *reply) {
  https_call c = {.method = "POST", .url = url, .type = FORM, .body = form};
  return https_request(&c, reply, REPLY);
}

static int number(const char *json, const char *path) {
  char text[24];
  return json_get(json, path, text, sizeof(text)) ? 0 : atoi(text);
}

int login_start(platform p, const app_ids *app, login *l) {
  char form[512] = "", *reply;
  int result = -1;
  memset(l, 0, sizeof(*l));
  if (!login_available(p, app) || !(reply = malloc(REPLY))) return -1;
  if (!form_add(form, sizeof(form), "client_id", app->id) &&
      !form_add(form, sizeof(form), apps[p].scope_name, apps[p].scope) &&
      post_form(apps[p].device, form, reply) == 200 &&
      !json_get(reply, "device_code", l->device, sizeof(l->device)) &&
      !json_get(reply, "user_code", l->user_code, sizeof(l->user_code)) &&
      !json_get(reply, apps[p].link, l->url, sizeof(l->url)) && !strncmp(l->url, "https://", 8)) {
    l->interval = number(reply, "interval");
    if (l->interval < 1) l->interval = 5;
    l->expires_in = number(reply, "expires_in");
    result = l->expires_in > 0 ? 0 : -1;
  }
  free(reply);
  return result;
}

/* Takes the tokens out of a reply. Google leaves out an unchanged refresh token. */
static int take_tokens(const char *reply, account *a) {
  char access[sizeof(a->access)], refresh[sizeof(a->refresh)];
  if (json_get(reply, "access_token", access, sizeof(access)) || !*access) return -1;
  strcpy(a->access, access);
  if (!json_get(reply, "refresh_token", refresh, sizeof(refresh)) && *refresh) strcpy(a->refresh, refresh);
  a->expires = (int64_t)time(NULL) + number(reply, "expires_in");
  return *a->refresh ? 0 : -1;
}

static int refresh(platform p, const app_ids *app, account *a, char *reply) {
  char form[8192] = "";
  if (form_add(form, sizeof(form), "client_id", app->id) ||
      (p == YOUTUBE && form_add(form, sizeof(form), "client_secret", app->secret)) ||
      form_add(form, sizeof(form), "grant_type", "refresh_token") ||
      form_add(form, sizeof(form), "refresh_token", a->refresh)) return NOT_READY;
  int status = post_form(apps[p].token, form, reply);
  if (status == 400 || status == 401) return NEED_LOGIN;
  return status == 200 && !take_tokens(reply, a) ? READY : NOT_READY;
}

typedef struct { platform p; const app_ids *app; account *a; account_changed changed; void *arg; char *reply;
                 const volatile int *stop; int refreshed; } job;

/* Not stoppable: a refresh token that was used but not replaced is lost. */
static int renew(job *j) {
  j->refreshed = 1;
  int r = refresh(j->p, j->app, j->a, j->reply);
  if (r == READY && j->changed) j->changed(j->p, j->a, j->arg);
  return r;
}

/* One request as the logged-in user: READY, or why it cannot go ahead. */
static int call(job *j, const char *method, const char *url, const char *body) {
  for (;;) {
    https_call c = {.method = method, .url = url, .bearer = j->a->access, .body = body,
                    .type = body ? "application/json" : NULL, .client_id = j->p == TWITCH ? j->app->id : NULL,
                    .stop = j->stop};
    int status = https_request(&c, j->reply, REPLY);
    if (status == 200) return READY;
    if (status == 401) {
      if (j->refreshed) return NEED_LOGIN;
      int r = renew(j);
      if (r != READY) return r;
      continue;
    }
    char reason[64];
    json_get(j->reply, "error.errors.0.reason", reason, sizeof(reason));
    LOG("%s: request failed with %d %s", platform_names[j->p], status, reason);
    return !strcmp(reason, "liveStreamingNotEnabled") || !strcmp(reason, "insufficientLivePermissions")
      ? LIVE_NOT_ENABLED : NOT_READY;
  }
}

static int fetch_name(job *j) {
  int twitch = j->p == TWITCH;
  int r = call(j, "GET", twitch ? "https://api.twitch.tv/helix/users" : YT "channels?part=snippet&mine=true", NULL);
  if (r == READY) json_get(j->reply, twitch ? "data.0.display_name" : "items.0.snippet.title", j->a->name, sizeof(j->a->name));
  for (char *c = j->a->name; *c; c++) if ((unsigned char)*c < ' ') *c = ' '; /* keeps it on one line on disk */
  return r;
}

int login_poll(platform p, const app_ids *app, login *l, account *a) {
  char form[2048] = "", why[64], *reply = malloc(REPLY);
  int result = LOGIN_ERROR;
  if (!reply) return LOGIN_ERROR;
  if (form_add(form, sizeof(form), "client_id", app->id) ||
      (p == YOUTUBE && form_add(form, sizeof(form), "client_secret", app->secret)) ||
      (p == TWITCH && form_add(form, sizeof(form), apps[p].scope_name, apps[p].scope)) ||
      form_add(form, sizeof(form), "device_code", l->device) ||
      form_add(form, sizeof(form), "grant_type", "urn:ietf:params:oauth:grant-type:device_code")) goto done;
  int status = post_form(apps[p].token, form, reply);
  json_get(reply, apps[p].problem, why, sizeof(why));
  if (status == 200) {
    account fresh = {.kbps = a->kbps};
    if (take_tokens(reply, &fresh)) goto done;
    *a = fresh;
    job j = {.p = p, .app = app, .a = a, .reply = reply, .refreshed = 1};
    fetch_name(&j); /* only for show, so the login stands without it */
    result = LOGIN_DONE;
  } else if (status < 0 || status >= 500 || !strcmp(why, "authorization_pending")) result = LOGIN_WAIT;
  else if (!strcmp(why, "slow_down")) { l->interval += 5; result = LOGIN_SLOWER; }
  else if (!strcmp(why, "access_denied")) result = LOGIN_DENIED;
  else if (!strcmp(why, "expired_token") || !strcmp(why, "invalid_grant") || !strcmp(why, "invalid device code"))
    result = LOGIN_EXPIRED;
done:
  free(reply);
  return result;
}

static int prepare_twitch(job *j) {
  char id[64], key[sizeof(j->a->key)], url[256] = "https://api.twitch.tv/helix/streams/key?";
  int r = fetch_name(j);
  if (r != READY) return r;
  char query[128] = "";
  if (json_get(j->reply, "data.0.id", id, sizeof(id)) || form_add(query, sizeof(query), "broadcaster_id", id)) return NOT_READY;
  strcat(url, query);
  if ((r = call(j, "GET", url, NULL)) != READY) return r;
  if (json_get(j->reply, "data.0.stream_key", key, sizeof(key)) || clean_key(key, j->a->key, sizeof(j->a->key))) return NOT_READY;
  strcpy(j->a->url, "rtmps://ingest.global-contribute.live-video.net/app");
  return READY;
}

/* Reads the stream at `at` in the reply ("" or "items.0.") into the account. */
static int take_stream(job *j, const char *at) {
  char path[64], id[sizeof(j->a->stream_id)], url[sizeof(j->a->url)], key[sizeof(j->a->key)];
  snprintf(path, sizeof(path), "%sid", at);
  if (json_get(j->reply, path, id, sizeof(id))) return -1;
  snprintf(path, sizeof(path), "%scdn.ingestionInfo.streamName", at);
  if (json_get(j->reply, path, key, sizeof(key)) || clean_key(key, j->a->key, sizeof(j->a->key))) return -1;
  snprintf(path, sizeof(path), "%scdn.ingestionInfo.rtmpsIngestionAddress", at);
  if (json_get(j->reply, path, url, sizeof(url)) || clean_url(url, j->a->url, sizeof(j->a->url))) return -1;
  strcpy(j->a->stream_id, id);
  return 0;
}

static int prepare_youtube(job *j, int privacy, int kids) {
  static const char *const privacies[] = {[YT_UNLISTED] = "unlisted", [YT_PUBLIC] = "public", [YT_PRIVATE] = "private"};
  char url[1024], body[512], when[32], id[128];
  int r, have = 0;
  if (*j->a->stream_id) {
    strcpy(url, YT "liveStreams?part=cdn");
    if (form_add(url, sizeof(url), "id", j->a->stream_id)) return NOT_READY;
    if ((r = call(j, "GET", url, NULL)) != READY) return r;
    have = !take_stream(j, "items.0.");
  }
  if (!have) {
    /* "variable" lets one stream serve both 720p and 1080p. */
    r = call(j, "POST", YT "liveStreams?part=snippet,cdn",
             "{\"snippet\":{\"title\":\"GoLive\"},"
             "\"cdn\":{\"frameRate\":\"variable\",\"resolution\":\"variable\",\"ingestionType\":\"rtmp\"}}");
    if (r != READY) return r;
    if (take_stream(j, "")) return NOT_READY;
  }
  time_t now = time(NULL);
  struct tm utc;
  gmtime_r(&now, &utc);
  strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &utc);
  snprintf(body, sizeof(body),
           "{\"snippet\":{\"title\":\"Live from PS5\",\"scheduledStartTime\":\"%s\"},"
           "\"status\":{\"privacyStatus\":\"%s\",\"selfDeclaredMadeForKids\":%s},"
           "\"contentDetails\":{\"enableAutoStart\":true,\"enableAutoStop\":true}}",
           when, privacies[privacy], kids ? "true" : "false");
  if ((r = call(j, "POST", YT "liveBroadcasts?part=snippet,status,contentDetails", body)) != READY) return r;
  if (json_get(j->reply, "id", id, sizeof(id))) return NOT_READY;
  strcpy(url, YT "liveBroadcasts/bind?part=id");
  if (form_add(url, sizeof(url), "id", id) || form_add(url, sizeof(url), "streamId", j->a->stream_id)) return NOT_READY;
  return call(j, "POST", url, NULL);
}

int account_prepare(platform p, const app_ids *app, account *a, int privacy, int kids, account_changed changed, void *arg,
                    const volatile int *stop) {
  if (!*a->access) return *a->key && *a->url ? READY : NEED_LOGIN;
  if (!login_available(p, app)) return NEED_LOGIN;
  job j = {.p = p, .app = app, .a = a, .changed = changed, .arg = arg, .reply = malloc(REPLY), .stop = stop};
  if (!j.reply) return NOT_READY;
  int r = a->expires < (int64_t)time(NULL) + REFRESH_EARLY ? renew(&j) : READY;
  if (r == READY) r = p == TWITCH ? prepare_twitch(&j) : prepare_youtube(&j, privacy, kids);
  if (r == READY && changed) changed(p, a, arg);
  free(j.reply);
  return r;
}

int account_revoke(platform p, const app_ids *app, const account *a) {
  char form[8192] = "", *reply;
  if (!login_available(p, app) || !*a->access || !(reply = malloc(REPLY))) return -1;
  int status = -1;
  /* Google ends the whole login only when given the refresh token. */
  if (!(p == TWITCH && form_add(form, sizeof(form), "client_id", app->id)) &&
      !form_add(form, sizeof(form), "token", p == TWITCH ? a->access : a->refresh))
    status = post_form(apps[p].revoke, form, reply);
  free(reply);
  return status == 200 ? 0 : -1;
}
