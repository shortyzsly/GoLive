/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GOLIVE_THREAD_H
#define GOLIVE_THREAD_H

#include <pthread.h>
#include <stddef.h>

/* Encryption needs more stack than some systems give a thread. A NULL `out`
 * means nobody will wait for it. */
static inline int thread_start(pthread_t *out, void *(*run)(void *), void *arg) {
  pthread_attr_t attr;
  pthread_t t;
  if (pthread_attr_init(&attr)) return -1;
  int r = pthread_attr_setstacksize(&attr, 512 * 1024) || pthread_create(&t, &attr, run, arg);
  pthread_attr_destroy(&attr);
  if (r) return -1;
  if (out) *out = t;
  else pthread_detach(t);
  return 0;
}

#endif
