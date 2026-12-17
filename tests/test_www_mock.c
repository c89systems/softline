#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#include "chat_forms.h"
#include "queue_demo_wire.h"
#include "web_chat.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fprintf(stderr, "www mock line %d: %s\n", __LINE__, #c);                 \
      goto cleanup;                                                            \
    }                                                                          \
  } while (0)
typedef struct {
  demo_web_chat_t *web;
  sl_t *sl;
  int submissions, paused_fixture, promotion_requests;
  struct rlimit file_limit;
  char *large;
  unsigned int large_revision;
} app_t;
static volatile sig_atomic_t done;
static int terminal_fd = -1;
static unsigned int read_timeout_ms = 3000;
static void stop(int n) {
  (void)n;
  done = 1;
}
static void snapshot(void *context, demo_web_chat_t *web) {
  app_t *app = context;
  unsigned int i;
  char revision[32];
  if (!app->large) {
    size_t index;
    demo_web_queue_begin(web);
    for (index = 0; index < sl_prompt_queue_count(app->sl); ++index) {
      sl_prompt_queue_entry_info_t info;
      char *text = NULL, id[32];
      if (sl_prompt_queue_info(app->sl, index, &info) == SL_OK &&
          sl_prompt_queue_peek(app->sl, index, &text) == SL_OK) {
        (void)snprintf(id, sizeof(id), "%lu", info.id);
        demo_web_queue_entry(web, id, "", text,
                             info.mode == SL_PROMPT_QUEUE_MODE_STEER, info.held,
                             info.stopped);
        sl_free_string(app->sl, text);
      }
    }
    if (app->paused_fixture)
      demo_web_queue_entry(web, "paused-fixture", "v1", "Paused prompt", 0, 0,
                           1);
    demo_web_queue_end(web);
    return;
  }
  (void)snprintf(revision, sizeof(revision), "large-%u", app->large_revision);
  demo_web_queue_begin(web);
  for (i = 0; i < 64; ++i) {
    char id[32];
    (void)snprintf(id, sizeof(id), "large-item-%u", i);
    demo_web_queue_entry(web, id, revision, app->large, 0, 0, 0);
  }
  demo_web_queue_end(web);
}
static int submit(void *context, const char *text, int steer,
                  sl_queue_request_id_t *request_id) {
  app_t *app = context;
  char id[32];
  if (!strcmp(text, "deferred rejection")) {
    *request_id = 77;
    return SL_OK;
  }
  ++app->submissions;
  if (strcmp(sl_buffer(app->sl), "independent ANSI draft"))
    return SL_ERROR;
  (void)snprintf(id, sizeof(id), "item%d", app->submissions);
  demo_web_message(app->web, "user", text);
  demo_web_response(app->web, "# Reply\n\n", 9);
  demo_web_response(app->web, "\342", 1);
  demo_web_response(app->web, "\202\254\n", 3);
  demo_web_response_end(app->web);
  {
    size_t index = sl_prompt_queue_count(app->sl);
    int result = sl_prompt_queue_append(app->sl, text, 0, NULL);
    return result == SL_OK && steer
               ? sl_prompt_queue_set_mode(app->sl, index,
                                          SL_PROMPT_QUEUE_MODE_STEER)
               : result;
  }
}
static int control(void *context, const char *action, const char *id,
                   const char *revision, sl_queue_request_id_t *out) {
  app_t *app = context;
  sl_queue_result_t result;
  if (!strcmp(action, "paused-fixture")) {
    app->paused_fixture = 1;
    return SL_OK;
  }
  if (!strcmp(action, "promote") && !strcmp(id, "paused-fixture") &&
      !strcmp(revision, "v1") && out) {
    ++app->promotion_requests;
    *out = 78;
    return SL_OK;
  }
  if (!strcmp(action, "reject-promotion") && app->promotion_requests == 1) {
    memset(&result, 0, sizeof(result));
    result.request_id = 78;
    result.status = SL_QUEUE_REJECTED;
    result.reason = "Queue revision changed at owner.";
    app->paused_fixture = 0;
    demo_web_result(app->web, &result);
    return SL_OK;
  }
  if (!strcmp(action, "trim-off") || !strcmp(action, "trim-on"))
    return sl_set_prompt_trim(app->sl, !strcmp(action, "trim-on"));
  if (!strcmp(action, "terminal-policy-on") ||
      !strcmp(action, "terminal-policy-off")) {
    demo_www_set_terminal_prompt_lock(demo_web_listener(app->web),
                                      !strcmp(action, "terminal-policy-on"));
    return SL_OK;
  }
  if (!strncmp(action, "terminal-fixture-", 17) && action[17] >= '0' &&
      action[17] <= '2' && !action[18]) {
    demo_www_set_terminal_handoffs(demo_web_listener(app->web),
                                   (size_t)(action[17] - '0'));
    return SL_OK;
  }
  if (!strcmp(action, "consume-front")) {
    char *text = NULL;
    int status = sl_prompt_queue_take(app->sl, 0, &text);
    sl_free_string(app->sl, text);
    return status;
  }
  if (!strcmp(action, "approval-fixture")) {
    size_t index = sl_prompt_queue_count(app->sl);
    if (sl_prompt_queue_append(app->sl, "first approval", 1, NULL) != SL_OK ||
        sl_prompt_queue_set_mode(app->sl, index, SL_PROMPT_QUEUE_MODE_STEER) !=
            SL_OK ||
        sl_prompt_queue_append(app->sl, "later approval", 1, NULL) != SL_OK)
      return SL_ERROR;
    return SL_OK;
  }
  if (!strcmp(action, "large-queue")) {
    app->large = malloc(128u * 1024u + 1);
    if (!app->large)
      return SL_ERROR_NOMEM;
    memset(app->large, 'x', 128u * 1024u);
    app->large[128u * 1024u] = 0;
    ++app->large_revision;
    snapshot(app, app->web);
    ++app->large_revision;
    snapshot(app, app->web);
    return SL_OK;
  }
  if (!strcmp(action, "queue-history")) {
    demo_web_queue_begin(app->web);
    demo_web_queue_entry(app->web, "obsolete-approval", "old", "old approval",
                         0, 1, 0);
    demo_web_queue_end(app->web);
    demo_web_queue_begin(app->web);
    demo_web_queue_end(app->web);
    demo_web_message(app->web, "note", "replay boundary");
    return SL_OK;
  }
  if (!strcmp(action, "limit")) {
    struct rlimit limit;
    if (getrlimit(RLIMIT_FSIZE, &app->file_limit))
      return SL_ERROR;
    limit = app->file_limit;
    limit.rlim_cur = 0;
    signal(SIGXFSZ, SIG_IGN);
    return setrlimit(RLIMIT_FSIZE, &limit) ? SL_ERROR : SL_OK;
  }
  if (!strcmp(action, "unlimit"))
    return setrlimit(RLIMIT_FSIZE, &app->file_limit) ? SL_ERROR : SL_OK;
  if (strcmp(action, "release"))
    return SL_ERROR_INVALID;
  memset(&result, 0, sizeof(result));
  result.request_id = 77;
  result.status = SL_QUEUE_REJECTED;
  result.reason = "fixture rejection";
  demo_web_result(app->web, &result);
  return SL_OK;
}
static int edit(void *context, const char *id, const char *revision,
                const char *text, const char *token,
                sl_prompt_queue_mode_t mode, int promote,
                sl_queue_request_id_t *out) {
  app_t *app = context;
  size_t index;
  (void)revision;
  (void)token;
  (void)mode;
  (void)out;
  if (strcmp(sl_buffer(app->sl), "independent ANSI draft"))
    return SL_ERROR;
  for (index = 0; index < sl_prompt_queue_count(app->sl); ++index) {
    sl_prompt_queue_entry_info_t info;
    char current[32];
    if (sl_prompt_queue_info(app->sl, index, &info) != SL_OK)
      return SL_ERROR;
    snprintf(current, sizeof(current), "%lu", info.id);
    if (!strcmp(current, id)) {
      int result = sl_prompt_queue_replace(app->sl, index, text);
      return result == SL_OK && promote
                 ? sl_prompt_queue_promote(app->sl, index)
                 : result;
    }
  }
  return SL_ERROR_CONFLICT;
}
static int form_reply(void *context, const char *answer, const char *choice) {
  app_t *app = context;
  const char *expected =
      app->submissions++ ? "\nweb branch" : "\nnative branch";
  if (!answer || strcmp(choice, "answer") || !strstr(answer, expected))
    return SL_ERROR_INVALID;
  return SL_OK;
}
static int form_render(void *context, const char *markdown, int width,
                       sl_form_question_sink_t write, void *target) {
  (void)context;
  (void)width;
  return write(target, markdown, strlen(markdown));
}
static int form_notice(void *context, const char *text) {
  (void)context;
  fprintf(stderr, "%s\n", text);
  return SL_ERROR;
}
static void child_server(int output, const char *directory, int slave) {
  app_t app;
  demo_web_ops_t ops;
  sl_config_t config;
  unsigned short port;
  int enabled, fd, failed = 0;
  demo_forms_t *forms = NULL;
  memset(&app, 0, sizeof(app));
  memset(&ops, 0, sizeof(ops));
  ops.submit = submit;
  ops.control = control;
  ops.edit = edit;
  ops.snapshot = snapshot;
  if (chdir(directory) || setenv("SOFTLINE_WEB", "1", 1) ||
      setenv("SOFTLINE_WEB_PORT", "0", 1) ||
      setenv("SOFTLINE_WEB_WELCOME", "", 1) ||
      setenv("SOFTLINE_WEB_BANNER", "<svg aria-label='host banner'></svg>",
             1) ||
      setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL", "0", 1))
    _exit(2);
  unsetenv("SOFTLINE_CHAT_IMAGE_DIR");
  unsetenv("SOFTLINE_CHAT_IMAGE_MAX_BYTES");
  fd = slave >= 0 ? slave : open("/dev/null", O_RDWR);
  sl_config_init(&config);
  config.input_fd = config.output_fd = fd;
  config.prompt_queue = 1;
  app.sl = sl_create_with_config(&config);
  if (!app.sl ||
      (slave < 0 && sl_set_buffer(app.sl, "independent ANSI draft") != SL_OK))
    _exit(2);
  app.web = demo_web_open(app.sl, &ops, &app, 0, &enabled);
  if (!app.web || !enabled)
    _exit(2);
  if (slave >= 0) {
    unsetenv("SOFTLINE_CHAT_FORM_DEMO");
    forms = demo_forms_open(app.sl, app.web, 0, form_render, form_reply, &app);
    if (!forms ||
        demo_www_attach(demo_web_listener(app.web), app.sl) != SL_OK ||
        demo_forms_command(forms, "/form question", form_notice) != SL_OK ||
        demo_forms_command(forms, "/form question", form_notice) != SL_OK)
      _exit(2);
  }
  port = demo_web_port(app.web);
  if (write(output, &port, sizeof(port)) != (ssize_t)sizeof(port))
    _exit(2);
  if (!forms)
    close(output);
  signal(SIGPIPE, SIG_IGN);
  if (forms) {
    /* Drive keys and sockets without calling the host's idle tick. */
    char *line = sl_next_prompt(app.sl, "> ", NULL);
    failed =
        !line || strcmp(line, "independent ANSI draft") || app.submissions != 2;
    if (failed)
      fprintf(stderr, "forms fixture: draft='%s', responses=%d\n",
              line ? line : "", app.submissions);
    sl_free_string(app.sl, line);
    demo_forms_close(forms);
  } else {
    signal(SIGTERM, stop);
    while (!done)
      if (demo_www_poll(demo_web_listener(app.web), 10) ||
          demo_web_tick(app.web))
        break;
  }
  demo_web_close(app.web);
  free(app.large);
  sl_destroy(app.sl);
  close(fd);
  _exit(failed);
}
static int connect_to(unsigned short port) {
  struct sockaddr_in address;
  struct timeval timeout;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(0x7f000001UL);
  address.sin_port = htons(port);
  timeout.tv_sec = 3;
  timeout.tv_usec = 0;
  (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  if (connect(fd, (struct sockaddr *)&address, sizeof(address))) {
    close(fd);
    return -1;
  }
  return fd;
}
static int write_all(int fd, const void *data, size_t n) {
  const unsigned char *p = data;
  while (n) {
    ssize_t k = write(fd, p, n);
    if (k < 0 && errno == EINTR)
      continue;
    if (k <= 0)
      return -1;
    p += k;
    n -= (size_t)k;
  }
  return 0;
}
static double read_clock_ms(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return time.tv_sec * 1000.0 + time.tv_nsec / 1000000.0;
}
static ssize_t read_with_pty(int fd, void *data, size_t n, double deadline) {
  for (;;) {
    struct pollfd waits[2];
    ssize_t k;
    int ready;
    double left = deadline - read_clock_ms();
    if (left <= 0) {
      errno = ETIMEDOUT;
      return -1;
    }
    waits[0].fd = fd;
    waits[0].events = POLLIN;
    waits[0].revents = 0;
    waits[1].fd = terminal_fd;
    waits[1].events = POLLIN;
    waits[1].revents = 0;
    ready = poll(waits, 2, (int)left + 1);
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready < 0)
      return -1;
    if (waits[1].revents & POLLIN) {
      char discard[4096];
      (void)read(terminal_fd, discard, sizeof(discard));
    }
    if (!waits[0].revents)
      continue;
    k = read(fd, data, n);
    if (k >= 0 || errno != EINTR)
      return k;
  }
}
static int read_all(int fd, void *data, size_t n) {
  unsigned char *p = data;
  double deadline = read_clock_ms() + read_timeout_ms;
  while (n) {
    ssize_t k = read_with_pty(fd, p, n, deadline);
    if (k <= 0)
      return -1;
    p += k;
    n -= (size_t)k;
  }
  return 0;
}
static int check_http_host(unsigned short port, const char *headers,
                           const char *expected) {
  char request[512], response[12];
  int size =
      snprintf(request, sizeof(request), "GET / HTTP/1.1\r\n%s\r\n", headers);
  int fd = connect_to(port), result;
  if (fd < 0)
    return -1;
  result = size <= 0 || (size_t)size >= sizeof(request) ||
           write_all(fd, request, (size_t)size) ||
           read_all(fd, response, sizeof(response)) ||
           memcmp(response, expected, sizeof(response));
  close(fd);
  return result;
}
static int http_get(unsigned short port, const char *path, char *response,
                    size_t capacity) {
  char request[128];
  int length = snprintf(request, sizeof(request),
                        "GET %s HTTP/1.1\r\nHost: localhost\r\n\r\n", path);
  int fd = connect_to(port), result = -1;
  double deadline = read_clock_ms() + 3000;
  size_t used = 0;
  if (fd < 0)
    return -1;
  if (length > 0 && (size_t)length < sizeof(request) &&
      !write_all(fd, request, (size_t)length)) {
    while (used + 1 < capacity) {
      ssize_t n =
          read_with_pty(fd, response + used, capacity - used - 1, deadline);
      if (n <= 0) {
        response[used] = 0;
        result = n < 0 ? -1 : 0;
        break;
      }
      used += (size_t)n;
    }
  }
  close(fd);
  return result;
}
static int ws_open_route(unsigned short port, const char *route,
                         const char *after) {
  char request[1024];
  int size =
      snprintf(request, sizeof(request),
               "GET %s?after=%s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
               "Origin: http://127.0.0.1:%u\r\nUpgrade: "
               "websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: "
               "13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n",
               route, after, (unsigned int)port, (unsigned int)port);
  int fd = connect_to(port);
  char header[1024];
  size_t at = 0, i;
  if (fd < 0 || size < 0 || (size_t)size >= sizeof(request))
    return -1;
  for (i = 0; i < (size_t)size; ++i)
    if (write_all(fd, request + i, 1))
      goto fail;
  while (at + 1 < sizeof(header)) {
    if (read_all(fd, header + at, 1))
      goto fail;
    header[++at] = 0;
    if (strstr(header, "\r\n\r\n"))
      break;
  }
  if (!strstr(header, "101 Switching Protocols") ||
      !strstr(header, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="))
    goto fail;
  return fd;
fail:
  close(fd);
  return -1;
}
static int ws_open_after(unsigned short port, const char *after) {
  return ws_open_route(port, "/events", after);
}
static int ws_open(unsigned short port) { return ws_open_after(port, ""); }
static int ws_send(int fd, int opcode, int final, const void *data, size_t n) {
  unsigned char header[8], *copy = malloc(n ? n : 1);
  size_t i, length = n < 126 ? 2 : 4;
  int result;
  if (!copy || n > 65535) {
    free(copy);
    return -1;
  }
  header[0] = (unsigned char)(opcode | (final ? 128 : 0));
  header[1] = (unsigned char)(128 | (n < 126 ? n : 126));
  if (length == 4) {
    header[2] = (unsigned char)(n >> 8);
    header[3] = (unsigned char)n;
  }
  for (i = 0; i < 4; ++i)
    header[length + i] = (unsigned char)(i + 1);
  for (i = 0; i < n; ++i)
    copy[i] = ((const unsigned char *)data)[i] ^ header[length + i % 4];
  result = write_all(fd, header, length + 4) || write_all(fd, copy, n);
  free(copy);
  return result ? -1 : 0;
}
static int ws_text(int fd, const char *text) {
  return ws_send(fd, 1, 1, text, strlen(text));
}
static int ws_read(int fd, char *data, size_t cap, int *opcode) {
  unsigned char h[8];
  uint64_t n;
  size_t i;
  if (read_all(fd, h, 2) || !(h[0] & 128) || (h[1] & 128))
    return -1;
  *opcode = h[0] & 15;
  n = h[1] & 127;
  if (n == 126) {
    if (read_all(fd, h, 2))
      return -1;
    n = (uint64_t)h[0] << 8 | h[1];
  } else if (n == 127) {
    if (read_all(fd, h, 8))
      return -1;
    n = 0;
    for (i = 0; i < 8; ++i)
      n = (n << 8) | h[i];
  }
  if (n >= cap || read_all(fd, data, (size_t)n))
    return -1;
  data[n] = 0;
  return (int)n;
}
static int until(int fd, char *data, size_t cap, const char *needle) {
  int i, opcode;
  for (i = 0; i < 200; ++i) {
    if (ws_read(fd, data, cap, &opcode) < 0)
      return -1;
    if (opcode == 1 && strstr(data, needle))
      return 0;
  }
  return -1;
}
static int empty_replay(int fd, char *data, size_t cap) {
  int i, opcode;
  for (i = 0; i < 200; ++i) {
    if (ws_read(fd, data, cap, &opcode) < 0 ||
        strstr(data, "\"type\":\"begin\"") ||
        strstr(data, "\"type\":\"form_begin\"") ||
        strstr(data, "\"type\":\"queue_item\""))
      return -1;
    if (opcode == 1 && strstr(data, "\"type\":\"replay_end\""))
      return 0;
  }
  return -1;
}
static int terminal_until(const char *needle) {
  char data[4096];
  double deadline = read_clock_ms() + read_timeout_ms;
  size_t kept = 0, length = strlen(needle);
  struct pollfd input;
  input.fd = terminal_fd;
  input.events = POLLIN;
  for (;;) {
    double left = deadline - read_clock_ms();
    ssize_t n;
    if (left <= 0 || poll(&input, 1, (int)left + 1) <= 0)
      return -1;
    n = read(terminal_fd, data + kept, sizeof(data) - kept - 1);
    if (n <= 0)
      return -1;
    kept += (size_t)n;
    data[kept] = 0;
    if (strstr(data, needle))
      return 0;
    if (kept >= length) {
      memmove(data, data + kept - length, length);
      kept = length;
    }
  }
}
static int json_field(const char *data, const char *name, char *out,
                      size_t cap) {
  char key[64];
  const char *start, *end;
  size_t n;
  snprintf(key, sizeof(key), "\"%s\":\"", name);
  start = strstr(data, key);
  if (!start || !(end = strchr(start + strlen(key), '"')))
    return -1;
  start += strlen(key);
  n = (size_t)(end - start);
  if (n >= cap)
    return -1;
  memcpy(out, start, n);
  out[n] = 0;
  return 0;
}
static int until_form(int fd, char *data, size_t cap, const char *type,
                      const char *id) {
  char event[128];
  if (id)
    (void)snprintf(event, sizeof(event), "\"type\":\"%s\",\"id\":\"%s\"", type,
                   id);
  else
    (void)snprintf(event, sizeof(event), "\"type\":\"%s\"", type);
  return until(fd, data, cap, event);
}
static int until_form_answer(int fd, char *data, size_t cap, const char *id) {
  char dismissal[128];
  int opcode, dismissed = 0, delivered = 0, i;
  (void)snprintf(dismissal, sizeof(dismissal),
                 "\"type\":\"form_dismiss\",\"id\":\"%s\"", id);
  for (i = 0; i < 100; ++i) {
    if (ws_read(fd, data, cap, &opcode) < 0)
      break;
    if (opcode != 1)
      continue;
    dismissed |= strstr(data, dismissal) != NULL;
    delivered |= strstr(data, "\"role\":\"user\",\"data\":") != NULL;
    if (dismissed && delivered)
      return 0;
  }
  fprintf(stderr, "missing form delivery: dismissed=%d delivered=%d\n",
          dismissed, delivered);
  return -1;
}
#include "web_terminal_fixture.h"
static int sample_entry(int fd, char *data, size_t cap, const char *label,
                        const char *format, const char *tone,
                        const char *needle, char *id, size_t id_cap) {
  char value[64];
  return until(fd, data, cap, label) || !strstr(data, "\"type\":\"begin\"") ||
         json_field(data, "format", value, sizeof(value)) ||
         strcmp(value, format) ||
         json_field(data, "tone", value, sizeof(value)) ||
         strcmp(value, tone) ||
         json_field(data, "timestamp", value, sizeof(value)) ||
         strlen(value) != 8 || json_field(data, "id", id, id_cap) ||
         (needle && (until(fd, data, cap, needle) ||
                     !strstr(data, "\"type\":\"delta\"") ||
                     json_field(data, "id", value, sizeof(value)) ||
                     strcmp(value, id))) ||
         until(fd, data, cap, "\"type\":\"end\"") ||
         json_field(data, "id", value, sizeof(value)) || strcmp(value, id);
}
static int replay_sample(int fd, char *data, size_t cap) {
  char running[64], resumed[64], id[64], timestamp[16];
  return sample_entry(fd, data, cap, "Running Check config.ini", "text", "info",
                      "Checking config.ini", running, sizeof(running)) ||
         sample_entry(fd, data, cap, "Busy: command not started", "markdown",
                      "warning", "The configuration check is still running.",
                      id, sizeof(id)) ||
         until(fd, data, cap, "\"role\":\"assistant\"") ||
         json_field(data, "timestamp", timestamp, sizeof(timestamp)) ||
         strlen(timestamp) != 8 || until(fd, data, cap, "\"type\":\"end\"") ||
         sample_entry(fd, data, cap, "Check config.ini output", "text",
                      "neutral", "Syntax OK", resumed, sizeof(resumed)) ||
         !strcmp(resumed, running) ||
         sample_entry(fd, data, cap, "Ran Check config.ini (exit 0)",
                      "markdown", "success", NULL, id, sizeof(id)) ||
         sample_entry(fd, data, cap, "Configuration update", "diff", "neutral",
                      "\"kind\":\"added\"", id, sizeof(id));
}
static int replay_cursors(unsigned short port, const char *epoch, char *data,
                          size_t cap) {
  const char *stale[] = {"2", "previous-host.2"};
  size_t i;
  int fd, opcode, failed = 0;
  char cursor[128];
  for (i = 0; i < 2; ++i) {
    fd = ws_open_after(port, stale[i]);
    if (fd < 0)
      return -1;
    if (ws_read(fd, data, cap, &opcode) < 0 ||
        !strstr(data, "\"type\":\"replay_begin\"") ||
        ws_read(fd, data, cap, &opcode) < 0 ||
        !strstr(data, "\"type\":\"reset\"") ||
        until(fd, data, cap, "aGVsbG8gd29ybGQ=") ||
        strstr(data, "\"timestamp\"") ||
        (i == 0 && replay_sample(fd, data, cap)) ||
        until(fd, data, cap, "\"type\":\"queue_end\"") ||
        until(fd, data, cap, "\"type\":\"replay_end\""))
      failed = 1;
    close(fd);
    if (failed)
      return -1;
  }
  snprintf(cursor, sizeof(cursor), "%s.2", epoch);
  fd = ws_open_after(port, cursor);
  if (fd < 0)
    return -1;
  failed = ws_read(fd, data, cap, &opcode) < 0 ||
           !strstr(data, "\"type\":\"replay_begin\"") ||
           ws_read(fd, data, cap, &opcode) < 0 ||
           !strstr(data, "\"type\":\"session\"") ||
           until(fd, data, cap, "\"type\":\"replay_end\"");
  close(fd);
  return failed ? -1 : 0;
}
static int queued_text(int fd, char *data, size_t cap, const char *text,
                       char *id, char *revision, int *held, int *steer,
                       const char *accepted) {
  char encoded[256], current[128] = "", rev[128] = "";
  int opcode, found = 0, h = 0, s = 0, frames, complete = 0,
              acknowledged = !accepted, provisional = 0;
  (void)demo_www_base64((const unsigned char *)text, strlen(text), encoded);
  for (frames = 0; frames < 300; ++frames) {
    if (ws_read(fd, data, cap, &opcode) < 0) {
      fprintf(stderr, "waiting for queued text '%s'; last frame: %s\n", text,
              data);
      return -1;
    }
    if (strstr(data, "\"type\":\"queue_item\"")) {
      if (json_field(data, "id", current, sizeof(current)) ||
          json_field(data, "revision", rev, sizeof(rev)))
        return -1;
      h = strstr(data, "\"held\":\"1\"") != NULL;
      s = strstr(data, "\"mode\":\"steer\"") != NULL;
      provisional = strstr(data, "\"mode\":\"pending\"") != NULL;
    }
    if (!provisional && strstr(data, "\"type\":\"queue_text\"") &&
        strstr(data, encoded)) {
      strcpy(id, current);
      strcpy(revision, rev);
      *held = h;
      *steer = s;
      found = 1;
    }
    if (found && strstr(data, "\"type\":\"queue_end\""))
      complete = 1;
    if (accepted && strstr(data, "\"type\":\"accepted\"")) {
      char request[65];
      if (!json_field(data, "request", request, sizeof(request)) &&
          !strcmp(request, accepted))
        acknowledged = 1;
    }
    if (complete && acknowledged)
      return 0;
  }
  return -1;
}
static int edit_turns(int fd, unsigned short port, char *data, size_t cap,
                      int fixture) {
  char id[128], revision[128], updated[128], new_revision[128], request[1024];
  int held, steer, next_held, next_steer;
  if (fixture) {
    if (ws_text(fd, "action=approval-fixture") ||
        until(fd, data, cap, "\"type\":\"accepted\""))
      return -1;
  } else {
    if (ws_text(fd, "action=send&view=edits&request=blocking&request_seq=1&"
                    "text=blocking+turn") ||
        until(fd, data, cap, "\"request\":\"blocking\""))
      return -1;
    if (ws_text(fd, "action=send&view=edits&request=queued&request_seq=2&text="
                    "editable+queued+text"))
      return -1;
  }
  if (queued_text(fd, data, cap,
                  fixture ? "first approval" : "editable queued text", id,
                  revision, &held, &steer, fixture ? NULL : "queued") ||
      held != fixture || steer != fixture)
    return -1;
  if (fixture && (ws_text(fd, "action=consume-front&request=moved") ||
                  until(fd, data, cap, "\"request\":\"moved\"")))
    return -1;
  snprintf(request, sizeof(request),
           "action=edit&view=edits&request=saved&request_seq=3&id=%s&revision=%"
           "s&text=++revised+queued+text+%%0A",
           id, revision);
  if (ws_text(fd, request))
    return -1;
  if (queued_text(fd, data, cap, "revised queued text", updated, new_revision,
                  &next_held, &next_steer, "saved") ||
      strcmp(updated, id) || !strcmp(new_revision, revision) ||
      held != next_held || steer != next_steer)
    return -1;
  if (ws_text(fd, request) || until(fd, data, cap, "\"request\":\"saved\"") ||
      !strstr(data, "\"type\":\"accepted\""))
    return -1;
  snprintf(request, sizeof(request),
           "action=edit&view=edits&request=stale&request_seq=4&id=%s&revision=%"
           "s&text=must+not+replace",
           id, revision);
  if (ws_text(fd, request) || until(fd, data, cap, "\"request\":\"stale\"") ||
      !strstr(data, "\"type\":\"error\""))
    return -1;
  if (fixture) {
    char later[128], later_revision[128];
    int observer = ws_open(port), status;
    if (observer < 0)
      return -1;
    status = queued_text(observer, data, cap, "later approval", later,
                         later_revision, &next_held, &next_steer, NULL);
    close(observer);
    if (status)
      return -1;
    snprintf(request, sizeof(request),
             "action=edit&view=edits&request=later&request_seq=5&id=%s&"
             "revision=%s&text=must+not+replace",
             later, later_revision);
    if (ws_text(fd, request) || until(fd, data, cap, "\"request\":\"later\"") ||
        !strstr(data, "\"type\":\"error\""))
      return -1;
  }
  snprintf(request, sizeof(request),
           "action=approve&request=stale-approval&id=%s&revision=%s", id,
           revision);
  if (ws_text(fd, request) ||
      until(fd, data, cap, "\"request\":\"stale-approval\"") ||
      !strstr(data, "\"type\":\"error\""))
    return -1;
  if (!fixture) {
    snprintf(request, sizeof(request),
             "action=edit&view=edits&request=shell-edit&request_seq=6&id=%s&"
             "revision=%s&text=%%2Fshell",
             id, new_revision);
    if (ws_text(fd, request) ||
        until(fd, data, cap, "\"request\":\"shell-edit\"") ||
        !strstr(data, "\"type\":\"error\""))
      return -1;
  }
  snprintf(request, sizeof(request),
           "action=edit&view=edits&request=send-edit&request_seq=7&id=%s&"
           "revision=%s&text=Edited+and+sent&promote=1",
           id, new_revision);
  if (ws_text(fd, request) ||
      queued_text(fd, data, cap, "Edited and sent", updated, revision,
                  &next_held, &next_steer, "send-edit") ||
      strcmp(updated, id) || !strcmp(new_revision, revision) ||
      next_held != held || !next_steer)
    return -1;
  /* A retry cannot change a save-and-send request into a save, or vice versa.
   */
  snprintf(request, sizeof(request),
           "action=edit&view=edits&request=send-edit&request_seq=7&id=%s&"
           "revision=%s&text=Edited+and+sent",
           id, new_revision);
  if (ws_text(fd, request) ||
      until(fd, data, cap, "\"request\":\"send-edit\"") ||
      !strstr(data, "\"type\":\"error\""))
    return -1;
  return 0;
}
static int edit_status_during_response(int fd, char *data, size_t cap) {
  char id[128], revision[128], request[512];
  int held, steer, accepted = 0, status = 0, opcode;
  double deadline;
  if (write_all(terminal_fd, "/steer older\r", sizeof("/steer older\r") - 1) ||
      queued_text(fd, data, cap, "/steer older", id, revision, &held, &steer,
                  NULL) ||
      ws_text(fd, "action=send&view=edit-status&request=queued-status&"
                  "request_seq=1&text=Replace+with+status") ||
      queued_text(fd, data, cap, "Replace with status", id, revision, &held,
                  &steer, "queued-status"))
    return -1;
  snprintf(request, sizeof(request),
           "action=edit&view=edit-status&request=send-status&request_seq=2&"
           "id=%s&revision=%s&text=%%2Fstatus&promote=1",
           id, revision);
  if (ws_text(fd, request))
    return -1;
  deadline = read_clock_ms() + read_timeout_ms;
  while (!accepted || !status) {
    if (read_clock_ms() >= deadline || ws_read(fd, data, cap, &opcode) < 0 ||
        strstr(data, "\"generating\":\"0\""))
      return -1;
    if (strstr(data, "\"request\":\"send-status\"")) {
      if (!strstr(data, "\"type\":\"accepted\""))
        return -1;
      accepted = 1;
    }
    status |= strstr(data, "\"type\":\"status\"") &&
              strstr(data, "\"text\":\"Status: busy");
  }
  return 0;
}
static int cancel_full_queue(int fd, char *data, size_t cap) {
  enum { queue_capacity = 64 };
  char request[256], accepted[96];
  int i, opcode, snapshots = 0, entries = 0, complete = 0;
  double deadline;
  for (i = 1; i <= queue_capacity; ++i) {
    int rows = 0, confirmed = 0, shown = 0;
    snprintf(request, sizeof(request),
             "action=send&view=full-stop&request=full-stop-%d&request_seq=%d&"
             "text=Queue+entry+%d",
             i, i, i);
    snprintf(accepted, sizeof(accepted), "\"request\":\"full-stop-%d\"", i);
    if (ws_text(fd, request))
      return -1;
    deadline = read_clock_ms() + read_timeout_ms;
    while (!confirmed || !shown) {
      if (read_clock_ms() >= deadline || ws_read(fd, data, cap, &opcode) < 0) {
        fprintf(stderr, "full queue fill stopped at %d: %s\n", i, data);
        return -1;
      }
      if (strstr(data, accepted)) {
        if (!strstr(data, "\"type\":\"accepted\""))
          return -1;
        confirmed = 1;
      }
      if (strstr(data, "\"type\":\"queue_begin\""))
        rows = 0;
      rows += strstr(data, "\"type\":\"queue_item\"") != NULL;
      shown |= rows == i && strstr(data, "\"type\":\"queue_end\"");
    }
  }
  if (ws_text(fd, "action=cancel&view=full-stop"))
    return -1;
  deadline = read_clock_ms() + read_timeout_ms;
  do {
    if (read_clock_ms() >= deadline || ws_read(fd, data, cap, &opcode) < 0) {
      fprintf(stderr, "full queue stop interrupted after %d rows: %s\n",
              entries, data);
      return -1;
    }
    if (strstr(data, "\"type\":\"queue_begin\"") && ++snapshots != 1) {
      fprintf(stderr, "full queue stop published %d snapshots\n", snapshots);
      return -1;
    }
    if (strstr(data, "\"type\":\"queue_item\"")) {
      if (!strstr(data, "\"stopped\":\"1\"")) {
        fprintf(stderr, "full queue stop left a runnable entry: %s\n", data);
        return -1;
      }
      ++entries;
    }
    complete |= strstr(data, "\"type\":\"queue_end\"") != NULL;
  } while (!strstr(data, "\"text\":\"Operation cancelled.\""));
  if (snapshots != 1 || !complete || entries != queue_capacity)
    fprintf(stderr, "full queue stop published %d rows in %d snapshots\n",
            entries, snapshots);
  return snapshots == 1 && complete && entries == queue_capacity ? 0 : -1;
}
#ifdef SOFTLINE_CBOR_TCP
static int assert_no_simulation(int fd, char *data, size_t cap) {
  int opcode;
  if (ws_send(fd, 9, 1, "p", 1))
    return -1;
  do {
    if (ws_read(fd, data, cap, &opcode) < 0 ||
        strstr(data, "\"type\":\"simulate_") ||
        strstr(data, "\"type\":\"queue_item\"") ||
        strstr(data, "Prompt sent to browser."))
      return -1;
  } while (opcode != 10);
  return 0;
}
static int offer_simulation(demo_link_t *link, unsigned long id,
                            const char *text) {
  sl_queue_request_t request = {0};
  demo_packet_t packet = {0};
  request.request_id = id;
  request.operation = SL_QUEUE_OFFER;
  request.text = text;
  demo_put_request(&packet, &request);
  return demo_link_queue(link, &packet) || demo_link_flush(link);
}
static int wait_simulation(int fd, char *data, size_t cap, const char *text,
                           const char *mode, int using_defaults) {
  return until(fd, data, cap, "\"type\":\"simulate_begin\"") ||
         !strstr(data,
                 using_defaults ? "\"start\":\"0\"" : "\"start\":\"3000\"") ||
         !strstr(data,
                 using_defaults ? "\"pace\":\"50\"" : "\"pace\":\"30\"") ||
         !strstr(data, using_defaults ? "\"submit\":\"1000\""
                                      : "\"submit\":\"3000\"") ||
         !strstr(data, mode) ||
         until(fd, data, cap, "\"type\":\"simulate_text\"") ||
         !strstr(data, text) ||
         until(fd, data, cap, "\"type\":\"simulate_end\"");
}
#endif
static void inherited_gate(const int *gate) {
  close(gate[1]);
  if (dup2(gate[0], 9) < 0 || setenv("SOFTLINE_CHAT_GATE_FD", "9", 1))
    _exit(2);
  if (gate[0] != 9)
    close(gate[0]);
}

static int deferred_start_failure(int client, int gate, unsigned short port,
                                  char *data, size_t cap, int at_seam) {
  char request[512], id[128], revision[128], retained_id[128], payload[64];
  const char last_paragraph[] = "Before\n\nLast paragraph.\n";
  const char edited[] = "Deferred edit";
  int held, steer, observer = -1;
  CHECK(!until(client, data, cap, "\"type\":\"replay_end\""));
  CHECK(!ws_text(client, "action=send&view=deferred&request=active&"
                         "request_seq=1&text=Start+a+turn"));
  CHECK(!until(client, data, cap, "\"generating\":\"1\""));
  CHECK(!ws_text(client, "action=send&view=deferred&request=queued&"
                         "request_seq=2&text=Original+prompt"));
  CHECK(!queued_text(client, data, cap, "Original prompt", id, revision, &held,
                     &steer, "queued") &&
        !held && !steer);
  demo_www_base64((const unsigned char *)last_paragraph,
                  sizeof(last_paragraph) - 1, payload);
  if (!at_seam)
    CHECK(!write_all(gate, "\n", 1) && !until(client, data, cap, payload) &&
          strstr(data, "\"role\":\"assistant\""));
  (void)snprintf(request, sizeof(request),
                 "action=edit&view=deferred&request=deferred-edit&request_seq=3"
                 "&id=%s&revision=%s&text=Deferred+edit&promote=1",
                 id, revision);
  CHECK(!ws_text(client, request));
  CHECK(!until(client, data, cap, "\"request\":\"deferred-edit\"") &&
        strstr(data, "\"type\":\"accepted\""));
  CHECK(!write_all(gate, "\n", 1));
  CHECK(
      !until(client, data, cap, "Could not deliver the queued prompt") &&
      strstr(data, at_seam ? "\"generating\":\"1\"" : "\"generating\":\"0\""));
  if (at_seam)
    CHECK(!write_all(gate, "\n", 1) &&
          !until(client, data, cap, "\"generating\":\"0\""));

  observer = ws_open(port);
  CHECK(observer >= 0);
  CHECK(!until(observer, data, cap, "\"stopped\":\"1\"") &&
        !json_field(data, "id", retained_id, sizeof(retained_id)) &&
        !strcmp(retained_id, id) &&
        !json_field(data, "revision", revision, sizeof(revision)));
  demo_www_base64((const unsigned char *)edited, sizeof(edited) - 1, payload);
  CHECK(!until(observer, data, cap, payload) &&
        strstr(data, "\"type\":\"queue_text\"") &&
        !until(observer, data, cap, "\"type\":\"replay_end\""));
  close(observer);
  observer = -1;
  (void)snprintf(request, sizeof(request),
                 "action=promote&view=deferred&request=retry-edit&request_seq=4"
                 "&id=%s&revision=%s",
                 id, revision);
  CHECK(!ws_text(client, request));
  {
    int accepted = 0, quoted = 0, opcode;
    double deadline = read_clock_ms() + read_timeout_ms;
    while (!accepted || !quoted) {
      CHECK(read_clock_ms() < deadline &&
            ws_read(client, data, cap, &opcode) >= 0);
      if (strstr(data, "\"request\":\"retry-edit\"")) {
        CHECK(strstr(data, "\"type\":\"accepted\""));
        accepted = 1;
      }
      quoted |= strstr(data, payload) && strstr(data, "\"role\":\"user\"");
    }
  }
  CHECK(!write_all(gate, "\n", 1));
  return 0;
cleanup:
  if (observer >= 0)
    close(observer);
  return -1;
}

static int approval_edits(int fd, unsigned short port, char *data, size_t cap) {
  const char *original =
      "Demo queued request #1: Summarize the next steps before continuing.";
  char id[128], revision[128], request[1024];
  int held, steer, observer, status;
  if (queued_text(fd, data, cap, original, id, revision, &held, &steer, NULL) ||
      !held || steer)
    return -1;
  snprintf(request, sizeof(request),
           "action=edit&view=approvals&request=unchanged&request_seq=1&id=%s&"
           "revision=%s&text=Demo+queued+request+%%231%%3A+Summarize+the+next+"
           "steps+before+continuing.",
           id, revision);
  if (ws_text(fd, request) ||
      until(fd, data, cap, "\"request\":\"unchanged\"") ||
      !strstr(data, "\"type\":\"accepted\""))
    return -1;
  observer = ws_open(port);
  if (observer < 0)
    return -1;
  status = queued_text(observer, data, cap, original, id, revision, &held,
                       &steer, NULL);
  close(observer);
  if (status || !held || steer)
    return -1;
  snprintf(request, sizeof(request),
           "action=edit&view=approvals&request=changed&request_seq=2&id=%s&"
           "revision=%s&text=Revised+approval+text",
           id, revision);
  if (ws_text(fd, request) ||
      queued_text(fd, data, cap, "Revised approval text", id, revision, &held,
                  &steer, "changed") ||
      !held || steer)
    return -1;
  return 0;
}
/* Inspect raw producer deltas, carrying only a short suffix across WS frames.
 */
static int chart_turns(int fd, char *data, size_t cap) {
  static const char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  unsigned int kinds = 0;
  int turn;
  for (turn = 1; turn <= 9; ++turn) {
    char request[160], id[64] = {0}, tail[96] = {0};
    size_t used = 0;
    int chart = 0, kind = 0, frames;
    snprintf(request, sizeof(request),
             "action=send&request=chart-%d&view=charts&request_seq=%d&text="
             "chart+turn+%d",
             turn, turn, turn);
    if (ws_text(fd, request))
      return -1;
    for (frames = 0; frames < 2000; ++frames) {
      int opcode;
      if (ws_read(fd, data, cap, &opcode) < 0)
        return -1;
      if (opcode != 1)
        continue;
      if (strstr(data, "\"type\":\"error\""))
        return -1;
      if (strstr(data, "\"type\":\"begin\"") &&
          strstr(data, "\"role\":\"assistant\"")) {
        const char *start = strstr(data, "\"id\":\""), *end;
        size_t length;
        if (!start || !(end = strchr(start + 6, '"')))
          return -1;
        length = (size_t)(end - start) + 1;
        if (length >= sizeof(id))
          return -1;
        memcpy(id, start, length);
        id[length] = 0;
      }
      if (strstr(data, "\"type\":\"delta\"") &&
          strstr(data, "\"role\":\"assistant\"")) {
        const char *encoded = strstr(data, "\"data\":\"");
        unsigned int value = 0, bits = 0;
        if (!encoded)
          return -1;
        for (encoded += 8; *encoded && *encoded != '"' && *encoded != '=';
             ++encoded) {
          const char *digit = strchr(alphabet, *encoded);
          if (!digit)
            return -1;
          value = (value << 6) | (unsigned int)(digit - alphabet);
          bits += 6;
          if (bits >= 8) {
            bits -= 8;
            if (used + 1 == sizeof(tail))
              memmove(tail, tail + 1, --used);
            tail[used++] = (char)((value >> bits) & 255);
            tail[used] = 0;
            if (strstr(tail, "mdf-"))
              chart = 1;
            if (strstr(tail, "mdf-bar-chart") ||
                strstr(tail, "mdf-horizontal-bar-chart"))
              kind = 1;
            if (strstr(tail, "mdf-vertical-bar-chart"))
              kind = 2;
            if (strstr(tail, "mdf-tile-chart"))
              kind = 4;
          }
        }
      }
      if (id[0] && strstr(data, "\"type\":\"end\"") && strstr(data, id))
        break;
    }
    if (frames == 2000 || chart != (turn % 3 == 0) || (chart && !kind))
      return -1;
    kinds |= (unsigned int)kind;
  }
  return kinds == 7 ? 0 : -1;
}
static int completion_file(const char *root, const char *name, int directory) {
  char path[8192];
  int fd;
  if (snprintf(path, sizeof(path), "%s/%s", root, name) >= (int)sizeof(path))
    return -1;
  if (directory)
    return mkdir(path, 0700);
  fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  return fd < 0 ? -1 : close(fd);
}
static void remove_tree(const char *root) {
  DIR *d = opendir(root);
  struct dirent *entry;
  if (!d)
    return;
  while ((entry = readdir(d)) != NULL) {
    char path[8192];
    struct stat info;
    if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
      continue;
    if (snprintf(path, sizeof(path), "%s/%s", root, entry->d_name) >=
            (int)sizeof(path) ||
        lstat(path, &info))
      continue;
    if (S_ISDIR(info.st_mode))
      remove_tree(path);
    else
      unlink(path);
  }
  closedir(d);
  rmdir(root);
}
static int check_owner_form_schedule(void) {
  demo_forms_t *forms = NULL;
  demo_form_ref_t pending[DEMO_FORM_COUNT];
  double due;
  int failed = 1;
  CHECK(!setenv("SOFTLINE_CHAT_FORM_DEMO", "1", 1));
  forms = demo_forms_open(NULL, NULL, 0, NULL, NULL, NULL);
  unsetenv("SOFTLINE_CHAT_FORM_DEMO");
  CHECK(forms);
  demo_forms_owner(forms, NULL);
  CHECK(!demo_forms_due(forms) && demo_forms_tick(forms, 500) == SL_OK &&
        !demo_forms_snapshot(forms, pending));
  demo_forms_start(forms, 500);
  due = demo_forms_due(forms);
  CHECK(due >= 510 && due <= 520);
  demo_forms_start(forms, 501);
  CHECK(demo_forms_due(forms) == due &&
        demo_forms_tick(forms, due - 1) == SL_OK &&
        !demo_forms_snapshot(forms, pending));
  CHECK(demo_forms_tick(forms, due) == SL_OK &&
        demo_forms_snapshot(forms, pending) == 1 &&
        demo_forms_due(forms) > due);
  failed = 0;
cleanup:
  demo_forms_close(forms);
  return failed;
}

int main(int argc, char **argv) {
  enum { HTTP_CAPACITY = 1024 * 1024 };
  char root[4096] = {0}, *data = malloc(SL_WWW_FRAME_MAX + 1),
       *http = malloc(HTTP_CAPACITY), path[4096] = {0};
  int pipes[2] = {-1, -1}, fd = -1, one = -1, two = -1, status, opcode,
      failed = 1;
  pid_t child = -1, owner = -1;
  int slave = -1, dual = 0, charts, edits, approvals, simulation, terminal,
      terminal_lock, handoff, failed_handoff, local_web, gate[2] = {-1, -1};
  int forms = argc == 3 && !strcmp(argv[2], "forms");
  int forms_remote = argc == 5 && !strcmp(argv[3], "forms-remote");
#ifdef SOFTLINE_CBOR_TCP
  demo_link_t approval_link;
#endif
  char epoch[96];
  const char *mode = argc >= 4 ? argv[3] : "";
  int cancellation = !strncmp(mode, "cancel-", 7);
  int quote_failure = !strcmp(mode, "cancel-quote-failure");
  int seam_failure = !strcmp(mode, "cancel-seam-failure");
  int deferred_failure =
      seam_failure || !strcmp(mode, "cancel-deferred-failure");
  int cancel_remote = argc == 5 && cancellation;
  unsigned short queue_port = 0, owner_web_port = 0;
  unsigned short port;
  static const unsigned char png[16] = {137, 80,  78, 71, 13, 10, 26, 10,
                                        0,   255, 1,  2,  3,  4,  5,  6};
  (void)signal(SIGPIPE, SIG_IGN);
#ifdef SOFTLINE_CBOR_TCP
  demo_link_init(&approval_link, -1);
#endif
  CHECK((argc == 2 || argc == 4 || argc == 5 || forms) && data && http);
  if (argc == 2) {
    int enabled;
    CHECK(!check_owner_form_schedule());
    unsetenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL");
    CHECK(!demo_www_terminal_lock_environment(&enabled) && !enabled);
    CHECK(!setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL", "1", 1));
    CHECK(!demo_www_terminal_lock_environment(&enabled) && enabled);
    CHECK(!setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL", "0", 1));
    CHECK(!demo_www_terminal_lock_environment(&enabled) && !enabled);
    CHECK(!setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL", "invalid", 1));
    CHECK(demo_www_terminal_lock_environment(&enabled) < 0 && errno == EINVAL);
    unsetenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL");
  }
  charts = !strncmp(mode, "charts-", 7);
  edits = !strncmp(mode, "edits-", 6);
  approvals = !strncmp(mode, "approvals-", 10);
  simulation = !strncmp(mode, "simulation-", 11);
  terminal = !strncmp(mode, "terminal-", 9);
  terminal_lock = !strncmp(mode, "terminal-lock-", 14);
  handoff = !strncmp(mode, "handoff-", 8);
  failed_handoff = !strncmp(mode, "handoff-failed-", 15);
  if (charts)
    mode += 7;
  if (edits)
    mode += 6;
  if (approvals)
    mode += 10;
  if (simulation)
    mode += 11;
  if (terminal)
    mode += terminal_lock ? 14 : 9;
  if (handoff)
    mode += failed_handoff ? 15 : 8;
  if (cancellation)
    mode += 7;
  if (quote_failure || deferred_failure)
    mode = "local";
  local_web = argc == 4 && !handoff &&
              (!strcmp(mode, "local") || !strcmp(mode, "dual"));
  dual =
      forms || forms_remote || !strcmp(mode, "dual") || !strcmp(mode, "remote");
  CHECK(snprintf(root, sizeof(root), "%s/www-mock-XXXXXX", argv[1]) <
            (int)sizeof(root) &&
        mkdtemp(root));
  CHECK(!completion_file(root, "README.md", 0));
  CHECK(!completion_file(root, "examples", 1));
  CHECK(!completion_file(root, "examples/chat.c", 0));
  CHECK(!completion_file(root, "examples/other.c", 0));
  CHECK(!completion_file(root, "space dir", 1));
  CHECK(!completion_file(root, "space dir/file.txt", 0));
  CHECK(!completion_file(root, "caf\303\251.c", 0));
  CHECK(!completion_file(root, "icon@2x.png", 0));
  CHECK(!completion_file(root, "@literal.txt", 0));
  CHECK(!completion_file(root, "many", 1));
  {
    size_t i;
    for (i = 0; i < 300; ++i) {
      char name[64];
      snprintf(name, sizeof(name), "many/item%03lu", (unsigned long)i);
      CHECK(!completion_file(root, name, 0));
    }
  }
  CHECK(pipe(pipes) == 0);
  if (edits || cancellation)
    CHECK(pipe(gate) == 0);
  if (argc == 5) {
    char line[1024];
    unsigned int parsed = 0, web = 0;
    size_t at = 0;
    owner = fork();
    CHECK(owner >= 0);
    if (!owner) {
      if (chdir(root) || dup2(pipes[1], STDOUT_FILENO) < 0)
        _exit(2);
      close(pipes[0]);
      setenv("SOFTLINE_WEB", forms_remote || cancel_remote ? "1" : "0", 1);
      setenv("SOFTLINE_WEB_PORT", "0", 1);
      setenv("SOFTLINE_CHAT_FORM_DEMO", forms_remote ? "1" : "0", 1);
      if (forms_remote && setenv("SOFTLINE_CHAT_CHAR_MS", "0", 1))
        _exit(2);
      if (cancel_remote && setenv("SHELL", "/bin/sh", 1))
        _exit(2);
      setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL", handoff ? "1" : "0",
             1);
      if (edits || cancellation)
        inherited_gate(gate);
      execl(argv[4], argv[4], "0", (char *)NULL);
      _exit(2);
    }
    close(pipes[1]);
    pipes[1] = -1;
    while (!parsed || ((forms_remote || cancel_remote) && !web)) {
      char c;
      CHECK(read_all(pipes[0], &c, 1) == 0);
      if (c == '\n') {
        line[at] = 0;
        (void)sscanf(line, "LISTEN 127.0.0.1 %u", &parsed);
        (void)sscanf(line, "WEB http://127.0.0.1:%u", &web);
        at = 0;
      } else if (at + 1 < sizeof(line))
        line[at++] = c;
    }
    CHECK(parsed <= 65535 && web <= 65535);
    queue_port = (unsigned short)parsed;
    owner_web_port = (unsigned short)web;
    close(pipes[0]);
    pipes[0] = -1;
    CHECK(pipe(pipes) == 0);
  }
  if (dual) {
    struct winsize size = {24, 80, 0, 0};
    CHECK(openpty(&terminal_fd, &slave, NULL, NULL, &size) == 0);
  }
  if (dual && !forms) {
    sl_config_t config;
    sl_t *seed;
    int null_fd = open("/dev/null", O_RDWR);
    CHECK(null_fd >= 0);
    sl_config_init(&config);
    config.input_fd = config.output_fd = null_fd;
    seed = sl_create_with_config(&config);
    CHECK(seed &&
          sl_history_open(seed, "softline.examples.chat", root) == SL_OK &&
          sl_history_add(seed, "history seed") == SL_OK);
    sl_destroy(seed);
    close(null_fd);
  }
  child = fork();
  CHECK(child >= 0);
  if (!child) {
    close(pipes[0]);
    unsetenv("SOFTLINE_WEB_WELCOME");
    unsetenv("SOFTLINE_WEB_BANNER");
    if (argc >= 4) {
      if (chdir(root) || dup2(pipes[1], STDOUT_FILENO) < 0 ||
          dup2(pipes[1], STDERR_FILENO) < 0 || setenv("SOFTLINE_WEB", "1", 1) ||
          setenv("SOFTLINE_WEB_PORT", "0", 1) ||
          setenv("SOFTLINE_HISTORY_DIR", root, 1) ||
          setenv("SOFTLINE_CHAT_APPROVAL_DEMO", approvals ? "1" : "0", 1) ||
          setenv("SOFTLINE_CHAT_CHAR_MS", "0", 1))
        _exit(2);
      if (setenv("SOFTLINE_WEB_DISABLE_PROMPT_DURING_TERMINAL",
                 terminal_lock || (handoff && argc != 5) ? "1" : "0", 1))
        _exit(2);
      if (handoff &&
          setenv("SHELL",
                 failed_handoff ? "/softline-no-such-shell" : "/bin/sh", 1))
        _exit(2);
      if (approvals && (setenv("SOFTLINE_CHAT_APPROVAL_MS", "50", 1) ||
                        setenv("SOFTLINE_CHAT_APPROVAL_SEED", "1", 1)))
        _exit(2);
      if (forms_remote && setenv("SOFTLINE_CHAT_FORM_DEMO", "0", 1))
        _exit(2);
      if (local_web &&
          setenv("SOFTLINE_CHAT_FORM_DEMO", cancellation ? "0" : "1", 1))
        _exit(2);
      if (deferred_failure && setenv("SOFTLINE_TEST_DEFERRED_EDIT", "1", 1))
        _exit(2);
      if (dual) {
        close(terminal_fd);
        if (dup2(slave, STDIN_FILENO) < 0 || dup2(slave, STDOUT_FILENO) < 0)
          _exit(2);
        close(slave);
      }
      unsetenv("SOFTLINE_CHAT_IMAGE_DIR");
      unsetenv("SOFTLINE_CHAT_IMAGE_MAX_BYTES");
      unsetenv("SOFTLINE_WEB_TERMINAL_ISOLATION");
      if (edits || cancellation)
        inherited_gate(gate);
      if (argc == 5) {
        char number[16];
        (void)snprintf(number, sizeof(number), "%u", (unsigned int)queue_port);
        execl(argv[2], argv[2], "127.0.0.1", number, (char *)NULL);
      } else if (dual)
        execl(argv[2], argv[2], (char *)NULL);
      else
        execl(argv[2], argv[2], !strcmp(mode, "owner") ? "0" : "--web-only",
              (char *)NULL);
      _exit(2);
    }
    if (forms)
      close(terminal_fd);
    child_server(pipes[1], root, slave);
  }
  close(pipes[1]);
  pipes[1] = -1;
  if (slave >= 0) {
    close(slave);
    slave = -1;
  }
  if (argc >= 4) {
    char line[1024];
    unsigned int parsed = 0;
    size_t at = 0;
    while (!parsed) {
      char c;
      CHECK(read_all(pipes[0], &c, 1) == 0);
      if (c == '\n') {
        line[at] = 0;
        {
          unsigned int queue_number;
          if (sscanf(line, "LISTEN 127.0.0.1 %u", &queue_number) == 1 &&
              queue_number <= 65535)
            queue_port = (unsigned short)queue_number;
        }
        (void)sscanf(line, "WEB http://127.0.0.1:%u", &parsed);
        at = 0;
      } else if (at + 1 < sizeof(line))
        line[at++] = c;
    }
    CHECK(parsed <= 65535);
    port = (unsigned short)parsed;
  } else
    CHECK(read_all(pipes[0], &port, sizeof(port)) == 0);
  if (forms) {
    static const char first[] = "\"type\":\"form_end\",\"id\":\"chat-form-1\"";
    static const char second[] = "\"type\":\"form_end\",\"id\":\"chat-form-2\"";
    static const char first_dismiss[] =
        "\"type\":\"form_dismiss\",\"id\":\"chat-form-1\"";
    static const char second_dismiss[] =
        "\"type\":\"form_dismiss\",\"id\":\"chat-form-2\"";
    static const char native_answer[] =
        "independent ANSI draft\033anative branch\r";
    static const char native_draft[] = "\033aunsent answer";
    size_t cap = SL_WWW_FRAME_MAX + 1;
    one = ws_open(port);
    two = ws_open(port);
    CHECK(one >= 0 && two >= 0);
    CHECK(!until(one, data, cap, first) && !until(two, data, cap, first));
    CHECK(!until(one, data, cap, second) && !until(two, data, cap, second));
    CHECK(!write_all(terminal_fd, native_answer, sizeof(native_answer) - 1));
    CHECK(!until(one, data, cap, first_dismiss));
    CHECK(!until(two, data, cap, first_dismiss));
    CHECK(!ws_text(one, "action=form_result&id=chat-form-1&choice=answer&"
                        "f_answer=duplicate"));
    CHECK(!until(one, data, cap, first_dismiss));
    fd = ws_open(port);
    CHECK(fd >= 0);
    do {
      CHECK(ws_read(fd, data, cap, &opcode) >= 0);
      CHECK(!strstr(data, "\"id\":\"chat-form-1\""));
    } while (!strstr(data, second));
    CHECK(!write_all(terminal_fd, native_draft, sizeof(native_draft) - 1));
    CHECK(!terminal_until("unsent answer"));
    CHECK(!ws_text(two, "action=form_result&id=chat-form-2&choice=answer&"
                        "f_answer=web+branch"));
    CHECK(!until(one, data, cap, second_dismiss));
    CHECK(!until(two, data, cap, second_dismiss));
    CHECK(!until(fd, data, cap, second_dismiss));
    CHECK(!write_all(terminal_fd, "\r", 1));
    CHECK(read_with_pty(pipes[0], data, 1, read_clock_ms() + read_timeout_ms) ==
          0);
    CHECK(waitpid(child, &status, 0) == child);
    child = -1;
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    failed = 0;
    goto cleanup;
  }
  close(pipes[0]);
  pipes[0] = -1;
  if (forms_remote) {
    static const char choice_command[] = "/form choice\r";
    static const char form_command[] = "/form fields\r";
    static const char question_draft[] = "\033aunsent answer";
    char approval[64], question[64], form[64], request[256];
    size_t cap = SL_WWW_FRAME_MAX + 1;
    one = ws_open(port);
    two = ws_open(owner_web_port);
    CHECK(one >= 0 && two >= 0);
    CHECK(!empty_replay(two, data, cap));
    CHECK(!write_all(terminal_fd, choice_command, sizeof(choice_command) - 1));
    CHECK(!until_form(one, data, cap, "form_end", NULL));
    CHECK(!json_field(data, "id", form, sizeof(form)));
    CHECK(!until_form(two, data, cap, "form_end", form));
    CHECK(!write_all(terminal_fd, "\033a\033c", 4));
    CHECK(!until_form(one, data, cap, "form_dismiss", form));
    CHECK(!until_form(two, data, cap, "form_dismiss", form));
    CHECK(!ws_text(two, "action=send&view=forms-owner&request=approval&"
                        "request_seq=1&text=%2Fform+approval"));
    CHECK(!until_form(one, data, cap, "form_end", NULL));
    CHECK(!json_field(data, "id", approval, sizeof(approval)));
    CHECK(!ws_text(two, "action=send&view=forms-owner&request=question&"
                        "request_seq=2&text=%2Fform+question"));
    CHECK(!until_form(one, data, cap, "form_end", NULL));
    CHECK(!json_field(data, "id", question, sizeof(question)) &&
          strcmp(approval, question));
    CHECK(!until_form(two, data, cap, "form_end", approval));
    CHECK(!until_form(two, data, cap, "form_end", question));
    CHECK(!write_all(terminal_fd, "\033r", 2));
    CHECK(!until_form(one, data, cap, "form_dismiss", approval));
    CHECK(!until_form(one, data, cap, "form_end", question));
    CHECK(!write_all(terminal_fd, "\033a \rx", 5));
    CHECK(!until_form(one, data, cap, "form_dismiss", approval));
    CHECK(!until_form(two, data, cap, "form_dismiss", approval));
    CHECK(!write_all(terminal_fd, form_command, sizeof(form_command) - 1));
    CHECK(!until_form(one, data, cap, "form_end", NULL));
    CHECK(!json_field(data, "id", form, sizeof(form)) &&
          strcmp(question, form));
    CHECK(!until_form(two, data, cap, "form_end", form));
    (void)snprintf(request, sizeof(request),
                   "action=form_result&id=%s&choice=accept&f_name=verify&"
                   "f_workers=oops",
                   form);
    CHECK(!ws_text(one, request));
    CHECK(!until_form(one, data, cap, "form_error", form));
    (void)snprintf(request, sizeof(request),
                   "action=form_result&id=%s&choice=accept&f_name=verify&"
                   "f_workers=2&f_verbose=false&f_primary=linux",
                   form);
    CHECK(!ws_text(one, request));
    CHECK(!until_form(one, data, cap, "form_dismiss", form));
    CHECK(!until_form(two, data, cap, "form_dismiss", form));
    CHECK(!write_all(terminal_fd, question_draft, sizeof(question_draft) - 1));
    CHECK(!terminal_until("unsent answer"));
    (void)snprintf(
        request, sizeof(request),
        "action=form_result&id=%s&choice=answer&f_answer=owner+browser",
        question);
    CHECK(!ws_text(two, request));
    CHECK(!until_form_answer(one, data, cap, question));
    CHECK(!until_form_answer(two, data, cap, question));
    CHECK(!ws_text(one, request));
    CHECK(!until_form(one, data, cap, "form_dismiss", question));
    failed = 0;
    goto cleanup;
  }
#ifdef SOFTLINE_CBOR_TCP
  if ((approvals || simulation) && !strcmp(mode, "owner")) {
    demo_packet_t hello = {0};
    int native = connect_to(queue_port);
    CHECK(native >= 0);
    demo_link_init(&approval_link, native);
    demo_put_number(&hello, DEMO_HELLO);
    demo_put_string(&hello, "web-approval-observer");
    demo_put_number(&hello, 0);
    demo_put_number(&hello, 0);
    demo_put_number(&hello, approvals ? 1 : 0);
    demo_put_number(&hello, 50);
    demo_put_number(&hello, 1);
    CHECK(!demo_link_queue(&approval_link, &hello) &&
          !demo_link_flush(&approval_link));
  }
#endif
  if (argc == 2) {
    char authority[128];
    unsigned int other = port == 65535 ? 65534u : (unsigned int)port + 1;
    (void)snprintf(authority, sizeof(authority), "Host: LOCALHOST:%u\r\n",
                   (unsigned int)port);
    CHECK(!check_http_host(port, authority, "HTTP/1.1 200"));
    CHECK(!check_http_host(port, "Host: site.invalid\r\n", "HTTP/1.1 400"));
    CHECK(
        !check_http_host(port, "Host: localhost.invalid\r\n", "HTTP/1.1 400"));
    CHECK(!check_http_host(port, "Host: localhost\r\nHost: localhost\r\n",
                           "HTTP/1.1 400"));
    CHECK(!check_http_host(port, "", "HTTP/1.1 400"));
    (void)snprintf(authority, sizeof(authority), "Host: 127.0.0.1:%u\r\n",
                   other);
    CHECK(!check_http_host(port, authority, "HTTP/1.1 400"));
  }
  CHECK(http_get(port, "/", http, HTTP_CAPACITY) == 0);
  CHECK(strstr(http, "200 OK") &&
        strstr(http, "<div id=\"welcome-text\"></div>") &&
        strstr(http, "id=\"send\""));
  {
    const char *motion = getenv("SOFTLINE_WEB_ANIMATIONS");
    int expected = motion && !strcmp(motion, "1");
    CHECK(!!strstr(http, "./motion.css") == expected &&
          !!strstr(http, "./motion.js") == expected);
  }
  CHECK(http_get(port, "/config.json", http, HTTP_CAPACITY) == 0 &&
        strstr(http, "200 OK"));
  if (argc == 2)
    CHECK(strstr(http, "\"welcome\":\"\"") &&
          strstr(http, "\"banner\":\"<svg aria-label='host banner'></svg>\""));
  else
    CHECK(strstr(http, "\"welcome\":\"Welcome to softline\"") &&
          strstr(http, "./assets/c89-cube/index.html") &&
          strstr(http, "sandbox=\\\"allow-scripts\\\""));
  if (argc == 2 || !strcmp(mode, "owner")) {
    static const char *const cube_assets[][3] = {
        {"/assets/c89-cube/index.html", "text/html", "data-cube-stage"},
        {"/assets/c89-cube/cube.css", "text/css", ".cube-stage.is-live canvas"},
        {"/assets/c89-cube/c89-cube.js", "text/javascript", "WebGLRenderer"},
        {"/assets/c89-cube/c89-cube-model.js", "text/javascript",
         "C89CubeModel"},
        {"/assets/c89-cube/c89-mark-clear.svg", "image/svg+xml", "<svg"},
        {"/assets/c89-cube/three.min.js", "text/javascript",
         "Three.js Authors"},
        {"/licenses/c89-cube.txt", "text/plain", "C89 Systems AB"},
        {"/licenses/three.js.txt", "text/plain", "The MIT License"}};
    size_t i;
    for (i = 0; i < sizeof(cube_assets) / sizeof(cube_assets[0]); ++i) {
      CHECK(!http_get(port, cube_assets[i][0], http, HTTP_CAPACITY));
      CHECK(strstr(http, "200 OK") && strstr(http, cube_assets[i][1]) &&
            strstr(http, cube_assets[i][2]));
    }
  }
  one = ws_open(port);
  two = ws_open(port);
  CHECK(one >= 0 && two >= 0);
  if (deferred_failure) {
    CHECK(!deferred_start_failure(one, gate[1], port, data,
                                  SL_WWW_FRAME_MAX + 1, seam_failure));
    failed = 0;
    goto cleanup;
  }
  if (cancellation) {
    static const char cancelled[] = "\"text\":\"Operation cancelled.\"";
    size_t cap = SL_WWW_FRAME_MAX + 1;
    char first[128], queued[128], revision[128], command[512], busy_send[512];
    char first_generation[64], generation[64];
    int worker_failure = 0;
#ifdef __linux__
    worker_failure = local_web && !dual && !quote_failure && geteuid() != 0;
#endif
    read_timeout_ms = 3000;
    CHECK(!until(one, data, cap, "\"type\":\"replay_end\""));
    CHECK(!until(two, data, cap, "\"type\":\"replay_end\""));
    CHECK(!ws_text(one, "action=send&view=cancel&request=active&request_seq=1"
                        "&text=Start+a+turn"));
    CHECK(!until(one, data, cap, "\"busy\":\"1\"") &&
          strstr(data, "\"generating\":\"1\"") &&
          !json_field(data, "generation", first_generation,
                      sizeof(first_generation)) &&
          *first_generation);
    CHECK(!until(two, data, cap, "\"busy\":\"1\""));
    CHECK(!ws_text(one, "action=send&view=cancel&request=older&request_seq=2"
                        "&text=Older+prompt"));
    CHECK(!until(one, data, cap, "\"request\":\"older\"") &&
          strstr(data, "\"type\":\"accepted\""));
    CHECK(!ws_text(one, "action=send&view=cancel&request=queued&request_seq=3"
                        "&text=Queued+prompt"));
    CHECK(!until(one, data, cap, "\"request\":\"queued\"") &&
          strstr(data, "\"type\":\"accepted\""));
    if (local_web && dual) {
      CHECK(!ws_text(one,
                     "action=send&view=terminal-edit&request=terminal-edit&"
                     "request_seq=1&text=Terminal+edit"));
      CHECK(!until(one, data, cap, "\"request\":\"terminal-edit\"") &&
            strstr(data, "\"type\":\"accepted\""));
    }
    /* Leave the response waiting at the gate during cancellation. */
    (void)snprintf(command, sizeof(command),
                   "action=cancel&request=stop-first&generation=%s",
                   first_generation);
    if (cancel_remote) {
      int paused, sent, early;
      CHECK(!kill(owner, SIGSTOP));
      paused =
          waitpid(owner, &status, WUNTRACED) == owner && WIFSTOPPED(status);
      sent = !ws_text(one, command);
      read_timeout_ms = 250;
      early = sent && !until(one, data, cap, "\"request\":\"stop-first\"");
      read_timeout_ms = 3000;
      CHECK(!kill(owner, SIGCONT) && paused && sent && !early);
      {
        int accepted = 0, stopped = 0;
        double deadline = read_clock_ms() + read_timeout_ms;
        while (!accepted || !stopped) {
          CHECK(read_clock_ms() < deadline &&
                ws_read(one, data, cap, &opcode) >= 0);
          if (strstr(data, "\"request\":\"stop-first\"")) {
            CHECK(strstr(data, "\"type\":\"accepted\""));
            accepted = 1;
          }
          stopped |= strstr(data, cancelled) && strstr(data, "\"busy\":\"0\"");
        }
      }
    } else {
      CHECK(!ws_text(one, command));
      CHECK(!until(one, data, cap, cancelled) &&
            strstr(data, "\"type\":\"status\"") &&
            strstr(data, "\"busy\":\"0\""));
    }
    CHECK(!until(two, data, cap, cancelled) &&
          strstr(data, "\"type\":\"status\"") &&
          strstr(data, "\"busy\":\"0\""));
    close(two);
    two = ws_open(port);
    CHECK(two >= 0);
    CHECK(!until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", first, sizeof(first)));
    CHECK(!until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", queued, sizeof(queued)) &&
          strcmp(first, queued) &&
          !json_field(data, "revision", revision, sizeof(revision)));
    CHECK(!until(two, data, cap, "\"type\":\"replay_end\""));
    (void)snprintf(command, sizeof(command),
                   "action=edit&view=cancel&request=edit-paused&request_seq=4"
                   "&id=%s&revision=%s&text=Edited+prompt",
                   queued, revision);
    CHECK(!ws_text(one, command));
    CHECK(!until(one, data, cap, "\"request\":\"edit-paused\"") &&
          strstr(data, "\"type\":\"accepted\""));
    (void)snprintf(command, sizeof(command),
                   "action=promote&view=cancel&request=stale-send&request_seq=5"
                   "&id=%s&revision=%s",
                   queued, revision);
    CHECK(!ws_text(one, command));
    CHECK(!until(one, data, cap, "\"request\":\"stale-send\"") &&
          strstr(data, "\"type\":\"error\""));
    close(two);
    two = ws_open(port);
    CHECK(two >= 0);
    CHECK(!until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", revision, sizeof(revision)) &&
          !strcmp(revision, first));
    CHECK(!until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", revision, sizeof(revision)) &&
          !strcmp(revision, queued) &&
          !json_field(data, "revision", revision, sizeof(revision)));
    CHECK(!until(two, data, cap, "\"type\":\"replay_end\""));
#ifdef __linux__
    if (worker_failure || quote_failure) {
      struct rlimit original, no_workers;
      char edit[512], saved_revision[128];
      int rejected;
      (void)snprintf(command, sizeof(command),
                     "action=promote&view=start-failure&request=failed-start&"
                     "request_seq=1&id=%s&revision=%s",
                     queued, revision);
      (void)snprintf(
          edit, sizeof(edit),
          "action=edit&view=start-failure&request=edit-failed-start&"
          "request_seq=2&id=%s&revision=%s&text=Retry+prompt&promote=1",
          queued, revision);
      /* Fail worker creation without disturbing the live WebSocket. */
      if (worker_failure) {
        CHECK(prlimit(child, RLIMIT_NPROC, NULL, &original) == 0);
        no_workers = original;
        no_workers.rlim_cur = 0;
        CHECK(prlimit(child, RLIMIT_NPROC, &no_workers, NULL) == 0);
      }
      rejected = !ws_text(two, command) &&
                 !until(two, data, cap, "\"request\":\"failed-start\"") &&
                 strstr(data, "\"type\":\"error\"") && !ws_text(two, edit) &&
                 !until(two, data, cap, "\"request\":\"edit-failed-start\"") &&
                 strstr(data, "\"type\":\"error\"") &&
                 !json_field(data, "revision", saved_revision,
                             sizeof(saved_revision)) &&
                 *saved_revision && strcmp(saved_revision, revision);
      if (worker_failure)
        CHECK(prlimit(child, RLIMIT_NPROC, &original, NULL) == 0);
      CHECK(rejected);
      CHECK(!ws_text(two, edit) &&
            !until(two, data, cap, "\"request\":\"edit-failed-start\"") &&
            strstr(data, "\"type\":\"error\"") &&
            !json_field(data, "revision", revision, sizeof(revision)) &&
            !strcmp(revision, saved_revision));
    }
#endif
    if (worker_failure || quote_failure)
      (void)snprintf(command, sizeof(command),
                     "action=edit&view=cancel&request=send-paused&request_seq=6"
                     "&id=%s&revision=%s&text=Retry+prompt&promote=1",
                     queued, revision);
    else
      (void)snprintf(
          command, sizeof(command),
          "action=promote&view=cancel&request=send-paused&request_seq=6"
          "&id=%s&revision=%s",
          queued, revision);
    CHECK(!ws_text(two, command));
    {
      int accepted = 0, quoted = 0, busy = 0;
      const char *quote = worker_failure || quote_failure
                              ? "\"data\":\"UmV0cnkgcHJvbXB0\""
                              : "\"data\":\"RWRpdGVkIHByb21wdA==\"";
      while (!accepted || !quoted || !busy) {
        CHECK(ws_read(two, data, cap, &opcode) >= 0);
        if (strstr(data, "\"request\":\"send-paused\"")) {
          CHECK(strstr(data, "\"type\":\"accepted\""));
          accepted = 1;
        }
        quoted |= strstr(data, quote) != NULL;
        busy |= strstr(data, "\"generating\":\"1\"") != NULL;
      }
    }
    close(two);
    two = ws_open(port);
    CHECK(two >= 0);
    CHECK(!until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", revision, sizeof(revision)) &&
          !strcmp(revision, first) &&
          !json_field(data, "revision", revision, sizeof(revision)));
    (void)snprintf(busy_send, sizeof(busy_send),
                   "action=promote&view=cancel-retry&request=send-while-busy&"
                   "request_seq=1&id=%s&revision=%s",
                   first, revision);
    CHECK(!ws_text(two, busy_send));
    CHECK(!until(two, data, cap, "\"request\":\"send-while-busy\"") &&
          strstr(data, "\"type\":\"error\""));
    {
      int held, steer;
      char fresh_revision[128];
      const char *request = "fresh-send";
      if (local_web && dual) {
        static const char fresh[] = "Fresh ordinary prompt\r";
        CHECK(!write_all(terminal_fd, fresh, sizeof(fresh) - 1));
        request = NULL;
      } else {
        CHECK(!ws_text(two, "action=send&view=cancel-fresh&request=fresh-send&"
                            "request_seq=1&text=Fresh+ordinary+prompt"));
      }
      CHECK(!queued_text(two, data, cap, "Fresh ordinary prompt", queued,
                         fresh_revision, &held, &steer, request) &&
            !held && !steer);
    }
    if (local_web && !dual) {
      int steered = 0;
      CHECK(!ws_text(two, "action=steer&view=cancel-steer&request=fresh-steer&"
                          "request_seq=1&text=Fresh+steer"));
      CHECK(!until(two, data, cap, "\"request\":\"fresh-steer\"") &&
            strstr(data, "\"type\":\"accepted\""));
      CHECK(!write_all(gate[1], "\n", 1));
      /* The paused row ahead of the steer must not prevent seam delivery. */
      do {
        CHECK(ws_read(two, data, cap, &opcode) >= 0);
        steered |= strstr(data, "\"role\":\"user\"") &&
                   strstr(data, "\"data\":\"RnJlc2ggc3RlZXI=\"");
      } while (!strstr(data, "\"busy\":\"0\""));
      CHECK(steered);
    } else {
      CHECK(!write_all(gate[1], "\n", 1));
    }
    /* A fresh ordinary prompt runs after the promoted turn. Older rows are
     * still paused, so they cannot take the next turn. */
    do {
      CHECK(
          !until(two, data, cap, "\"data\":\"RnJlc2ggb3JkaW5hcnkgcHJvbXB0\""));
    } while (!strstr(data, "\"role\":\"user\""));
    CHECK(!until(two, data, cap, "\"generating\":\"1\"") &&
          !json_field(data, "generation", generation, sizeof(generation)) &&
          *generation && strcmp(first_generation, generation));
    (void)snprintf(command, sizeof(command),
                   "action=cancel&request=stale-stop&generation=%s",
                   first_generation);
    CHECK(!ws_text(two, command));
    CHECK(!until(two, data, cap, "\"request\":\"stale-stop\"") &&
          strstr(data, "\"type\":\"error\""));
    if (dual) {
      CHECK(!until(one, data, cap, "\"busy\":\"1\""));
      CHECK(!write_all(terminal_fd, "\033", 1));
      CHECK(!until(one, data, cap, cancelled) &&
            strstr(data, "\"type\":\"status\"") &&
            strstr(data, "\"busy\":\"0\""));
    } else {
      (void)snprintf(command, sizeof(command),
                     "action=cancel&request=stop-current&generation=%s",
                     generation);
      CHECK(!ws_text(two, command));
      CHECK(!until(two, data, cap, cancelled) &&
            strstr(data, "\"busy\":\"0\""));
    }
    close(two);
    two = ws_open(port);
    CHECK(two >= 0 && !until(two, data, cap, "\"stopped\":\"1\"") &&
          !json_field(data, "id", queued, sizeof(queued)) &&
          !strcmp(queued, first) &&
          !json_field(data, "revision", queued, sizeof(queued)) &&
          !strcmp(queued, revision));
    CHECK(!until(two, data, cap, "\"type\":\"replay_end\""));
    CHECK(!ws_text(two, busy_send));
    CHECK(!until(two, data, cap, "\"request\":\"send-while-busy\"") &&
          strstr(data, "\"type\":\"error\""));
    if (local_web && dual) {
      static const char recall[] = "\033e keep this draft";
      CHECK(!write_all(terminal_fd, recall, sizeof(recall) - 1));
      CHECK(!terminal_until("keep this draft"));
    }
    (void)snprintf(command, sizeof(command),
                   "action=edit&view=cancel&request=edit-send&request_seq=7"
                   "&id=%s&revision=%s&text=%s&promote=1",
                   first, revision,
                   local_web && dual ? "%2Fform+approval" : "Older+edited");
    CHECK(!ws_text(two, command));
    if (local_web && dual) {
      int accepted = 0, form = 0, held, steer;
      double deadline = read_clock_ms() + read_timeout_ms;
      do {
        CHECK(read_clock_ms() < deadline &&
              ws_read(two, data, cap, &opcode) >= 0);
        CHECK(!strstr(data, "\"generating\":\"1\""));
        if (strstr(data, "\"request\":\"edit-send\"")) {
          CHECK(strstr(data, "\"type\":\"accepted\""));
          accepted = 1;
        }
        form |= strstr(data, "\"type\":\"form_end\"") != NULL;
      } while (!accepted || !form);
      CHECK(!write_all(terminal_fd, "\r", 1));
      CHECK(!queued_text(two, data, cap, "Terminal edit keep this draft",
                         queued, revision, &held, &steer, NULL) &&
            !held && !steer);
    } else {
      CHECK(!until(two, data, cap, "\"data\":\"T2xkZXIgZWRpdGVk\""));
      CHECK(!until(two, data, cap, "\"busy\":\"1\""));
    }
    if (!strcmp(mode, "owner"))
      CHECK(!cancel_full_queue(two, data, cap));
    if (cancel_remote) {
      int held, steer, i;
      int browsers[2];
      /* Pause a real terminal-originated handoff while the response is gated.
       */
      CHECK(!write_all(terminal_fd, "!sh\r", 4));
      CHECK(!queued_text(two, data, cap, "!sh", queued, revision, &held, &steer,
                         NULL) &&
            !held && !steer);
      CHECK(!ws_text(two, "action=cancel&view=cancel"));
      CHECK(!until(two, data, cap, cancelled));
      close(two);
      two = ws_open(port);
      fd = ws_open(owner_web_port);
      CHECK(two >= 0 && fd >= 0);
      browsers[0] = fd;
      browsers[1] = two;
      for (i = 0; i < 2; ++i) {
        int browser = browsers[i];
        CHECK(!until(browser, data, cap, "\"type\":\"queue_item\"") &&
              !json_field(data, "id", first, sizeof(first)) &&
              !strcmp(first, queued) && strstr(data, "\"stopped\":\"0\"") &&
              !json_field(data, "revision", revision, sizeof(revision)));
        CHECK(!until(browser, data, cap, "\"type\":\"replay_end\""));
        (void)snprintf(command, sizeof(command),
                       "action=promote&view=shell-test&request=shell-promote&"
                       "request_seq=1&id=%s&revision=%s",
                       queued, revision);
        CHECK(!ws_text(browser, command));
        CHECK(!until(browser, data, cap, "\"request\":\"shell-promote\"") &&
              strstr(data, "\"type\":\"error\""));
      }
      /* The same paused entry remains eligible for promotion from the TUI. */
      close(two);
      two = ws_open(port);
      CHECK(two >= 0 && !until(two, data, cap, "\"type\":\"queue_item\"") &&
            !json_field(data, "id", first, sizeof(first)) &&
            !strcmp(first, queued) && strstr(data, "\"stopped\":\"0\"") &&
            !json_field(data, "revision", first, sizeof(first)) &&
            !strcmp(first, revision));
      CHECK(!until(two, data, cap, "\"type\":\"replay_end\""));
      CHECK(!write_all(terminal_fd, "\033\r", 2));
      CHECK(!terminal_state_wait(two, data, cap, 1, 0));
      CHECK(!write_all(terminal_fd, "exit\n", 5));
      CHECK(!terminal_state_wait(two, data, cap, 0, 0));
    }
    failed = 0;
    goto cleanup;
  }
  if (local_web)
    CHECK(!empty_replay(two, data, SL_WWW_FRAME_MAX + 1));
  CHECK(ws_read(one, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0 &&
        strstr(data, "\"type\":\"replay_begin\""));
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"session\"") == 0);
  CHECK(!json_field(data, "id", epoch, sizeof(epoch)));
  CHECK(strstr(data, "\"image_bytes\":\"33554432\""));
  CHECK(
      !until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"transcript_open\"") &&
      strstr(data, "\"id\":\"run-log\""));
  CHECK(
      !until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"transcript_data\"") &&
      strstr(data, "demo step 000032"));
  CHECK(
      !until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"transcript_open\"") &&
      strstr(data, "\"id\":\"worker-screen\""));
  CHECK(
      !until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"transcript_data\"") &&
      strstr(data, "\"encoding\":\"base64\""));
  CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"prompt_trim\"") &&
        strstr(data, "\"enabled\":\"1\""));
  if (handoff || terminal || argc == 2) {
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"capabilities\""));
    if (argc == 2)
      CHECK(!strstr(data, "\"terminal_unlock_command\""));
    else
      CHECK(strstr(data, "\"terminal_unlock_command\":\"/terminal-lock off\""));
  }
  {
    static const char *const triggers[] = {"/", "h", "v", "n", "@"};
    size_t i;
    for (i = 0; i < sizeof(triggers) / sizeof(triggers[0]); ++i) {
      char expected[32];
      CHECK(until(one, data, SL_WWW_FRAME_MAX + 1,
                  "\"type\":\"completion_provider\"") == 0);
      snprintf(expected, sizeof(expected), "\"trigger\":\"%s\"", triggers[i]);
      CHECK(strstr(data, expected));
      CHECK(strstr(data, i < 2 ? "\"scope\":\"start\"" : "\"scope\":\"word\""));
      CHECK(strstr(data, i == 4 ? "\"strip\":\"1\"" : "\"strip\":\"0\""));
      CHECK(strstr(data,
                   i == 0 || i == 4 ? "\"expand\":\"1\"" : "\"expand\":\"0\""));
    }
  }
  if (!handoff)
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"replay_end\""));
  if (terminal) {
#ifdef SOFTLINE_CBOR_TCP
    CHECK(!terminal_roundtrip(port, queue_port, one, root, terminal_lock, data,
                              SL_WWW_FRAME_MAX + 1));
    failed = 0;
#else
    CHECK(0);
#endif
    goto cleanup;
  }
  if (simulation) {
#ifdef SOFTLINE_CBOR_TCP
    size_t cap = SL_WWW_FRAME_MAX + 1;
    CHECK(!until(two, data, cap, "\"type\":\"session\""));
    CHECK(!offer_simulation(&approval_link, 1, "/type {3:30:3:s} first"));
    CHECK(!wait_simulation(two, data, cap, "\"text\":\"first\"",
                           "\"mode\":\"s\"", 0));
    CHECK(!assert_no_simulation(one, data, cap));
    fd = ws_open(port);
    CHECK(fd >= 0 && !until(fd, data, cap, "\"type\":\"session\""));
    CHECK(!offer_simulation(&approval_link, 2, "/type {3:30:3:q} second"));
    CHECK(!wait_simulation(two, data, cap, "\"text\":\"second\"",
                           "\"mode\":\"q\"", 0));
    CHECK(!assert_no_simulation(fd, data, cap));
    close(two);
    two = -1;
    CHECK(!assert_no_simulation(fd, data, cap));
    CHECK(!offer_simulation(&approval_link, 3, "/type third"));
    CHECK(!wait_simulation(fd, data, cap, "\"text\":\"third\"",
                           "\"mode\":\"q\"", 1));
    CHECK(!assert_no_simulation(one, data, cap));
    failed = 0;
#else
    CHECK(0);
#endif
    goto cleanup;
  }
  if (handoff) {
    CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"replay_end\""));
    CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    CHECK(!ws_text(one, "action=send&view=policy&request=off&request_seq=1"
                        "&text=%2Fterminal-lock+off"));
    CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1, 0, 0));
    CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1, 0, 0));
    CHECK(terminal_fd >= 0 && !write_all(terminal_fd, "/terminal-lock\r",
                                         sizeof("/terminal-lock\r") - 1));
    CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    CHECK(terminal_fd >= 0 && write(terminal_fd, "\033s", 2) == 2);
    CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1, 1, 1));
    CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1, 1, 1));
    if (!failed_handoff)
      CHECK(write(terminal_fd, "exit\n", 5) == 5);
    CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1, 0, 1));
    failed = 0;
    goto cleanup;
  }
  if (argc == 2)
    CHECK(ws_open_route(port, "/terminal/events", "") < 0);
  if (argc == 2) {
    static const char *const commands[] = {
        "terminal-fixture-1", "terminal-policy-on",  "terminal-fixture-2",
        "terminal-fixture-1", "terminal-policy-off", "terminal-policy-on",
        "terminal-fixture-0", "terminal-policy-off"};
    static const int counts[] = {1, 1, 2, 1, 1, 1, 0, 0};
    static const int policies[] = {0, 1, 1, 1, 0, 1, 1, 0};
    size_t index;
    for (index = 0; index < sizeof(counts) / sizeof(counts[0]); ++index) {
      char request[128];
      (void)snprintf(request, sizeof(request), "action=%s", commands[index]);
      CHECK(!ws_text(one, request));
      CHECK(!terminal_state_wait(one, data, SL_WWW_FRAME_MAX + 1,
                                 (size_t)counts[index], policies[index]));
      CHECK(!terminal_state_wait(two, data, SL_WWW_FRAME_MAX + 1,
                                 (size_t)counts[index], policies[index]));
    }
  }
  if (charts) {
    CHECK(!chart_turns(one, data, SL_WWW_FRAME_MAX + 1));
    failed = 0;
    goto cleanup;
  }
  if (approvals) {
    int edited;
    if (local_web)
      CHECK(!ws_text(one, "action=send&view=warmup&request=start&request_seq=1"
                          "&text=Start+the+chat"));
    edited = approval_edits(one, port, data, SL_WWW_FRAME_MAX + 1);
    if (edited)
      fprintf(stderr, "approval edit last frame: %s\n", data);
    CHECK(!edited);
    failed = 0;
    goto cleanup;
  }
  if (edits) {
    int edited = edit_turns(one, port, data, SL_WWW_FRAME_MAX + 1, 0);
    if (edited)
      fprintf(stderr, "edit test last frame: %s\n", data);
    CHECK(!edited);
    if (local_web && dual) {
      int classified =
          edit_status_during_response(one, data, SL_WWW_FRAME_MAX + 1);
      if (classified)
        fprintf(stderr, "edited status last frame: %s\n", data);
      CHECK(!ws_text(one, "action=cancel&view=edit-status"));
      CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "Operation cancelled."));
      CHECK(!classified);
    }
    failed = 0;
    goto cleanup;
  }
  {
    const char *prefix = "\"text\":\"demo step ";
    unsigned long first, second;
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, prefix) &&
          strstr(data, "\"type\":\"transcript_data\"") &&
          strstr(data, "\"id\":\"run-log\"") &&
          sscanf(strstr(data, prefix) + strlen(prefix), "%lu", &first) == 1);
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, prefix) &&
          sscanf(strstr(data, prefix) + strlen(prefix), "%lu", &second) == 1 &&
          second == first + 1);
  }
  if (dual)
    CHECK(write_all(terminal_fd, "independent ANSI draft\022", 23) == 0);
  CHECK(ws_send(one, 1, 0, "action=send&request=first&", 26) == 0);
  {
    const char *tail = "text=hello+world&view=test&request_seq=1";
    CHECK(ws_send(one, 0, 1, tail, strlen(tail)) == 0);
  }
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
  {
    int reply = 0, transcript = 0, running = 0, busy = 0, ran = 0, diff = 0;
    int i;
    for (i = 0;
         i < 200 && !(reply && transcript && running && busy && ran && diff);
         ++i) {
      CHECK(ws_read(two, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
      if (opcode != 1)
        continue;
      reply |= strstr(data, "aGVsbG8gd29ybGQ=") != NULL;
      transcript |= strstr(data, "\"type\":\"transcript_data\"") != NULL &&
                    strstr(data, "Responses received: 1") != NULL;
      if (strstr(data, "\"type\":\"begin\"")) {
        running |=
            strstr(data, "\"label\":\"Running Check config.ini\"") != NULL;
        busy |= strstr(data, "\"label\":\"Busy: command not started\"") != NULL;
        ran |=
            strstr(data, "\"label\":\"Ran Check config.ini (exit 0)\"") != NULL;
      }
      diff |= strstr(data, "\"format\":\"diff\"") != NULL &&
              strstr(data, "\"kind\":\"added\"") != NULL;
    }
    CHECK(reply && transcript && running && busy && ran && diff);
  }
  CHECK(!replay_cursors(port, epoch, data, SL_WWW_FRAME_MAX + 1));
  CHECK(ws_send(one, 9, 1, "p", 1) == 0);
  do {
    CHECK(ws_read(one, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
  } while (opcode != 10);
  CHECK(!strcmp(data, "p"));
  /* A repeated request is acknowledged without admitting a second prompt. */
  CHECK(ws_text(one, "action=send&request=first&text=hello+world&view=test&"
                     "request_seq=1") == 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
  CHECK(
      ws_text(
          one,
          "action=send&request=first&text=different&view=test&request_seq=1") ==
      0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"error\"") == 0);
  CHECK(ws_text(one,
                "action=send&request=invalid&text=&view=test&request_seq=2") ==
        0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"error\"") == 0 &&
        strstr(data, "\"request\":\"invalid\""));
  if (argc == 2) {
    static const char promotion[] =
        "action=promote&view=promotion&request=promoted&request_seq=1"
        "&id=paused-fixture&revision=v1";
    CHECK(!ws_text(one, "action=paused-fixture"));
    CHECK(
        !until(one, data, SL_WWW_FRAME_MAX + 1, "\"id\":\"paused-fixture\"") &&
        strstr(data, "\"stopped\":\"1\""));
    CHECK(!ws_text(one, promotion) && !ws_text(one, promotion));
    CHECK(!ws_send(one, 9, 1, "barrier", 7));
    do {
      CHECK(ws_read(one, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
      CHECK(!strstr(data, "\"request\":\"promoted\""));
    } while (opcode != 10);
    CHECK(!ws_text(one, "action=reject-promotion"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1,
                 "Queue revision changed at owner.") &&
          strstr(data, "\"type\":\"error\"") &&
          strstr(data, "\"request\":\"promoted\"") &&
          strstr(data, "\"view\":\"promotion\""));
    CHECK(!edit_turns(one, port, data, SL_WWW_FRAME_MAX + 1, 1));
    CHECK(ws_text(one, "action=send&request=deferred&text=deferred+rejection&"
                       "view=test&request_seq=2") == 0);
    CHECK(ws_send(one, 9, 1, "barrier", 7) == 0);
    do {
      CHECK(ws_read(one, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
      CHECK(!strstr(data, "\"request\":\"deferred\""));
    } while (opcode != 10);
    CHECK(ws_text(one, "action=release") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "fixture rejection") == 0 &&
          strstr(data, "\"request\":\"deferred\""));
  }
  CHECK(ws_text(one, "action=complete&request=7&text=%2Fst&cursor=3&all=0") ==
        0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"value\":\"/status\"") == 0);
  CHECK(!ws_text(one, "action=complete&request=menu&text=&cursor=0&all=1"));
  {
    int slash = 0, stream = 0, files = 0;
    for (;;) {
      CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"menu\""));
      if (strstr(data, "\"type\":\"complete_end\"")) {
        CHECK(strstr(data, "\"status\":\"ok\""));
        break;
      }
      slash |= strstr(data, "\"value\":\"/terminal-lock\"") != NULL;
      stream |= strstr(data, "\"value\":\"/stream\"") != NULL;
      files |= strstr(data, "\"value\":\"@\"") != NULL &&
               strstr(data, "\"continue\":\"1\"") != NULL;
    }
    CHECK(slash && stream && files);
  }
  {
    static const struct {
      const char *query, *first, *second;
    } batches[] = {
        {"text=%40REA&cursor=4&start=0&end=4&resolve=%40", "@README.md",
         "@examples/"},
        {"text=%40examples%2Fch&cursor=12&start=0&end=12&resolve=%"
         "40examples%2F",
         "@examples/chat.c", "@examples/other.c"},
        {"text=%2Fapprove&cursor=8&start=0&end=8&resolve=%2Fapprove",
         "/approve on", "/approve off"},
        {"text=%2Fterminal-lock&cursor=14&start=0&end=14&resolve=%2Fterminal-"
         "lock",
         "/terminal-lock on", "/terminal-lock off"},
        {"text=%2Fstream&cursor=7&start=0&end=7&resolve=%2Fstream",
         "/stream direct", "/stream llm"},
        {"text=%40many%2Fitem299&cursor=13&start=0&end=13&resolve=%40many%2F",
         "@many/item000", "@many/item299"}};
    size_t i;
    for (i = 0; i < sizeof(batches) / sizeof(batches[0]); ++i) {
      char query[512], ticket[64], expected[256];
      int first = 0, second = 0;
      snprintf(query, sizeof(query), "action=complete&request=snapshot-%lu&%s",
               (unsigned long)i, batches[i].query);
      snprintf(ticket, sizeof(ticket), "\"request\":\"snapshot-%lu\"",
               (unsigned long)i);
      CHECK(ws_text(one, query) == 0);
      for (;;) {
        CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, ticket) == 0);
        if (strstr(data, "\"type\":\"complete_end\"")) {
          CHECK(strstr(data, "\"status\":\"ok\""));
          break;
        }
        snprintf(expected, sizeof(expected), "\"candidate\":\"%s\"",
                 batches[i].first);
        if (strstr(data, expected))
          first = 1;
        snprintf(expected, sizeof(expected), "\"candidate\":\"%s\"",
                 batches[i].second);
        if (strstr(data, expected))
          second = 1;
      }
      CHECK(first && second);
    }
  }
  CHECK(ws_text(
            one,
            "action=complete&request=8&text=%E2%82%AC+%2Fst&cursor=7&all=0") ==
        0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"value\":\"/status\"") == 0 &&
        strstr(data, "\"start\":\"4\""));
  CHECK(
      ws_text(one, "action=complete&request=9&text=%E2%82%AC&cursor=1&all=0") ==
      0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"error\"") == 0);
  {
    static const struct {
      const char *query, *value, *start, *end;
      int continuation;
    } cases[] = {
        {"text=%40REA&cursor=4", "README.md", "0", "4", 0},
        {"text=%40exam&cursor=5", "@examples/", "0", "5", 1},
        {"text=%40examples%2Fch&cursor=12", "examples/chat.c", "0", "12", 0},
        {"text=%E2%82%AC+%40examples%2Fch+tail&cursor=16", "examples/chat.c",
         "4", "16", 0},
        {"text=%40caf%C3%A9&cursor=6", "caf\303\251.c", "0", "6", 0},
        {"text=%40icon%40&cursor=6", "icon@2x.png", "0", "6", 0},
        {"text=%40%40li&cursor=4", "@literal.txt", "0", "4", 0},
        {"text=%40space+dir%2Ffi&cursor=13&start=0&end=13",
         "space dir/file.txt", "0", "13", 0}};
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      char query[512], ticket[64], expected[256];
      snprintf(query, sizeof(query),
               "action=complete&request=file-%lu&all=0&%s", (unsigned long)i,
               cases[i].query);
      snprintf(ticket, sizeof(ticket), "\"request\":\"file-%lu\"",
               (unsigned long)i);
      CHECK(ws_text(one, query) == 0);
      CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, ticket) == 0);
      snprintf(expected, sizeof(expected), "\"value\":\"%s\"", cases[i].value);
      CHECK(strstr(data, expected));
      snprintf(expected, sizeof(expected), "\"start\":\"%s\"", cases[i].start);
      CHECK(strstr(data, expected));
      snprintf(expected, sizeof(expected), "\"end\":\"%s\"", cases[i].end);
      CHECK(strstr(data, expected));
      CHECK(strstr(data, cases[i].continuation ? "\"continue\":\"1\""
                                               : "\"continue\":\"0\""));
    }
    CHECK(ws_text(one, "action=complete&request=no-file&text=%40examples%"
                       "2Fmissing&cursor=17") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"no-file\"") ==
              0 &&
          !strstr(data, "\"value\""));
    {
      static const char *bad_ranges[] = {
          "text=%40REA&cursor=4&end=4",
          "text=%40REA&cursor=4&start=0&end=99",
          "text=literal%40REA&cursor=11&start=7&end=11",
          "text=%40REA&cursor=4&start=99&end=4",
          "text=%40REA&cursor=4&start=0&end=3",
          "text=%40REA+%E2%82%AC&cursor=4&start=0&end=6"};
      size_t bad;
      for (bad = 0; bad < sizeof(bad_ranges) / sizeof(bad_ranges[0]); ++bad) {
        char query[256];
        snprintf(query, sizeof(query), "action=complete&request=bad-range&%s",
                 bad_ranges[bad]);
        CHECK(ws_text(one, query) == 0);
        CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"error\"") ==
              0);
      }
    }
    CHECK(ws_text(one, "action=send&request=file-send&text=+README.md+&view="
                       "completion&request_seq=1") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"file-send\"") ==
              0 &&
          strstr(data, "\"type\":\"accepted\""));
    CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "UkVBRE1FLm1k") == 0);
    CHECK(ws_text(one,
                  "action=steer&request=file-steer&text=+examples%2Fchat.c+&"
                  "view=completion&request_seq=2") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1,
                "\"request\":\"file-steer\"") == 0 &&
          strstr(data, "\"type\":\"accepted\""));
    CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "ZXhhbXBsZXMvY2hhdC5j") == 0);
  }
  if (argc == 2) {
    CHECK(!ws_text(one, "action=send&request=trim-empty&text=+%09+&view="
                        "completion&request_seq=3"));
    CHECK(
        !until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"trim-empty\"") &&
        strstr(data, "\"type\":\"error\""));
    CHECK(!ws_text(one, "action=trim-off&request=trim-off"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"prompt_trim\"") &&
          strstr(data, "\"enabled\":\"0\""));
    /* Replaying the earlier request retains its original outcome. */
    CHECK(!ws_text(one, "action=send&request=trim-empty&text=+%09+&view="
                        "completion&request_seq=3"));
    CHECK(
        !until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"trim-empty\"") &&
        strstr(data, "\"type\":\"error\""));
    CHECK(!ws_text(one, "action=send&request=trim-raw&text=+%09+&view="
                        "completion&request_seq=4"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"request\":\"trim-raw\"") &&
          strstr(data, "\"type\":\"accepted\""));
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1, "IAkg"));
    CHECK(!ws_text(one, "action=trim-on&request=trim-on"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"prompt_trim\"") &&
          strstr(data, "\"enabled\":\"1\""));
    {
      int fresh = ws_open(port), event, policy_frames = 0;
      CHECK(fresh >= 0);
      for (event = 0; event < 250; ++event) {
        CHECK(ws_read(fresh, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
        if (strstr(data, "\"type\":\"prompt_trim\"")) {
          CHECK(strstr(data, "\"enabled\":\"1\""));
          ++policy_frames;
        }
        if (strstr(data, "\"type\":\"replay_end\""))
          break;
      }
      close(fresh);
      CHECK(event < 250 && policy_frames == 1);
    }
  }
  if (argc == 5 && !strcmp(mode, "remote")) {
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1, "\"generating\":\"1\""));
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1, "\"generating\":\"0\""));
  }
  CHECK(ws_text(one, "action=image_begin&id=upload&media_type=image%2Fpng&"
                     "filename=x.png&size=16") == 0);
  if (argc == 5 && !strcmp(mode, "remote"))
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1, "Uploading image...") &&
          strstr(data, "\"busy\":\"1\"") &&
          strstr(data, "\"generating\":\"0\""));
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_send(one, 2, 1, png, 1) == 0 &&
        until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
            0);
  CHECK(ws_send(one, 2, 1, png + 1, 15) == 0 &&
        until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
            0);
  CHECK(ws_text(one, "action=image_end&id=upload") == 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_done\"") == 0);
  {
    char *p = strstr(data, "\"path\":\"");
    char *end;
    CHECK(p);
    p += 8;
    end = strchr(p, '"');
    CHECK(end && (size_t)(end - p) < sizeof(path));
    memcpy(path, p, (size_t)(end - p));
    path[end - p] = 0;
  }
  fd = open(path, O_RDONLY);
  CHECK(fd >= 0 && read_all(fd, http, sizeof(png)) == 0 &&
        !memcmp(http, png, sizeof(png)));
  close(fd);
  fd = -1;
  CHECK(ws_text(one, "action=image_begin&id=cancel&media_type=image%2Fpng&"
                     "filename=x.png&size=16") == 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_text(one, "action=image_cancel&id=cancel") == 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_error\"") ==
        0);
  CHECK(
      ws_text(
          one,
          "action=image_begin&id=large&media_type=image%2Fpng&size=33554433") ==
      0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_error\"") ==
        0);
  if (dual) {
    char encoded[128];
    (void)demo_www_base64((const unsigned char *)"independent ANSI draft", 22,
                          encoded);
    CHECK(write_all(terminal_fd, "\007\r", 2) == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, encoded) == 0);
  }
  /* A second independent source has a fresh backend wire identity. */
  if (argc == 2) {
    CHECK(ws_text(one, "action=limit") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
    CHECK(ws_text(one, "action=image_begin&id=disk-failure&media_type=image%"
                       "2Fpng&size=16") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
          0);
    CHECK(ws_send(one, 2, 1, png, sizeof(png)) == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_error\"") ==
          0);
    CHECK(ws_text(one, "action=unlimit") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
    CHECK(
        ws_text(one,
                "action=image_begin&id=retry&media_type=image%2Fpng&size=16") ==
        0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
          0);
    CHECK(ws_text(one, "action=image_cancel&id=retry") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_error\"") ==
          0);
  }
  CHECK(ws_text(two, "action=image_begin&id=jpeg&media_type=image%2Fjpeg&"
                     "filename=x.jpg&size=3") == 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_send(two, 2, 1, "\377\330\377", 3) == 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_text(two, "action=image_end&id=jpeg") == 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_done\"") == 0);
  CHECK(
      ws_text(two,
              "action=image_begin&id=invalid&media_type=image%2Fpng&size=16") ==
      0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_send(two, 2, 1, "bad", 3) == 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_error\"") ==
        0);
  /* Reconnect replays retained text; a duplicate offer remains one admission.
   */
  if (argc == 2) {
    CHECK(ws_text(one, "action=queue-history") == 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
  }
  close(two);
  two = -1;
  two = ws_open(port);
  CHECK(two >= 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "aGVsbG8gd29ybGQ=") == 0);
  if (argc == 2) {
    char marker[128];
    int iteration;
    (void)demo_www_base64((const unsigned char *)"replay boundary",
                          strlen("replay boundary"), marker);
    for (iteration = 0; iteration < 200; ++iteration) {
      CHECK(ws_read(two, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
      CHECK(!strstr(data, "obsolete-approval"));
      if (strstr(data, marker))
        break;
    }
    CHECK(iteration < 200);
  }
  CHECK(ws_text(two, "action=send&request=first&text=hello+world&view=test&"
                     "request_seq=1") == 0);
  CHECK(until(two, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"accepted\"") == 0);
  /* Disconnect while DATA is outstanding, then reuse another source. */
  CHECK(
      ws_text(
          one,
          "action=image_begin&id=disconnect&media_type=image%2Fpng&size=16") ==
      0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  CHECK(ws_send(one, 2, 1, png, 1) == 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_credit\"") ==
        0);
  close(one);
  one = -1;
  one = ws_open(port);
  CHECK(one >= 0);
  CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"session\"") == 0);
  {
    int iteration;
    for (iteration = 0; iteration < 8; ++iteration) {
      char begin[160], end[80], expected[80];
      (void)snprintf(
          begin, sizeof(begin),
          "action=image_begin&id=sequence-%d&media_type=image%%2Fjpeg&size=3",
          iteration);
      (void)snprintf(end, sizeof(end), "action=image_end&id=sequence-%d",
                     iteration);
      (void)snprintf(expected, sizeof(expected), "\"id\":\"sequence-%d\"",
                     iteration);
      CHECK(ws_text(one, begin) == 0);
      CHECK(until(one, data, SL_WWW_FRAME_MAX + 1,
                  "\"type\":\"image_credit\"") == 0);
      CHECK(ws_send(one, 2, 1, "\377\330\377", 3) == 0);
      CHECK(until(one, data, SL_WWW_FRAME_MAX + 1,
                  "\"type\":\"image_credit\"") == 0);
      CHECK(ws_text(one, end) == 0);
      CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"image_done\"") ==
                0 &&
            strstr(data, expected));
    }
  }
  if (argc >= 4) {
    CHECK(!ws_text(one, "action=send&view=stream&request=llm&request_seq=1"
                        "&text=%2Fstream+llm"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1,
                 "Streaming mode: LLM simulation."));
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1,
                 "Streaming mode: LLM simulation."));
    CHECK(!ws_text(two, "action=send&view=stream-observer&request=direct"
                        "&request_seq=1&text=%2Fstream"));
    CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "Streaming mode: direct."));
    CHECK(!until(two, data, SL_WWW_FRAME_MAX + 1, "Streaming mode: direct."));
  }
  close(one);
  one = -1;
  close(two);
  two = -1;
  if (argc == 2) {
    ssize_t bytes;
    double deadline;
    one = ws_open(port);
    CHECK(one >= 0);
    CHECK(until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"session\"") == 0);
    /* Fill the real replay window even under instrumentation. Wait for the
     * peer to close instead of treating a quiet socket as a disconnect. */
    read_timeout_ms = 12000;
    CHECK(ws_text(one, "action=large-queue") == 0);
    deadline = read_clock_ms() + read_timeout_ms;
    do {
      bytes = read_with_pty(one, data, SL_WWW_FRAME_MAX, deadline);
    } while (bytes > 0);
    CHECK(bytes == 0);
    close(one);
    one = ws_open(port);
    CHECK(one >= 0);
    {
      int iteration, items = 0;
      for (iteration = 0; iteration < 5000; ++iteration) {
        CHECK(ws_read(one, data, SL_WWW_FRAME_MAX + 1, &opcode) >= 0);
        if (strstr(data, "\"type\":\"queue_item\""))
          ++items;
        if (strstr(data, "\"type\":\"queue_end\""))
          break;
      }
      CHECK(iteration < 5000 && items == 64);
      CHECK(!until(one, data, SL_WWW_FRAME_MAX + 1, "\"type\":\"replay_end\""));
    }
    close(one);
    one = -1;
  }
  failed = 0;
cleanup:
#ifdef SOFTLINE_CBOR_TCP
  demo_link_close(&approval_link);
#endif
  if (gate[0] >= 0)
    close(gate[0]);
  if (gate[1] >= 0)
    close(gate[1]);
  if (fd >= 0)
    close(fd);
  if (one >= 0)
    close(one);
  if (two >= 0)
    close(two);
  if (pipes[0] >= 0)
    close(pipes[0]);
  if (pipes[1] >= 0)
    close(pipes[1]);
  if (child > 0) {
    int exited = 0, tries;
    if (dual && terminal_fd >= 0) {
      (void)write_all(terminal_fd, "\033q", 2);
      for (tries = 0; tries < 100; ++tries) {
        struct pollfd drain;
        char discard[4096];
        if (waitpid(child, &status, WNOHANG) == child) {
          exited = 1;
          break;
        }
        drain.fd = terminal_fd;
        drain.events = POLLIN;
        drain.revents = 0;
        if (poll(&drain, 1, 20) > 0 && (drain.revents & POLLIN))
          (void)read(terminal_fd, discard, sizeof(discard));
      }
    }
    if (!exited) {
      kill(child, SIGTERM);
      waitpid(child, &status, 0);
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status))
      failed = 1;
  }
  if (owner > 0) {
    kill(owner, SIGTERM);
    waitpid(owner, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status))
      failed = 1;
  }
  if (slave >= 0)
    close(slave);
  if (terminal_fd >= 0)
    close(terminal_fd);
  if (*root)
    remove_tree(root);
  free(data);
  free(http);
  return failed;
}
