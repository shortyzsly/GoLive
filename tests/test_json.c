/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/json.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int is(const char *json, const char *path, const char *want) {
  char out[64];
  return !json_get(json, path, out, sizeof(out)) && !strcmp(out, want);
}
static int none(const char *json, const char *path) {
  char out[64];
  return json_get(json, path, out, sizeof(out)) == -1 && !out[0];
}

int main(void) {
  const char *j = " {\"skip\":{\"a\":[1,{\"stream_key\":\"no\"},\"}]\"]}, \"data\" : [ {\"x\":1}, "
                  "{\"stream_key\":\"live_1\",\"n\":-12.5,\"t\":true,\"z\":null} ],\"e\":\"\"}";
  assert(is(j, "data.1.stream_key", "live_1"));
  assert(is(j, "data.1.n", "-12.5") && is(j, "data.1.t", "true") && is(j, "data.1.z", "null"));
  assert(is(j, "skip.a.2", "}]") && is(j, "e", ""));
  assert(none(j, "data.2.stream_key") && none(j, "data.0.stream_key") && none(j, "stream_key"));
  assert(none(j, "data") && none(j, "data.x") && none(j, "e.f"));

  assert(is("{\"a\":\"q\\\"\\\\\\/\\n\\u0041\\u00e9\\ud83d\\ude00\"}", "a", "q\"\\/\nA\xc3\xa9\xf0\x9f\x98\x80"));
  assert(none("{\"a\":\"\\ud83d\"}", "a") && none("{\"a\":\"\\u00\"}", "a") && none("{\"a\":\"\\u0000\"}", "a"));

  const char *whole = "{\"a\":{\"b\":\"value\"}}";
  for (size_t n = 0; n < strlen(whole) - 2; n++) { /* cut short anywhere */
    char part[64];
    memcpy(part, whole, n); part[n] = 0;
    assert(none(part, "a.b"));
  }
  char tiny[5];
  assert(json_get(whole, "a.b", tiny, sizeof(tiny)) == -1);
  char deep[5000];
  memset(deep, '[', sizeof(deep) - 1); deep[sizeof(deep) - 1] = 0;
  assert(none(deep, "0.0"));

  char out[64] = "x:";
  assert(!json_quote("a\"b\\\n\x01", out, sizeof(out)) && !strcmp(out, "x:\"a\\\"b\\\\\\u000a\\u0001\""));
  assert(json_quote("too long", tiny, (tiny[0] = 0, sizeof(tiny))) == -1);
  puts("json: ok");
}
