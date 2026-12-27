/* SPDX-License-Identifier: GPL-3.0-or-later
 * The app page for the console and paired devices, and the one-time key page for a phone. */
#ifndef GOLIVE_WEB_H
#define GOLIVE_WEB_H

#define WEB_PORT 9470

/* Loads the settings in `dir` and starts serving. -1 when the port is taken,
 * which means GoLive is already running. */
int web_start(int port, const char *dir);
/* Whether someone chose Quit. The stream is already stopping and the effects are off. */
int web_quit(void);

#endif
