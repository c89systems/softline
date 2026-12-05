#include "softline/softline.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int __real_sl_output_stream_write_quoted_prompt(sl_t *sl, const char *text);
int __wrap_sl_output_stream_write_quoted_prompt(sl_t *sl, const char *text);
ssize_t __real_write(int fd, const void *bytes, size_t length);
ssize_t __wrap_write(int fd, const void *bytes, size_t length);

int __wrap_sl_output_stream_write_quoted_prompt(sl_t *sl, const char *text) {
  static int failed_send, failed_edit, failed_deferred;
  if (!failed_send && !strcmp(text, "Edited prompt")) {
    failed_send = 1;
    return SL_ERROR_IO;
  }
  if (!failed_edit && !strcmp(text, "Retry prompt")) {
    failed_edit = 1;
    return SL_ERROR_IO;
  }
  if (!failed_deferred && !strcmp(text, "Deferred edit")) {
    failed_deferred = 1;
    return SL_ERROR_IO;
  }
  return __real_sl_output_stream_write_quoted_prompt(sl, text);
}

ssize_t __wrap_write(int fd, const void *bytes, size_t length) {
  static const char first_chunk[] = "# A short answer\n";
  static const char response[] = "Before\n\nLast paragraph.\n";
  static int replaced;
  if (replaced)
    return (ssize_t)length;
  if (length >= sizeof(first_chunk) - 1 &&
      !memcmp(bytes, first_chunk, sizeof(first_chunk) - 1) &&
      getenv("SOFTLINE_TEST_DEFERRED_EDIT")) {
    char token;
    ssize_t amount;
    if (__real_write(fd, response, sizeof(response) - 1) !=
        (ssize_t)(sizeof(response) - 1))
      _exit(2);
    /* This producer is past its final paragraph break, but must wait for the
     * browser to save and acknowledge the edit before it can finish. */
    do {
      amount = read(9, &token, 1);
    } while (amount < 0 && errno == EINTR);
    if (amount != 1 || token != '\n')
      _exit(2);
    replaced = 1;
    return (ssize_t)length;
  }
  return __real_write(fd, bytes, length);
}
