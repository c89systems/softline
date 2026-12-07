#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEFAULT_STACK (128u * 1024u)
#define EXPLICIT_STACK (256u * 1024u)
#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      fprintf(stderr, "line %d: %s\n", __LINE__, #condition);                  \
      exit(EXIT_FAILURE);                                                      \
    }                                                                          \
  } while (0)

struct stack_check {
  size_t size;
  int nested;
  int fault;
};

static void check_worker(const pthread_attr_t *attributes,
                         struct stack_check *check);

static void *worker(void *data) {
  struct stack_check *check = data;
  struct stack_check nested = {DEFAULT_STACK, 0, 0};
  pthread_attr_t attributes;
  size_t size, guard;
  void *base;

  CHECK(pthread_getattr_np(pthread_self(), &attributes) == 0);
  CHECK(pthread_attr_getstack(&attributes, &base, &size) == 0);
  CHECK(pthread_attr_getguardsize(&attributes, &guard) == 0);
  CHECK(pthread_attr_destroy(&attributes) == 0);
  CHECK(size == check->size);
  CHECK(guard > 0);
  if (check->nested)
    check_worker(NULL, &nested);
  if (check->fault) {
    /* glibc's guard is immediately below the usable stack on these targets. */
    volatile unsigned char *boundary = base;
    boundary[-1] = 0;
  }
  return NULL;
}

static void check_worker(const pthread_attr_t *attributes,
                         struct stack_check *check) {
  pthread_t thread;

  CHECK(pthread_create(&thread, attributes, worker, check) == 0);
  CHECK(pthread_join(thread, NULL) == 0);
}

int main(int argc, char **argv) {
  struct stack_check standard = {DEFAULT_STACK, 1, 0};
  struct stack_check explicit = {EXPLICIT_STACK, 0, 0};
  struct stack_check guard = {DEFAULT_STACK, 0, 1};
  pthread_attr_t attributes;
  int status;
  pid_t child;

  if (argc == 2 && strcmp(argv[1], "child") == 0) {
    check_worker(NULL, &standard);
    return 0;
  }

  /* With a stack cache, a later default worker could reuse this larger stack.
   */
  CHECK(pthread_attr_init(&attributes) == 0);
  CHECK(pthread_attr_setstacksize(&attributes, EXPLICIT_STACK) == 0);
  check_worker(&attributes, &explicit);
  CHECK(pthread_attr_destroy(&attributes) == 0);
  check_worker(NULL, &standard);

  child = fork();
  CHECK(child >= 0);
  if (child == 0) {
    execl("/proc/self/exe", argv[0], "child", (char *)NULL);
    _exit(127);
  }
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  child = fork();
  CHECK(child >= 0);
  if (child == 0) {
    CHECK(prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) == 0);
    CHECK(signal(SIGSEGV, SIG_DFL) != SIG_ERR);
    check_worker(NULL, &guard);
    _exit(0);
  }
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
  return 0;
}
