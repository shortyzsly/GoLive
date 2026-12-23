/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "vault.h"
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/platform_util.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define KEY 32
#define NONCE 12
#define TAG 16
static const uint8_t LABEL[] = "golive 2";

/* From the system. Fails rather than settle for something guessable. */
static int random_bytes(uint8_t *out, size_t n) {
  mbedtls_entropy_context e;
  mbedtls_entropy_init(&e);
  int bad = mbedtls_entropy_func(&e, out, n);
  mbedtls_entropy_free(&e);
  return bad ? -1 : 0;
}

/* 0 read, 1 missing or not a key, -1 unreadable. */
static int read_key(const char *file, uint8_t key[KEY]) {
  uint8_t more;
  int fd = open(file, O_RDONLY);
  if (fd < 0) return errno == ENOENT ? 1 : -1;
  ssize_t n = read(fd, key, KEY);
  int whole = n == KEY && read(fd, &more, 1) == 0;
  close(fd);
  return n < 0 ? -1 : !whole;
}

static int make_key(const char *file, uint8_t key[KEY]) {
  char part[300];
  snprintf(part, sizeof(part), "%s.new", file);
  if (random_bytes(key, KEY)) return -1;
  unlink(part);
  int fd = open(part, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) return -1;
  int bad = write(fd, key, KEY) != KEY || fsync(fd);
  bad |= close(fd) != 0;
  if (bad || rename(part, file)) { unlink(part); return -1; }
  return 0;
}

int vault_seal(const char *key_file, uint8_t head[VAULT_HEAD], uint8_t *data, size_t n) {
  uint8_t key[KEY];
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int bad = read_key(key_file, key);
  if (bad > 0) bad = make_key(key_file, key);
  bad = bad || random_bytes(head, NONCE) || mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, KEY * 8) ||
        mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, head, NONCE, LABEL, sizeof(LABEL), data, data, TAG, head + NONCE);
  mbedtls_gcm_free(&g);
  mbedtls_platform_zeroize(key, sizeof(key));
  return bad ? -1 : 0;
}

int vault_open(const char *key_file, const uint8_t head[VAULT_HEAD], uint8_t *data, size_t n) {
  uint8_t key[KEY];
  mbedtls_gcm_context g;
  mbedtls_gcm_init(&g);
  int bad = read_key(key_file, key) || mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, KEY * 8) ||
            mbedtls_gcm_auth_decrypt(&g, n, head, NONCE, LABEL, sizeof(LABEL), head + NONCE, TAG, data, data);
  mbedtls_gcm_free(&g);
  mbedtls_platform_zeroize(key, sizeof(key));
  return bad ? -1 : 0;
}
