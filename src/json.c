/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *space(const char *p) { return p + strspn(p, " \t\r\n"); }

/* Four hex digits, or -1. */
static int hex4(const char *p) {
  int v = 0;
  for (int i = 0; i < 4; i++) {
    const char *digits = "0123456789abcdef", *d;
    char c = p[i] >= 'A' && p[i] <= 'F' ? (char)(p[i] + 32) : p[i];
    if (!c || !(d = strchr(digits, c))) return -1;
    v = v * 16 + (int)(d - digits);
  }
  return v;
}

/* Reads the string at p (on its opening quote). Returns what follows it, or
 * NULL when it is malformed or does not fit. `out` may be NULL to skip it. */
static const char *string(const char *p, char *out, size_t cap) {
  size_t n = 0;
  for (p++; *p != '"';) {
    char b[4];
    size_t len = 1;
    if ((unsigned char)*p < ' ') return NULL; /* includes the end of the text */
    if (*p != '\\') b[0] = *p++;
    else {
      static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
      const char *e = p[1] ? strchr(from, p[1]) : NULL;
      if (e) { b[0] = to[e - from]; p += 2; }
      else {
        int c = p[1] == 'u' ? hex4(p + 2) : -1;
        if (c <= 0 || (c >= 0xdc00 && c < 0xe000)) return NULL;
        p += 6;
        if (c >= 0xd800 && c < 0xdc00) {
          int low = p[0] == '\\' && p[1] == 'u' ? hex4(p + 2) : -1;
          if (low < 0xdc00 || low >= 0xe000) return NULL;
          c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
          p += 6;
        }
        if (c < 0x80) b[0] = (char)c;
        else {
          len = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
          static const int lead[] = {0, 0, 0xc0, 0xe0, 0xf0};
          for (size_t i = len - 1; i; i--, c >>= 6) b[i] = (char)(0x80 | (c & 0x3f));
          b[0] = (char)(lead[len] | c);
        }
      }
    }
    if (out) {
      if (n + len >= cap) return NULL;
      memcpy(out + n, b, len);
    }
    n += len;
  }
  if (out) out[n] = 0;
  return p + 1;
}

/* What follows the value at p, or NULL. Counts brackets, so depth is no risk. */
static const char *skip(const char *p) {
  size_t depth = 0;
  do {
    p = space(p);
    if (*p == '"') p = string(p, NULL, 0);
    else if (*p == '{' || *p == '[') { depth++; p++; }
    else if (*p == '}' || *p == ']') { if (!depth) return NULL; depth--; p++; }
    else if (*p == ',' || *p == ':') { if (!depth) return NULL; p++; }
    else { size_t n = strcspn(p, ",:{}[]\" \t\r\n"); if (!n) return NULL; p += n; }
  } while (p && depth);
  return p;
}

int json_get(const char *p, const char *path, char *out, size_t cap) {
  *out = 0;
  p = space(p);
  while (*path) {
    size_t len = strcspn(path, ".");
    char name[64];
    if (len >= sizeof(name)) return -1;
    memcpy(name, path, len);
    name[len] = 0;
    path += len + (path[len] == '.');
    int object = *p == '{';
    if (!object && *p != '[') return -1;
    char *end;
    unsigned long want = strtoul(name, &end, 10), i = 0;
    if (!object && (end == name || *end)) return -1;
    for (p = space(p + 1);; i++) {
      int found = !object && i == want;
      if (object) {
        char key[64];
        if (*p != '"') return -1;
        const char *after = string(p, key, sizeof(key));
        found = after && !strcmp(key, name);
        if (!after) after = string(p, NULL, 0); /* a longer name than any we look for */
        if (!after || *(p = space(after)) != ':') return -1;
        p = space(p + 1);
      }
      if (found) break;
      if (!(p = skip(p)) || *(p = space(p)) != ',') return -1;
      p = space(p + 1);
    }
  }
  if (*p == '"') {
    if (string(p, out, cap)) return 0;
    *out = 0;
    return -1;
  }
  size_t n = strcspn(p, ",:{}[]\" \t\r\n");
  if (!n || !p[n] || n >= cap) return -1; /* nothing there, or cut short */
  memcpy(out, p, n);
  out[n] = 0;
  return 0;
}

int json_quote(const char *text, char *out, size_t cap) {
  size_t n = strlen(out);
  if (n + 3 > cap) return -1;
  out[n++] = '"';
  for (; *text; text++) {
    unsigned char c = (unsigned char)*text;
    if (n + 8 > cap) { out[n] = 0; return -1; }
    if (c < ' ') n += (size_t)snprintf(out + n, 7, "\\u%04x", c);
    else {
      if (c == '"' || c == '\\') out[n++] = '\\';
      out[n++] = (char)c;
    }
  }
  out[n++] = '"';
  out[n] = 0;
  return 0;
}
