/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GOLIVE_JSON_H
#define GOLIVE_JSON_H

#include <stddef.h>

/* Read one value, e.g. json_get(reply, "data.0.stream_key", ...). Strings are
 * unescaped; numbers, true, false and null come back as written. 0 or -1. */
int json_get(const char *json, const char *path, char *out, size_t cap);

/* Append `text` as a quoted JSON string to `out`. 0 or -1. */
int json_quote(const char *text, char *out, size_t cap);

#endif
