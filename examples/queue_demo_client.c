#define _POSIX_C_SOURCE 200809L
#include "queue_demo_client.h"
#include "queue_demo_image.h"
#include "queue_demo_terminal.h"
#include "queue_demo_wire.h"
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct demo_client {
  demo_result_fn result;
  demo_cancel_result_fn cancel_result;
  void *result_context;
  sl_t *editor;
  sl_queue_backend_t backend;
  demo_link_t link;
  struct sockaddr_in address;
  sl_watch_id_t socket_watch, wake_watch;
  int wake[2], connected, connecting, reconnect, resolve;
  sl_queue_request_id_t resolved_through;
  sl_queue_request_id_t request_high;
  demo_event_fn handler;
  int (*form_handler)(void *, int, demo_packet_t *);
  void *handler_context;
  unsigned int delay_us, interval_ms, seed;
  int approvals, idle_announced, input_empty;
  int state;
  sl_image_paste_id_t image_id, image_terminal_id;
  sl_t *image_editor;
  unsigned long image_wire_id, image_serial;
  size_t image_sent;
  int image_wait, image_paused, image_ended, image_end_sent,
      image_terminal_kind;
  int image_event;
  char image_reason[160];
  char name[64];
  sl_queue_entry_t entries[DEMO_ITEM_MAX];
};
int demo_client_terminal(demo_client_t *c, sl_t *editor, int *exit_status) {
  return demo_terminal_remote(editor, &c->address, exit_status);
}
static int wake(demo_client_t *c) {
  char byte = 'w';
  ssize_t n;
  do {
    n = write(c->wake[1], &byte, 1);
  } while (n < 0 && errno == EINTR);
  return n == 1 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
             ? SL_OK
             : SL_ERROR_IO;
}
static void image_clear(demo_client_t *c) {
  c->image_id = 0;
  c->image_editor = NULL;
  c->image_wire_id = 0;
  c->image_sent = 0;
  c->image_wait = c->image_paused = c->image_ended = c->image_end_sent = 0;
}
static int image_terminal_queue(demo_client_t *c) {
  demo_packet_t packet = {0};
  if (!c->image_terminal_id)
    return SL_OK;
  demo_put_number(&packet, (unsigned long)c->image_terminal_kind);
  demo_put_number(&packet, c->image_terminal_id);
  if (demo_link_queue(&c->link, &packet)) {
    demo_packet_free(&packet);
    return SL_ERROR_FULL;
  }
  demo_packet_free(&packet);
  c->image_terminal_id = 0;
  return SL_OK;
}
int demo_client_image_event(demo_client_t *c, sl_t *editor,
                            const sl_image_paste_event_t *e) {
  demo_packet_t p = {0};
  if (e->operation == SL_IMAGE_PASTE_ABORT ||
      e->operation == SL_IMAGE_PASTE_DONE) {
    if (editor == c->image_editor && e->id == c->image_id) {
      c->image_event = e->operation == SL_IMAGE_PASTE_DONE ? DEMO_IMAGE_FINISHED
                                                           : DEMO_IMAGE_FAILED;
      (void)snprintf(c->image_reason, sizeof(c->image_reason), "%s",
                     e->reason ? e->reason : "");
      if (c->connected) {
        c->image_terminal_id = c->image_wire_id;
        c->image_terminal_kind = e->operation == SL_IMAGE_PASTE_DONE
                                     ? DEMO_IMAGE_DONE
                                     : DEMO_IMAGE_ABORT;
      }
      image_clear(c);
    }
    return wake(c);
  }
  if (!c->connected || c->state != DEMO_READY)
    return SL_ERROR_IO;
  if (e->operation == SL_IMAGE_PASTE_BEGIN) {
    if (c->image_id || c->image_serial == ULONG_MAX ||
        c->link.count >= DEMO_OUT_MAX - 2)
      return SL_ERROR_FULL;
    /* Preserve wire order when the next selected image arrives before the
     * owner loop has serviced the previous DONE/ABORT wakeup. Copy only. */
    if (image_terminal_queue(c) != SL_OK)
      return SL_ERROR_FULL;
    c->image_id = e->id;
    c->image_editor = editor;
    c->image_wire_id = ++c->image_serial;
    c->image_wait = 1;
    demo_put_number(&p, DEMO_IMAGE_BEGIN);
    demo_put_number(&p, c->image_wire_id);
    demo_put_string(&p, e->media_type);
  } else if (e->operation == SL_IMAGE_PASTE_DATA && e->id == c->image_id &&
             editor == c->image_editor) {
    if (e->offset != c->image_sent)
      return SL_ERROR_INVALID;
    if (c->image_wait || c->link.count >= DEMO_OUT_MAX - 2) {
      c->image_paused = 1;
      return SL_ERROR_NOT_READY;
    }
    demo_put_number(&p, DEMO_IMAGE_DATA);
    demo_put_number(&p, c->image_wire_id);
    demo_put_number(&p, (unsigned long)e->offset);
    demo_put_image_bytes(&p, e->data, e->length);
  } else if (e->operation == SL_IMAGE_PASTE_END && e->id == c->image_id &&
             editor == c->image_editor) {
    if (e->offset != c->image_sent)
      return SL_ERROR_INVALID;
    c->image_ended = 1;
    c->image_event = DEMO_IMAGE_STORING;
    return wake(c);
  } else
    return SL_ERROR_INVALID;
  if (demo_link_queue(&c->link, &p)) {
    demo_packet_free(&p);
    return SL_ERROR_IO;
  }
  if (e->operation == SL_IMAGE_PASTE_DATA) {
    c->image_sent += e->length;
    c->image_wait = 1;
  } else
    c->image_event = DEMO_IMAGE_STARTED;
  /* No editor calls or socket/file I/O inside Softline's callback. */
  return wake(c);
}
static int image_callback(void *context, const sl_image_paste_event_t *e) {
  demo_client_t *c = context;
  return demo_client_image_event(c, c->editor, e);
}
int demo_client_image_config(demo_client_t *c, sl_config_t *config) {
  size_t limit;
  if (!c || !config || demo_image_limit(&limit)) {
    fprintf(stderr,
            "SOFTLINE_CHAT_IMAGE_MAX_BYTES must be 0..%d (0 selects 32 MiB)\n",
            INT_MAX);
    return SL_ERROR_INVALID;
  }
  config->image_paste_callback = image_callback;
  config->image_paste_context = c;
  config->image_paste_max_bytes = limit;
  return SL_OK;
}
static int image_service(demo_client_t *c) {
  demo_packet_t p = {0};
  if (c->image_event) {
    int event = c->image_event;
    c->image_event = 0;
    if (c->handler &&
        c->handler(c->handler_context, event,
                   *c->image_reason ? c->image_reason : NULL) != SL_OK)
      return SL_ERROR_IO;
    c->image_reason[0] = 0;
  }
  if (!c->connected)
    return SL_OK;
  if (c->image_terminal_id && c->link.count < DEMO_OUT_MAX) {
    if (image_terminal_queue(c) != SL_OK) {
      return SL_ERROR_IO;
    }
  }
  if (c->image_id && !c->image_wait && c->image_ended && !c->image_end_sent &&
      c->link.count < DEMO_OUT_MAX) {
    demo_put_number(&p, DEMO_IMAGE_END);
    demo_put_number(&p, c->image_wire_id);
    demo_put_number(&p, (unsigned long)c->image_sent);
    if (demo_link_queue(&c->link, &p)) {
      demo_packet_free(&p);
      return SL_ERROR_IO;
    }
    c->image_end_sent = 1;
  }
  if (c->image_id && c->image_paused && !c->image_wait &&
      c->link.count < DEMO_OUT_MAX - 2) {
    c->image_paused = 0;
    (void)c->image_editor->image_paste_resume(c->image_editor, c->image_id);
  }
  return SL_OK;
}
static int image_receive(demo_client_t *c, unsigned long kind,
                         demo_packet_t *p) {
  unsigned long id = demo_number(p);
  unsigned long offset = 0;
  const char *path = NULL, *reason = NULL;
  if (kind == DEMO_IMAGE_READY)
    offset = demo_number(p);
  else {
    path = demo_string(p);
    reason = demo_string(p);
  }
  if (!demo_packet_done(p) || !id ||
      (kind == DEMO_IMAGE_RESULT && ((!path && !reason) || (path && reason))))
    return -1;
  if (id != c->image_wire_id || !c->image_editor)
    return 0; /* Late replies cannot affect a cancelled or subsequent paste. */
  id = c->image_id;
  if (kind == DEMO_IMAGE_READY) {
    if (!c->image_wait || offset != c->image_sent)
      return -1;
    c->image_wait = 0;
  } else if (!path) {
    size_t i;
    if (c->image_ended)
      (void)c->image_editor->image_paste_complete(c->image_editor, id, NULL,
                                                  reason);
    else
      (void)c->image_editor->image_paste_cancel(c->image_editor, id);
    /* Preserve the backend diagnostic for the host, without presenting it. */
    for (i = 0; i + 1 < sizeof(c->image_reason) && reason[i]; ++i) {
      unsigned char ch = (unsigned char)reason[i];
      c->image_reason[i] = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    c->image_reason[i] = 0;
  } else if (!c->image_end_sent ||
             c->image_editor->image_paste_complete(c->image_editor, id, path,
                                                   NULL) != SL_OK) {
    (void)c->image_editor->image_paste_cancel(c->image_editor, id);
  }
  return 0;
}
static int notify(demo_client_t *c, int state) {
  if (c->state == state)
    return SL_OK;
  c->state = state;
  return c->handler ? c->handler(c->handler_context, state, NULL) : SL_OK;
}
static int close_transport(demo_client_t *c) {
  sl_queue_change_t change;
  if (c->editor && c->socket_watch)
    (void)sl_watch_remove(c->editor, c->socket_watch);
  c->socket_watch = 0;
  c->connected = c->connecting = 0;
  demo_link_close(&c->link);
  if (c->image_editor && c->image_id)
    (void)c->image_editor->image_paste_cancel(c->image_editor, c->image_id);
  image_clear(c);
  c->image_terminal_id = 0;
  if (c->editor) {
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_DISCONNECTED;
    return sl_queue_backend_update(c->editor, &change);
  }
  return SL_OK;
}
static int lost(demo_client_t *c) {
  int status = close_transport(c);
  return status == SL_OK ? notify(c, DEMO_DISCONNECTED) : status;
}
static void interest(demo_client_t *c) {
  if (c->socket_watch)
    (void)sl_watch_modify(
        c->editor, c->socket_watch,
        SL_WATCH_READ |
            ((c->connecting || c->link.count) ? SL_WATCH_WRITE : 0));
}
static int request(void *context, const sl_queue_request_t *r) {
  demo_client_t *c = context;
  demo_packet_t p = {0};
  if (r->request_id > c->request_high)
    c->request_high = r->request_id;
  if (!c->connected)
    return SL_ERROR_NOT_READY;
  c->idle_announced = 0;
  demo_put_pinned_request(&p, c->editor, r);
  if (p.failed) {
    demo_packet_free(&p);
    return SL_ERROR_FULL;
  }
  /* Wake before transferring the packet so a wake failure cannot leave a
   * queued request that Softline was told had failed. */
  if (wake(c) != SL_OK) {
    demo_packet_free(&p);
    return SL_ERROR_IO;
  }
  if (demo_link_queue(&c->link, &p)) {
    demo_packet_free(&p);
    return SL_ERROR_FULL;
  }
  /* No editor calls, network waits or socket I/O on this callback path. */
  return SL_OK;
}
static void detach(void *context) {
  demo_client_t *c = context;
  c->editor = NULL;
  c->socket_watch = c->wake_watch = 0;
  demo_link_close(&c->link);
  /* No STOP/CLEAR. Accepted items and edit holds belong to the owner. */
  if (c->wake[0] >= 0)
    close(c->wake[0]);
  if (c->wake[1] >= 0)
    close(c->wake[1]);
  c->wake[0] = c->wake[1] = -1;
}
static void resolve(demo_client_t *c) {
  sl_queue_backend_info_t info;
  size_t i;
  if (!c->resolve || sl_queue_backend_info(c->editor, &info) != SL_OK ||
      !info.synchronized)
    return;
  for (i = 0; i < info.pending_count; ++i) {
    sl_queue_pending_info_t pending;
    sl_queue_request_t r;
    if (sl_queue_backend_pending(c->editor, i, &pending) != SL_OK ||
        pending.pending || pending.status != SL_QUEUE_UNKNOWN ||
        pending.request.request_id <= c->resolved_through ||
        pending.request.operation == SL_QUEUE_RESOLVE)
      continue;
    memset(&r, 0, sizeof(r));
    r.operation = SL_QUEUE_RESOLVE;
    r.target_request_id = pending.request.request_id;
    if (sl_queue_backend_request(c->editor, &r, NULL) == SL_OK)
      c->resolved_through = r.target_request_id;
    return;
  }
  c->resolve = 0;
}
static int receive(demo_client_t *c, demo_packet_t *p) {
  unsigned long kind = demo_number(p);
  int status = SL_OK;
  if (kind == DEMO_IMAGE_READY || kind == DEMO_IMAGE_RESULT)
    return image_receive(c, kind, p);
  if (kind == DEMO_FORM_SNAPSHOT || kind == DEMO_FORM_ERROR)
    return c->form_handler &&
                   c->form_handler(c->handler_context, (int)kind, p) == SL_OK
               ? 0
               : -1;
  if (kind == DEMO_CANCEL_RESULT) {
    unsigned long token = demo_number(p), accepted = demo_number(p);
    if (!demo_packet_done(p) || !token || accepted > 1)
      return -1;
    if (c->cancel_result)
      c->cancel_result(c->result_context, token, accepted != 0);
    return 0;
  }
  if (kind == DEMO_RESULT) {
    sl_queue_result_t r;
    demo_get_result(p, &r);
    if (!demo_packet_done(p))
      return -1;
    status = sl_queue_backend_result(c->editor, &r);
    if (status == SL_OK && c->result)
      c->result(c->result_context, &r);
    if (status == SL_OK)
      resolve(c);
  } else if (kind == DEMO_CHANGE) {
    sl_queue_change_t change;
    if (demo_get_change(p, &change, c->entries, DEMO_ITEM_MAX) ||
        !demo_packet_done(p))
      return -1;
    status = sl_queue_backend_update(c->editor, &change);
    if (status == SL_ERROR_CONFLICT)
      status = SL_OK; /* native pump requests resync */
    if (change.kind == SL_QUEUE_SNAPSHOT && status == SL_OK)
      resolve(c);
    if (change.kind == SL_QUEUE_SNAPSHOT && status == SL_OK) {
      sl_queue_backend_info_t info;
      if (sl_queue_backend_info(c->editor, &info) == SL_OK && info.synchronized)
        status = notify(c, DEMO_READY);
    }
  } else if (kind == DEMO_PROMPT || kind == DEMO_OUTPUT ||
             kind == DEMO_OUTPUT_END || kind == DEMO_RESPONSE_BEGIN ||
             kind == DEMO_SEGMENT_END || kind == DEMO_MESSAGE ||
             kind == DEMO_NOTE || kind == DEMO_SHELL || kind == DEMO_QUIT ||
             kind == DEMO_TERMINAL_STATE) {
    size_t length;
    const char *text =
        kind == DEMO_OUTPUT ? demo_bytes(p, &length) : demo_string(p);
    if (!demo_packet_done(p) ||
        (kind == DEMO_OUTPUT && text && memchr(text, 0, length)) ||
        (!text &&
         (kind == DEMO_PROMPT || kind == DEMO_OUTPUT || kind == DEMO_NOTE)))
      return -1;
    if (c->handler)
      status = c->handler(c->handler_context, (int)kind, text);
  } else
    return -1;
  return status == SL_OK ? 0 : -1;
}
static int socket_ready(sl_t *sl, const sl_watch_event_t *event,
                        void *context) {
  demo_client_t *c = context;
  int i;
  (void)sl;
  if (c->connecting) {
    int error = 0;
    socklen_t length = sizeof(error);
    demo_packet_t p = {0};
    if (getsockopt(c->link.fd, SOL_SOCKET, SO_ERROR, &error, &length) ||
        error) {
      return lost(c);
    }
    c->connecting = 0;
    c->connected = 1;
    if (notify(c, DEMO_SYNCHRONIZING) != SL_OK)
      return SL_ERROR_IO;
    demo_put_number(&p, DEMO_HELLO);
    demo_put_string(&p, c->name);
    demo_put_number(&p, c->delay_us);
    demo_put_number(&p, c->request_high);
    demo_put_number(&p, (unsigned long)c->approvals);
    demo_put_number(&p, c->interval_ms);
    demo_put_number(&p, c->seed);
    c->idle_announced = 0;
    if (demo_link_queue(&c->link, &p)) {
      demo_packet_free(&p);
      return lost(c);
    }
  }
  if (c->connected && demo_link_flush(&c->link)) {
    return lost(c);
  }
  for (i = 0; i < 8 && (event->events &
                        (SL_WATCH_READ | SL_WATCH_HANGUP | SL_WATCH_ERROR));
       ++i) {
    demo_packet_t p = {0};
    int status = demo_link_read(&c->link, &p);
    if (!status)
      break;
    if (status < 0 || receive(c, &p)) {
      demo_packet_free(&p);
      return lost(c);
    }
    demo_packet_free(&p);
  }
  if (image_service(c) != SL_OK)
    return lost(c);
  interest(c);
  return SL_OK;
}
static int connect_owner(demo_client_t *c) {
  int fd, status;
  status = close_transport(c);
  if (status != SL_OK)
    return status;
  if (notify(c, DEMO_CONNECTING) != SL_OK)
    return SL_ERROR_IO;
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return lost(c);
  {
    int enabled = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled));
  }
  if (demo_nonblock(fd)) {
    close(fd);
    return lost(c);
  }
  status = connect(fd, (struct sockaddr *)&c->address, sizeof(c->address));
  if (status && errno != EINPROGRESS) {
    close(fd);
    return lost(c);
  }
  demo_link_init(&c->link, fd);
  c->connecting = 1;
  c->resolve = 1;
  c->resolved_through = 0;
  if (sl_watch_add(c->editor, fd, SL_WATCH_READ | SL_WATCH_WRITE, socket_ready,
                   c, &c->socket_watch) != SL_OK) {
    return lost(c);
  }
  return SL_OK;
}
static int wake_ready(sl_t *sl, const sl_watch_event_t *event, void *context) {
  demo_client_t *c = context;
  char bytes[128];
  ssize_t got;
  (void)sl;
  (void)event;
  do {
    got = read(c->wake[0], bytes, sizeof(bytes));
  } while (got > 0 || (got < 0 && errno == EINTR));
  if (c->reconnect) {
    int status;
    c->reconnect = 0;
    status = connect_owner(c);
    if (status != SL_OK)
      return status;
  }
  if (c->connected && demo_link_flush(&c->link))
    return lost(c);
  if (image_service(c) != SL_OK)
    return lost(c);
  interest(c);
  return SL_OK;
}
demo_client_t *demo_client_create(const char *host, unsigned short port) {
  demo_client_t *c = calloc(1, sizeof(*c));
  struct timespec now;
  if (!c)
    return NULL;
  c->wake[0] = c->wake[1] = -1;
  demo_link_init(&c->link, -1);
  c->address.sin_family = AF_INET;
  c->address.sin_port = htons(port);
  /* Numeric loopback address avoids DNS waits and exposing an unauthenticated
   * demo. */
  if (!host || inet_pton(AF_INET, host, &c->address.sin_addr) != 1 ||
      ntohl(c->address.sin_addr.s_addr) != 0x7f000001UL || !port ||
      pipe(c->wake) || demo_nonblock(c->wake[0]) || demo_nonblock(c->wake[1])) {
    demo_client_destroy(c);
    return NULL;
  }
  (void)clock_gettime(CLOCK_MONOTONIC, &now);
  (void)snprintf(c->name, sizeof(c->name), "frontend-%lu-%lu-%lu",
                 (unsigned long)getpid(), (unsigned long)now.tv_sec,
                 (unsigned long)now.tv_nsec);
  c->backend.request = request;
  c->backend.detach = detach;
  c->backend.capabilities = (1UL << (SL_QUEUE_RESOLVE + 1)) - 1;
  c->backend.max_pending_requests = 16;
  c->delay_us = 20000;
  return c;
}
void demo_client_events(demo_client_t *c, demo_event_fn fn, void *context) {
  c->handler = fn;
  c->handler_context = context;
}
void demo_client_form_events(demo_client_t *c,
                             int (*handler)(void *, int, demo_packet_t *)) {
  c->form_handler = handler;
}

int demo_client_form_result(demo_client_t *c, const sl_form_result_t *result) {
  demo_packet_t packet = {0};
  size_t i;
  if (!c->connected || c->state != DEMO_READY)
    return SL_ERROR_NOT_READY;
  demo_put_number(&packet, DEMO_FORM_RESULT);
  demo_put_string(&packet, result->id);
  demo_put_string(&packet, result->action);
  demo_put_number(&packet, (unsigned long)result->count);
  for (i = 0; i < result->count; ++i) {
    demo_put_string(&packet, result->values[i].field);
    demo_put_string(&packet, result->values[i].text);
  }
  if (demo_link_queue(&c->link, &packet)) {
    demo_packet_free(&packet);
    return SL_ERROR_FULL;
  }
  interest(c);
  return SL_OK;
}
void demo_client_options(demo_client_t *c, unsigned int delay_us, int approvals,
                         unsigned int interval_ms, unsigned int seed) {
  c->delay_us = delay_us;
  c->approvals = approvals;
  c->interval_ms = interval_ms;
  c->seed = seed;
}
void demo_client_results(demo_client_t *c, demo_result_fn callback,
                         demo_cancel_result_fn cancel_callback, void *context) {
  if (c) {
    c->result = callback;
    c->cancel_result = cancel_callback;
    c->result_context = context;
  }
}
int demo_client_idle(demo_client_t *c) {
  sl_queue_backend_info_t info;
  demo_packet_t p = {0};
  size_t i;
  int empty;
  if (!c->connected)
    return SL_OK;
  if (sl_queue_backend_info(c->editor, &info) != SL_OK || !info.synchronized)
    return SL_OK;
  for (i = 0; i < info.pending_count; ++i) {
    sl_queue_pending_info_t pending;
    if (sl_queue_backend_pending(c->editor, i, &pending) != SL_OK)
      return SL_ERROR;
    if (pending.pending || pending.status == SL_QUEUE_ACCEPTED)
      return SL_OK;
  }
  empty = !*sl_buffer(c->editor) && !sl_history_search_active(c->editor);
  {
    sl_prompt_queue_entry_info_t draft;
    if (sl_prompt_queue_draft_info(c->editor, &draft) == SL_OK && draft.id)
      empty = 0;
  }
  if (c->idle_announced && c->input_empty == empty)
    return SL_OK;
  demo_put_number(&p, DEMO_IDLE);
  demo_put_number(&p, (unsigned long)empty);
  if (demo_link_queue(&c->link, &p)) {
    demo_packet_free(&p);
    return SL_ERROR_FULL;
  }
  c->idle_announced = 1;
  c->input_empty = empty;
  return wake(c);
}
void demo_client_pause(demo_client_t *c) {
  c->reconnect = 0;
  (void)close_transport(c);
  (void)notify(c, DEMO_PAUSED);
}
int demo_client_shell_begin(demo_client_t *c) {
  demo_packet_t p = {0};
  if (!c->connected)
    return SL_ERROR_NOT_READY;
  demo_put_number(&p, DEMO_SHELL_BEGIN);
  if (demo_link_queue(&c->link, &p)) {
    demo_packet_free(&p);
    return SL_ERROR_FULL;
  }
  return wake(c);
}
int demo_client_service(demo_client_t *c, int timeout_ms) {
  struct pollfd fd;
  sl_watch_event_t event;
  int status;
  if (c->reconnect) {
    c->reconnect = 0;
    if (connect_owner(c) != SL_OK)
      return SL_ERROR_IO;
  }
  if (!c->connected && !c->connecting)
    return SL_ERROR_NOT_READY;
  if (image_service(c) != SL_OK)
    return lost(c);
  if (c->connected && demo_link_flush(&c->link)) {
    lost(c);
    return SL_ERROR_IO;
  }
  fd.fd = c->link.fd;
  fd.events = POLLIN | ((c->connecting || c->link.count) ? POLLOUT : 0);
  fd.revents = 0;
  do {
    status = poll(&fd, 1, timeout_ms);
  } while (status < 0 && errno == EINTR);
  if (status < 0)
    return SL_ERROR_IO;
  if (status) {
    memset(&event, 0, sizeof(event));
    event.fd = fd.fd;
    if (fd.revents & POLLIN)
      event.events |= SL_WATCH_READ;
    if (fd.revents & POLLOUT)
      event.events |= SL_WATCH_WRITE;
    if (fd.revents & (POLLHUP | POLLERR))
      event.events |= SL_WATCH_HANGUP;
    status = socket_ready(c->editor, &event, c);
    if (status != SL_OK)
      return status;
  }
  return c->connected || c->connecting ? SL_OK : SL_ERROR_NOT_READY;
}
const sl_queue_backend_t *demo_client_backend(demo_client_t *c) {
  return c ? &c->backend : NULL;
}
int demo_client_attach(demo_client_t *c, sl_t *editor) {
  if (!c || !editor || c->editor)
    return SL_ERROR_INVALID;
  c->editor = editor;
  if (sl_watch_add(editor, c->wake[0], SL_WATCH_READ, wake_ready, c,
                   &c->wake_watch) != SL_OK)
    return SL_ERROR_IO;
  return demo_client_reconnect(c);
}
int demo_client_reconnect(demo_client_t *c) {
  if (!c || !c->editor)
    return SL_ERROR_INVALID;
  c->reconnect = 1;
  return wake(c);
}
int demo_client_cancel(demo_client_t *c, const char *generation,
                       unsigned long token) {
  demo_packet_t p = {0};
  if (!c || !c->connected)
    return SL_ERROR_NOT_READY;
  demo_put_number(&p, DEMO_CANCEL);
  if (token) {
    demo_put_string(&p, generation ? generation : "");
    demo_put_number(&p, token);
  }
  if (p.failed || wake(c) != SL_OK) {
    demo_packet_free(&p);
    return SL_ERROR_IO;
  }
  if (demo_link_queue(&c->link, &p)) {
    demo_packet_free(&p);
    return SL_ERROR_FULL;
  }
  return SL_OK;
}
void demo_client_destroy(demo_client_t *c) {
  if (!c)
    return;
  /* The editor must be destroyed first: its detach ends the borrowed context.
   */
  detach(c);
  free(c);
}
