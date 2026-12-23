/* SPDX-License-Identifier: GPL-3.0-or-later
 * The home screen tile. */
#ifndef GOLIVE_INSTALL_H
#define GOLIVE_INSTALL_H

#define TILE_ID "FAKE09470"
#define TILE_LINK "http://127.0.0.1:9470"

typedef enum { TILE_NEW, TILE_PRESENT, TILE_CONFLICT, TILE_ERROR } tile_result;

/* Adds the tile unless it is there. Never touches another app with the same ID. */
tile_result install_tile(const char *app_root, const char *meta_root);

/* Why the last install gave TILE_ERROR: a system error code, or errno. */
extern int tile_error;

/* Tells the system about the files in <app_root>/<id>. 0 or an error. Provided by main.c. */
int tile_register(const char *id, const char *app_root);

#endif
