/* SPDX-License-Identifier: GPL-3.0-or-later
 * App events and error codes only: never keys, tokens, request headers or
 * anything that describes the console. */
#ifndef GOLIVE_LOG_H
#define GOLIVE_LOG_H

#include <stdio.h>

#define LOG(...) do { printf("golive: " __VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)

#endif
