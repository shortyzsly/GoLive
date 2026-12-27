/* SPDX-License-Identifier: GPL-3.0-or-later
 * Encryption for what GoLive saves: AES-256-GCM with a random key made on this
 * console. The key is in no build and is never derived from the console. */
#ifndef GOLIVE_VAULT_H
#define GOLIVE_VAULT_H

#include <stddef.h>
#include <stdint.h>

#define VAULT_HEAD 28 /* nonce and tag, stored in front of the data */

/* Both work in place. 0, or -1. Sealing makes the key file if there is none. */
int vault_seal(const char *key_file, uint8_t head[VAULT_HEAD], uint8_t *data, size_t n);
int vault_open(const char *key_file, const uint8_t head[VAULT_HEAD], uint8_t *data, size_t n); /* -1 also if changed */

#endif
