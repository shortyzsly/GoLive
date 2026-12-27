/* SPDX-License-Identifier: GPL-3.0-or-later
 * The parts of the PS5 the effects helper uses. The Mac tests replace them. */
#ifndef GOLIVE_CONSOLE_H
#define GOLIVE_CONSOLE_H

#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

int console_game_open(void);                 /* 1, 0, or -1 when it can't tell */
pid_t console_interface(void);               /* the process that draws the PS5's interface, or -1 */
int console_renderer(pid_t pid);             /* 1 ours is in it, 2 another one is, 0 none */
/* NULL, or the step that failed. Never call it twice for one process: a
 * second copy could crash the interface. */
const char *console_load(pid_t pid);
uint64_t console_symbol(pid_t pid, const char *name); /* a function's address in that process, or 0 */

#ifdef __cplusplus
}
#endif
#endif
