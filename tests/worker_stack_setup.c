#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

/* Linked only into local glibc Debug executables. CTest enables it in tests
 * and in the example and fixture applications they launch. */
static void set_test_worker_stack(void) __attribute__((constructor));

static void set_test_worker_stack(void) {
  pthread_attr_t attributes;

  if (!getenv("SOFTLINE_TEST_WORKER_STACK"))
    return;
  if (pthread_getattr_default_np(&attributes) != 0 ||
      pthread_attr_setstacksize(&attributes, 128u * 1024u) != 0 ||
      pthread_setattr_default_np(&attributes) != 0 ||
      pthread_attr_destroy(&attributes) != 0) {
    fputs("Unable to set the 128 KiB glibc test worker stack\n", stderr);
    abort();
  }
}
