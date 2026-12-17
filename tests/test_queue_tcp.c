#define _DEFAULT_SOURCE
#include "queue_demo_client.h"
#include "queue_demo_terminal.h"
#include "queue_demo_wire.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                               \
      return 1;                                                                \
    }                                                                          \
  } while (0)
typedef struct record {
  char id[128], revision[128], token[128], text[DEMO_PROMPT_MAX + 1];
  int held, edit_held;
} record_t;
static int completion_fd = -1;
typedef struct peer {
  demo_link_t link;
  record_t entries[DEMO_ITEM_MAX];
  sl_queue_entry_t scratch[DEMO_ITEM_MAX];
  size_t count;
  int stopped, approval;
  char revision[128], result_id[128], result_revision[128], result_token[128];
  unsigned long serial, result;
  unsigned long watch_target;
  int watched;
  sl_queue_result_status_t watched_status;
  sl_queue_result_status_t status;
  int active, shells;
  char generation[64];
  unsigned long cancel_token, cancel_accepted;
  int barrier_steered;
  size_t source_bytes;
  char last_source[3];
  char source_tail[64];
  char message[128];
  size_t turn_deltas, largest_delta;
  double turn_start, first_delta, turn_end;
  unsigned long delay_us;
} peer_t;
static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000 + ts.tv_nsec / 1000000.0;
}
static void copy(char *out, size_t size, const char *in) {
  snprintf(out, size, "%s", in ? in : "");
}
static int wait_fd(int fd, short events, double deadline) {
  struct pollfd p;
  int rc;
  double left = deadline - now();
  if (left <= 0)
    return -1;
  p.fd = fd;
  p.events = events;
  p.revents = 0;
  do {
    rc = poll(&p, 1, (int)left + 1);
  } while (rc < 0 && errno == EINTR);
  return rc > 0 ? 0 : -1;
}
static int flush(peer_t *p) {
  double deadline = now() + 2000;
  while (p->link.count) {
    if (demo_link_flush(&p->link))
      return -1;
    if (p->link.count && wait_fd(p->link.fd, POLLOUT, deadline))
      return -1;
  }
  return 0;
}
static int receive(peer_t *p) {
  demo_packet_t packet = {0};
  unsigned long kind;
  int rc;
  double deadline = now() + 2000;
  for (;;) {
    rc = demo_link_read(&p->link, &packet);
    if (rc)
      break;
    if (wait_fd(p->link.fd, POLLIN, deadline))
      return -1;
  }
  if (rc < 0)
    return -1;
  kind = demo_number(&packet);
  if (kind == DEMO_CHANGE) {
    sl_queue_change_t c;
    size_t i;
    if (demo_get_change(&packet, &c, p->scratch, DEMO_ITEM_MAX))
      goto fail;
    if (c.kind == SL_QUEUE_SNAPSHOT)
      p->count = c.count;
    else if (c.kind == SL_QUEUE_UPSERT) {
      if (c.index > p->count)
        goto fail;
      if (c.total_count > p->count) {
        if (p->count == DEMO_ITEM_MAX)
          goto fail;
        memmove(p->entries + c.index + 1, p->entries + c.index,
                (p->count - c.index) * sizeof(*p->entries));
        ++p->count;
      }
    } else if (c.kind == SL_QUEUE_REMOVE) {
      for (i = 0; i < p->count; ++i)
        if (!strcmp(p->entries[i].id, c.item_id))
          break;
      if (i == p->count)
        goto fail;
      --p->count;
      memmove(p->entries + i, p->entries + i + 1,
              (p->count - i) * sizeof(*p->entries));
    }
    for (i = 0; i < c.count; ++i) {
      record_t *r = p->entries + (c.kind == SL_QUEUE_SNAPSHOT ? i : c.index);
      const sl_queue_entry_t *e = c.entries + i;
      copy(r->id, sizeof(r->id), e->id);
      copy(r->revision, sizeof(r->revision), e->revision);
      copy(r->text, sizeof(r->text), e->text);
      copy(r->token, sizeof(r->token), e->edit_token);
      r->held = e->held;
      r->edit_held = e->edit_held;
    }
    copy(p->revision, sizeof(p->revision), c.revision);
    p->stopped = c.stopped;
    p->approval = c.auto_approval;
  } else if (kind == DEMO_RESULT) {
    sl_queue_result_t r;
    demo_get_result(&packet, &r);
    p->result = r.request_id;
    p->status = r.status;
    if (r.request_id == p->watch_target) {
      p->watched = 1;
      p->watched_status = r.status;
    }
    copy(p->result_id, sizeof(p->result_id), r.item_id);
    copy(p->result_revision, sizeof(p->result_revision), r.item_revision);
    copy(p->result_token, sizeof(p->result_token), r.edit_token);
  } else if (kind == DEMO_CANCEL_RESULT) {
    p->cancel_token = demo_number(&packet);
    p->cancel_accepted = demo_number(&packet);
  } else if (kind == DEMO_PROMPT || kind == DEMO_OUTPUT ||
             kind == DEMO_OUTPUT_END || kind == DEMO_RESPONSE_BEGIN ||
             kind == DEMO_SEGMENT_END || kind == DEMO_MESSAGE ||
             kind == DEMO_NOTE || kind == DEMO_SHELL || kind == DEMO_QUIT ||
             kind == DEMO_TERMINAL_STATE) {
    size_t length;
    const char *text = kind == DEMO_OUTPUT ? demo_bytes(&packet, &length)
                                           : demo_string(&packet);
    if (kind == DEMO_RESPONSE_BEGIN) {
      copy(p->generation, sizeof(p->generation), text);
      p->active = 1;
      p->turn_start = now();
      p->turn_deltas = p->largest_delta = 0;
    }
    if (kind == DEMO_OUTPUT_END) {
      p->active = 0;
      p->turn_end = now();
    }
    if (kind == DEMO_MESSAGE)
      copy(p->message, sizeof(p->message), text);
    if (kind == DEMO_SHELL)
      ++p->shells;
    if (kind == DEMO_PROMPT && text && !strcmp(text, "/steer barrier"))
      ++p->barrier_steered;
    if (kind == DEMO_OUTPUT && text) {
      size_t i;
      if (!p->turn_deltas++)
        p->first_delta = now();
      if (length > p->largest_delta)
        p->largest_delta = length;
      for (i = 0; text[i]; ++i) {
        p->last_source[0] = p->last_source[1];
        p->last_source[1] = text[i];
        {
          size_t length = strlen(p->source_tail);
          if (length + 1 == sizeof(p->source_tail)) {
            memmove(p->source_tail, p->source_tail + 1, --length);
          }
          p->source_tail[length] = text[i];
          p->source_tail[length + 1] = 0;
        }
        ++p->source_bytes;
      }
    }
  } else
    goto fail;
  if (!demo_packet_done(&packet))
    goto fail;
  demo_packet_free(&packet);
  return 0;
fail:
  demo_packet_free(&packet);
  return -1;
}
static int attach(peer_t *p, unsigned short port, const char *name) {
  struct sockaddr_in address;
  demo_packet_t packet = {0};
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (fd < 0)
    return -1;
  if (connect(fd, (struct sockaddr *)&address, sizeof(address)) ||
      demo_nonblock(fd)) {
    close(fd);
    return -1;
  }
  p->count = 0;
  p->revision[0] = 0;
  p->active = -1;
  demo_link_init(&p->link, fd);
  demo_put_number(&packet, DEMO_HELLO);
  demo_put_string(&packet, name);
  demo_put_number(&packet, p->delay_us ? p->delay_us : 2000);
  demo_put_number(&packet, p->serial);
  demo_put_number(&packet, 0);
  demo_put_number(&packet, 0);
  demo_put_number(&packet, 1);
  if (demo_link_queue(&p->link, &packet) || flush(p)) {
    demo_packet_free(&packet);
    return -1;
  }
  while (!*p->revision || p->active < 0)
    if (receive(p))
      return -1;
  return 0;
}
static int call_id(peer_t *p, sl_queue_request_t *r, unsigned long id) {
  demo_packet_t packet = {0};
  r->request_id = id;
  r->queue_revision = p->revision;
  demo_put_request(&packet, r);
  if (demo_link_queue(&p->link, &packet) || flush(p)) {
    demo_packet_free(&packet);
    return -1;
  }
  p->result = 0;
  while (p->result != id)
    if (receive(p))
      return -1;
  return 0;
}
static int call(peer_t *p, sl_queue_request_t *r) {
  return call_id(p, r, ++p->serial);
}

static int stream_offer(peer_t *p, const char *text) {
  sl_queue_request_t r = {0};
  r.operation = SL_QUEUE_OFFER;
  r.text = text;
  return call(p, &r) || p->status != SL_QUEUE_ACCEPTED;
}

static int stream_start(peer_t *p) {
  demo_packet_t packet = {0};
  int failed;
  if (stream_offer(p, "measure response"))
    return -1;
  demo_put_number(&packet, DEMO_IDLE);
  demo_put_number(&packet, 1);
  failed = demo_link_queue(&p->link, &packet) || flush(p);
  demo_packet_free(&packet);
  if (failed)
    return -1;
  while (!p->active)
    if (receive(p))
      return -1;
  return 0;
}

static int stream_case(peer_t *p, unsigned short port) {
  size_t paced_bytes, direct_start, paced_deltas;
  double start, paced_first, paced_time;
  char tail[sizeof(p->source_tail)];

  /* The owner has a 20 ms byte interval. The client's hint must not override
   * it, including when we reconnect after toggling the active turn. */
  p->delay_us = 1;
  CHECK(!attach(p, port, "stream-controller"));
  start = now();
  CHECK(!stream_start(p));
  while (p->active)
    CHECK(!receive(p));
  paced_bytes = p->source_bytes;
  paced_deltas = p->turn_deltas;
  paced_first = p->first_delta - start;
  paced_time = p->turn_end - start;
  CHECK(paced_bytes > 64 && p->largest_delta == 4 &&
        p->turn_end - p->turn_start >= 10.0 * paced_bytes);
  copy(tail, sizeof(tail), p->source_tail);

  CHECK(!stream_start(p));
  while (!p->turn_deltas)
    CHECK(!receive(p));
  CHECK(p->active && !stream_offer(p, "/stream"));
  while (!*p->message)
    CHECK(!receive(p));
  CHECK(p->active && !strcmp(p->message, "Streaming mode: direct."));
  while (p->active)
    CHECK(!receive(p));
  CHECK(p->largest_delta > 4);

  demo_link_close(&p->link);
  p->delay_us = 60000;
  CHECK(!attach(p, port, "stream-controller") && !stream_start(p));
  while (p->active)
    CHECK(!receive(p));
  CHECK(p->largest_delta > 4);

  /* Every third reply adds a chart. The fourth ordinary reply is the same
   * template as the first, so compare equal amounts of source. */
  direct_start = p->source_bytes;
  start = now();
  CHECK(!stream_start(p));
  while (p->active)
    CHECK(!receive(p));
  CHECK(p->source_bytes - direct_start == paced_bytes &&
        !strcmp(tail, p->source_tail) && p->largest_delta > 4 &&
        p->turn_deltas < paced_deltas);
  printf("Loopback TCP/CBOR (%lu bytes): LLM %.3f ms first delta, %.3f ms "
         "total, %lu records; direct %.3f ms first delta, %.3f ms total, "
         "%lu records.\n",
         (unsigned long)paced_bytes, paced_first, paced_time,
         (unsigned long)paced_deltas, p->first_delta - start,
         p->turn_end - start, (unsigned long)p->turn_deltas);
  return 0;
}

/* STOP and a direct offer update readiness as part of the acknowledged change.
 * With dispatch gated, a later snapshot must not reveal a duplicate refresh. */
static int readiness_case(peer_t *p, unsigned short port) {
  sl_queue_request_t r;
  char revision[128], item[128], item_revision[128];
  int i;
  CHECK(!attach(p, port, "readiness-controller"));
  for (i = 0; i < 4; ++i) {
    memset(&r, 0, sizeof(r));
    r.operation = i % 2 ? SL_QUEUE_STOP : SL_QUEUE_OFFER;
    r.text = i % 2 ? NULL : i ? "second" : "first";
    CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
    copy(revision, sizeof(revision), p->revision);
    memset(&r, 0, sizeof(r));
    r.operation = SL_QUEUE_SYNCHRONIZE;
    CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
    CHECK(!strcmp(revision, p->revision));
    CHECK(p->count == (size_t)(i / 2 + 1) && p->stopped == i % 2);
  }
  copy(item, sizeof(item), p->entries[1].id);
  copy(item_revision, sizeof(item_revision), p->entries[1].revision);
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_RESUME;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && !p->stopped);
  CHECK(!strcmp(p->entries[1].revision, item_revision));
  r.operation = SL_QUEUE_SET_INTENT;
  r.item_id = item;
  r.item_revision = item_revision;
  r.mode = SL_PROMPT_QUEUE_MODE_STEER;
  r.enabled = DEMO_SET_INTENT_IF_PAUSED;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED);
  CHECK(!strcmp(p->entries[1].revision, item_revision));
  r.enabled = 0;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  demo_link_close(&p->link);
  return 0;
}

static int large_owner_case(peer_t *p, unsigned short port) {
  sl_queue_request_t r;
  sl_config_t config;
  size_t i;
  char id[128], revision[128], token[128];
  char *text = malloc(DEMO_PROMPT_MAX + 2);
  CHECK(text);
  sl_config_init(&config);
  CHECK(config.line_max_len == DEMO_PROMPT_MAX);
  memset(text, 'x', DEMO_PROMPT_MAX + 1);
  text[DEMO_PROMPT_MAX] = 0;
  CHECK(!attach(p, port, "large-controller"));
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_OFFER;
  r.text = text;
  r.enabled = 1;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 1);
  CHECK(!strcmp(text, p->entries[0].text));
  copy(id, sizeof(id), p->entries[0].id);
  copy(revision, sizeof(revision), p->entries[0].revision);
  r.operation = SL_QUEUE_BEGIN_EDIT;
  r.item_id = id;
  r.item_revision = revision;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  copy(token, sizeof(token), p->result_token);
  copy(revision, sizeof(revision), p->entries[0].revision);
  r.operation = SL_QUEUE_END_EDIT;
  r.item_revision = revision;
  r.edit_token = token;
  text[0] = 'Y';
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  CHECK(!strcmp(p->entries[0].id, id) && !strcmp(p->entries[0].text, text));
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_OFFER;
  r.text = text;
  r.enabled = 1;
  text[DEMO_PROMPT_MAX] = 'x';
  text[DEMO_PROMPT_MAX + 1] = 0;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED && p->count == 1);
  text[DEMO_PROMPT_MAX] = 0;
  for (i = 1; i < DEMO_ITEM_MAX; ++i)
    CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == i + 1);
  demo_link_close(&p->link);
  CHECK(!attach(p, port, "large-controller") && p->count == DEMO_ITEM_MAX);
  for (i = 0; i < p->count; ++i)
    CHECK(p->entries[i].held && !strcmp(p->entries[i].text, text));
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_CLEAR;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && !p->count);
  demo_link_close(&p->link);
  free(text);
  return 0;
}
static int owner_cases(peer_t *p, unsigned short port) {
  sl_queue_request_t r;
  char first[128], second[128], token[128], revision[128];
  unsigned long offer_id;
  /* The handle previously issued ID 1, but this volatile owner has no record
   * of it. A restarted owner cannot call that historical outcome rejected. */
  p->serial = 1;
  CHECK(attach(p, port, "controller-A") == 0 && !p->count);
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_RESOLVE;
  r.target_request_id = 1;
  p->watch_target = 1;
  CHECK(!call(p, &r) && p->watched && p->watched_status == SL_QUEUE_UNKNOWN);
  p->watch_target = 0;
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_STOP;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->stopped);
  r.operation = SL_QUEUE_OFFER;
  r.text = "first";
  r.enabled = 1;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 1);
  CHECK(p->entries[0].held);
  offer_id = p->serial;
  copy(first, sizeof(first), p->result_id);
  /* Duplicate admission is a result replay, not a second input. */
  CHECK(!call_id(p, &r, offer_id) && p->count == 1 &&
        !strcmp(first, p->result_id));
  r.text = "second";
  r.enabled = 1;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 2);
  copy(second, sizeof(second), p->result_id);
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_BEGIN_EDIT;
  r.item_id = first;
  r.item_revision = p->entries[0].revision;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED &&
        p->entries[0].edit_held);
  copy(token, sizeof(token), p->result_token);
  copy(revision, sizeof(revision), p->result_revision);
  demo_link_close(&p->link);
  CHECK(!attach(p, port, "controller-A") && p->count == 2 &&
        p->entries[0].edit_held && *p->entries[0].token);
  r.operation = SL_QUEUE_RESOLVE;
  r.item_id = NULL;
  r.item_revision = NULL;
  r.target_request_id = offer_id;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 2);
  demo_link_close(&p->link);
  p->serial = 0;
  CHECK(!attach(p, port, "controller-B") && p->count == 2 &&
        p->entries[0].edit_held && !*p->entries[0].token);
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_END_EDIT;
  r.item_id = first;
  r.item_revision = revision;
  r.edit_token = token;
  r.text = "stale controller";
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED &&
        !strcmp(p->entries[0].text, "first"));
  r.operation = SL_QUEUE_BEGIN_EDIT;
  r.edit_token = NULL;
  r.text = NULL;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED &&
        strcmp(token, p->result_token));
  copy(token, sizeof(token), p->result_token);
  copy(revision, sizeof(revision), p->result_revision);
  r.operation = SL_QUEUE_ABORT_EDIT;
  r.item_revision = revision;
  r.edit_token = token;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED &&
        !p->entries[0].edit_held);
  r.operation = SL_QUEUE_WITHDRAW;
  copy(revision, sizeof(revision), p->entries[0].revision);
  r.item_revision = revision;
  r.edit_token = NULL;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 1 &&
        !strcmp(p->entries[0].id, second));
  /* A frontend can see a stale row again after eviction. Even with a new
   * request ID the owner must reject its withdrawal and preserve the next row.
   */
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED && p->count == 1 &&
        !strcmp(p->entries[0].id, second));
  /* Programmatic approval offers use the same owner FIFO as native input. */
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_OFFER;
  r.text = "held first";
  r.enabled = 1;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  while (p->count != 2 || !p->entries[1].held)
    CHECK(!receive(p));
  r.text = "held second";
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  while (p->count != 3 || !p->entries[2].held)
    CHECK(!receive(p));
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_BEGIN_EDIT;
  r.item_id = p->entries[2].id;
  r.item_revision = p->entries[2].revision;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED &&
        !p->entries[2].edit_held);
  r.operation = SL_QUEUE_APPROVE;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_REJECTED && p->entries[1].held &&
        p->entries[2].held);
  r.operation = SL_QUEUE_AUTO_APPROVAL;
  r.item_id = r.item_revision = NULL;
  r.enabled = 1;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->approval &&
        !p->entries[1].held && !p->entries[2].held);
  /* Clean the injected examples atomically before exercising the real editor.
   */
  r.operation = SL_QUEUE_CLEAR;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && !p->count);
  r.operation = SL_QUEUE_AUTO_APPROVAL;
  r.enabled = 0;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && !p->approval);
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_OFFER;
  r.text = "second";
  r.enabled = 0;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->count == 1);
  r.operation = SL_QUEUE_STOP;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED && p->stopped);
  demo_link_close(&p->link);
  return 0;
}
typedef struct frontend {
  int master, stage, failed;
  int connecting, ready;
  demo_client_t *client;
  double deadline;
  char revision[128];
} frontend_t;
static int frontend_event(void *context, int kind, const char *text) {
  frontend_t *f = context;
  (void)text;
  if (kind == DEMO_CONNECTING && ++f->connecting == 1)
    return demo_client_reconnect(f->client);
  if (kind == DEMO_READY && !f->ready++) {
    if (f->connecting != 2) {
      fprintf(stderr, "Host callback reconnect was lost (%d attempts)\n",
              f->connecting);
      f->failed = 1;
    }
  }
  return SL_OK;
}
static void drive(sl_t *sl, void *context) {
  frontend_t *f = context;
  sl_queue_backend_info_t info;
  sl_queue_entry_t e;
  char drain[2048];
  const char *keys = NULL;
  while (read(f->master, drain, sizeof(drain)) > 0) {
  }
  if (sl_queue_backend_info(sl, &info) != SL_OK || !info.synchronized)
    return;
  if (now() > f->deadline) {
    fprintf(stderr, "frontend stage %d: draft='%s', visible=%lu pending=%lu\n",
            f->stage, sl_buffer(sl), (unsigned long)info.visible_count,
            (unsigned long)info.pending_count);
    f->failed = 1;
    (void)write(f->master, "\033n\004", 3);
    f->deadline = now() + 2000;
    return;
  }
  if (!f->stage) {
    keys = "native\rnew";
    f->stage = 1;
  } else if (f->stage == 1 && info.visible_count == 2 && !info.pending_count) {
    sl_queue_request_t r;
    memset(&r, 0, sizeof(r));
    r.operation = SL_QUEUE_STOP;
    if (sl_queue_backend_request(sl, &r, NULL) != SL_OK)
      f->failed = 1;
    f->stage = 11;
  } else if (f->stage == 11 && info.visible_count == 2 && !info.pending_count) {
    sl_queue_request_t r;
    int stopped;
    if (sl_get_prompt_queue_stopped(sl, &stopped) != SL_OK || !stopped)
      return;
    if (strcmp(sl_buffer(sl), "new"))
      f->failed = 1;
    /* Handoff a proposal, then deliberately reconnect before its wake pipe
     * flush. Resolve the original ID as unaccepted; never auto-flush it. */
    memset(&r, 0, sizeof(r));
    r.text = "not sent";
    if (sl_queue_backend_request(sl, &r, NULL) != SL_OK ||
        demo_client_reconnect(f->client) != SL_OK)
      f->failed = 1;
    f->stage = 6;
  } else if (f->stage == 6 && info.visible_count == 2 &&
             info.pending_count == 1) {
    sl_queue_pending_info_t pending;
    if (sl_queue_backend_pending(sl, 0, &pending) != SL_OK || pending.pending ||
        pending.status != SL_QUEUE_REJECTED)
      return;
    if (strcmp(sl_buffer(sl), "new"))
      f->failed = 1;
    keys = "\033n\033e";
    f->stage = 7;
  } else if (f->stage == 7 && !strcmp(sl_buffer(sl), "not sent")) {
    keys = "\033n\033e";
    f->stage = 2;
  } else if (f->stage == 2 && !strcmp(sl_buffer(sl), "native")) {
    keys = " edited\rnew";
    f->stage = 3;
  } else if (f->stage == 3 && !info.pending_count &&
             sl_queue_backend_entry(sl, 1, &e) == SL_OK &&
             !strcmp(e.text, "native edited")) {
    if (strcmp(sl_buffer(sl), "new"))
      f->failed = 1;
    keys = "\033n\033e";
    f->stage = 4;
  } else if (f->stage == 4 && !strcmp(sl_buffer(sl), "native edited")) {
    copy(f->revision, sizeof(f->revision), info.revision);
    keys = "\001\013\004";
    f->stage = 5;
  }
  if (keys && write(f->master, keys, strlen(keys)) != (ssize_t)strlen(keys))
    f->failed = 1;
}
static int frontend_case(peer_t *p, unsigned short port) {
  frontend_t f;
  demo_client_t *client = demo_client_create("127.0.0.1", port);
  sl_config_t config;
  sl_t *sl;
  struct winsize size;
  int slave;
  char *line;
  CHECK(client);
  memset(&f, 0, sizeof(f));
  f.client = client;
  demo_client_events(client, frontend_event, &f);
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(!openpty(&f.master, &slave, NULL, NULL, &size) &&
        !demo_nonblock(f.master));
  f.deadline = now() + 5000;
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  config.prompt_queue = 1;
  config.prompt_queue_max_entries = DEMO_ITEM_MAX;
  config.queue_backend = demo_client_backend(client);
  config.queue_backend_context = client;
  sl = sl_create_with_config(&config);
  CHECK(sl && demo_client_attach(client, sl) == SL_OK);
  CHECK(sl_set_idle_callback(sl, drive, &f) == SL_OK);
  line = sl_next_prompt(sl, "> ", NULL);
  CHECK(!line && sl_last_readline_status(sl) == SL_READLINE_EOF &&
        f.stage == 5 && !f.failed);
  sl_destroy(sl);
  demo_client_destroy(client);
  close(f.master);
  close(slave);
  p->serial = 0;
  CHECK(!attach(p, port, "observer") && p->count == 2);
  CHECK(!strcmp(p->revision, f.revision)); /* detach did not STOP or CLEAR */
  CHECK(!strcmp(p->entries[0].text, "second") &&
        !strcmp(p->entries[1].text, "native edited"));
  CHECK(p->entries[1].edit_held && !*p->entries[1].token);
  demo_link_close(&p->link);
  return 0;
}
static int framing(void) {
  static const unsigned char payload[] = {0x81, 0x64, 't', 'e', 's', 't'};
  int pair[2], i;
  demo_link_t link;
  demo_packet_t packet = {0}, received = {0};
  uint32_t length;
  CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair) && !demo_nonblock(pair[0]));
  demo_link_init(&link, pair[0]);
  length = htonl(sizeof(payload));
  CHECK(write(pair[1], &length, 2) == 2 &&
        demo_link_read(&link, &received) == 0);
  CHECK(write(pair[1], (char *)&length + 2, 2) == 2 &&
        demo_link_read(&link, &received) == 0);
  CHECK(write(pair[1], payload, sizeof(payload)) == (ssize_t)sizeof(payload) &&
        demo_link_read(&link, &received) == 1);
  CHECK(!strcmp(demo_string(&received), "test") && demo_packet_done(&received));
  demo_packet_free(&received);
  demo_put_number(&packet, DEMO_PTY_DATA);
  demo_put_bytes(&packet, "\000\033\377", 3);
  CHECK(demo_number(&packet) == DEMO_PTY_DATA);
  {
    size_t bytes;
    const char *data = demo_bytes(&packet, &bytes);
    CHECK(!packet.failed && bytes == 3 && !memcmp(data, "\000\033\377", 3));
  }
  demo_packet_free(&packet);
  for (i = 0; i < DEMO_OUT_MAX; ++i) {
    demo_put_string(&packet, "bounded");
    CHECK(!demo_link_queue(&link, &packet));
  }
  demo_put_string(&packet, "overflow");
  CHECK(demo_link_queue(&link, &packet) == -1);
  demo_packet_free(&packet);
  link.input_limit = 8192;
  length = htonl(8193);
  CHECK(write(pair[1], &length, 4) == 4 &&
        demo_link_read(&link, &received) == -1);
  demo_link_close(&link);
  close(pair[1]);
  return 0;
}

static int closed_peer(void) {
  pid_t child = fork();
  int status;
  CHECK(child >= 0);
  if (!child) {
    int pair[2];
    struct sigaction disposition;
    demo_link_t link;
    demo_packet_t packet = {0};
    (void)signal(SIGPIPE, SIG_DFL);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
      _exit(2);
    demo_link_init(&link, pair[0]);
    demo_put_string(&packet, "pending frame");
    if (demo_link_queue(&link, &packet))
      _exit(3);
    close(pair[1]);
    status = demo_link_flush(&link);
    if (sigaction(SIGPIPE, NULL, &disposition) ||
        disposition.sa_handler != SIG_DFL)
      _exit(5);
    demo_link_close(&link);
    _exit(status == -1 ? 0 : 4);
  }
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == 0);
  return 0;
}

static int command_barrier(peer_t *p, unsigned short port, pid_t owner) {
  sl_queue_request_t request;
  demo_packet_t packet = {0};
  char prior[64];
  int stopped;
  p->serial = 0;
  p->delay_us = 2000;
  CHECK(!attach(p, port, "barrier-controller"));
  while (p->active)
    CHECK(!receive(p));
  copy(prior, sizeof(prior), p->generation);
  CHECK(!kill(owner, SIGUSR1));
  memset(&request, 0, sizeof(request));
  request.operation = SL_QUEUE_CLEAR;
  CHECK(!call(p, &request));
  request.operation = SL_QUEUE_OFFER;
  request.text = "barrier response";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  demo_put_number(&packet, DEMO_IDLE);
  demo_put_number(&packet, 1);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  while (!p->active)
    CHECK(!receive(p));
  CHECK(*prior && *p->generation && strcmp(prior, p->generation));
  stopped = p->stopped;
  demo_put_number(&packet, DEMO_CANCEL);
  demo_put_string(&packet, prior);
  demo_put_number(&packet, 37);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  while (!p->cancel_token)
    CHECK(!receive(p));
  CHECK(p->cancel_token == 37 && !p->cancel_accepted);
  request.text = "/shell";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  CHECK(p->active && stopped == p->stopped);
  request.text = "/steer barrier";
  request.mode = SL_PROMPT_QUEUE_MODE_STEER;
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  p->shells = p->barrier_steered = 0;
  demo_put_number(&packet, DEMO_IDLE);
  demo_put_number(&packet, 1);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  CHECK(!kill(owner, SIGUSR2));
  while (!p->shells) {
    CHECK(!receive(p));
    CHECK(!p->barrier_steered);
  }
  CHECK(!p->active);
  demo_link_close(&p->link);
  return 0;
}

typedef struct live {
  int master, slave, stage, failed;
  double deadline;
  char tail[256];
  size_t used;
  demo_client_t *client;
} live_t;
static int live_event(void *context, int kind, const char *text) {
  live_t *f = context;
  size_t keep;
  if (kind != DEMO_OUTPUT)
    return SL_OK;
  keep = strlen(text);
  if (keep >= sizeof(f->tail))
    return SL_ERROR_FULL;
  if (f->used + keep >= sizeof(f->tail)) {
    size_t remove = f->used + keep - sizeof(f->tail) + 1;
    memmove(f->tail, f->tail + remove, f->used - remove);
    f->used -= remove;
  }
  memcpy(f->tail + f->used, text, keep + 1);
  f->used += keep;
  return SL_OK;
}
static void live_drive(sl_t *sl, void *context) {
  live_t *f = context;
  sl_queue_backend_info_t info;
  char bytes[1024];
  ssize_t n;
  while ((n = read(f->master, bytes, sizeof(bytes))) > 0) {
  }
  (void)demo_client_idle(f->client);
  if (now() > f->deadline) {
    f->failed = 1;
    (void)write(f->master, "\033n\004", 3);
    return;
  }
  if (sl_queue_backend_info(sl, &info) != SL_OK || !info.synchronized)
    return;
  if (!f->stage) {
    (void)write(f->master, "typing", 6);
    f->stage = 1;
  } else if (f->stage == 1 && strstr(f->tail, "Try another prompt.")) {
    if (strcmp(sl_buffer(sl), "typing")) {
      fprintf(stderr, "live draft: '%s'\n", sl_buffer(sl));
      f->failed = 1;
    }
    /* Cursor-report and resize behavior belongs to the emulator tests. This
     * bare PTY verifies fd-driven output and a concurrent draft without
     * inventing terminal cursor reports. */
    (void)write(f->master, "\033n\004", 3);
    f->stage = 2;
  }
}
static int live_case(peer_t *p, unsigned short port) {
  sl_queue_request_t r;
  demo_client_t *client;
  sl_config_t config;
  sl_t *sl;
  live_t f;
  struct winsize size;
  CHECK(!attach(p, port, "live-observer"));
  p->serial = 0;
  memset(&r, 0, sizeof(r));
  r.operation = SL_QUEUE_CLEAR;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  r.operation = SL_QUEUE_RESUME;
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  r.operation = SL_QUEUE_OFFER;
  r.text = "stream while I type";
  CHECK(!call(p, &r) && p->status == SL_QUEUE_ACCEPTED);
  demo_link_close(&p->link);
  client = demo_client_create("127.0.0.1", port);
  CHECK(client);
  memset(&f, 0, sizeof(f));
  f.client = client;
  demo_client_events(client, live_event, &f);
  demo_client_options(client, 2000, 0, 0, 1);
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(!openpty(&f.master, &f.slave, NULL, NULL, &size) &&
        !demo_nonblock(f.master));
  f.deadline = now() + 3000;
  sl_config_init(&config);
  config.input_fd = config.output_fd = f.slave;
  config.prompt_queue = 1;
  config.prompt_queue_max_entries = DEMO_ITEM_MAX;
  config.queue_backend = demo_client_backend(client);
  config.queue_backend_context = client;
  sl = sl_create_with_config(&config);
  CHECK(sl && demo_client_attach(client, sl) == SL_OK);
  CHECK(sl_set_idle_callback(sl, live_drive, &f) == SL_OK &&
        sl_output_stream_begin(sl) == SL_OK);
  CHECK(!sl_next_prompt(sl, "> ", NULL) &&
        sl_last_readline_status(sl) == SL_READLINE_EOF);
  CHECK(f.stage == 2 && !f.failed);
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  demo_client_destroy(client);
  close(f.master);
  close(f.slave);
  return 0;
}
static int shell_case(peer_t *p, unsigned short port) {
  sl_queue_request_t request;
  demo_packet_t packet = {0};
  size_t before;
  p->serial = 0;
  CHECK(!attach(p, port, "shell-controller"));
  /* The previous live-editor case returns after the final visible words,
   * before its trailing newline/end event necessarily reaches the owner.
   * Start this seam test with its own response, not that finishing turn. */
  while (p->active)
    CHECK(!receive(p));
  {
    char completed[32];
    while (read(completion_fd, completed, sizeof(completed)) > 0) {
    }
  }
  memset(&request, 0, sizeof(request));
  request.operation = SL_QUEUE_CLEAR;
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  request.operation = SL_QUEUE_RESUME;
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  request.operation = SL_QUEUE_OFFER;
  request.text = "shell-active";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  /* Hand off at a source seam with a second turn already accepted. */
  request.text = "background turn";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  demo_put_number(&packet, DEMO_IDLE);
  demo_put_number(&packet, 0);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  while (!p->active)
    CHECK(!receive(p));
  demo_put_number(&packet, DEMO_SHELL_BEGIN);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  while (!p->shells)
    CHECK(!receive(p));
  CHECK(p->active && !strcmp(p->last_source, "\n\n"));
  before = p->source_bytes;
  /* Keep the subscription unread while an independent fixture pipe observes
   * both producer completions, including any variable-length chart segment. */
  {
    int completed;
    double deadline = now() + 10000;
    for (completed = 0; completed < 2; ++completed) {
      char byte;
      CHECK(!wait_fd(completion_fd, POLLIN, deadline));
      CHECK(read(completion_fd, &byte, 1) == 1);
    }
  }
  demo_link_close(&p->link);
  CHECK(!attach(p, port, "shell-controller"));
  CHECK(!p->active && !p->count && before == p->source_bytes);
  demo_link_close(&p->link);
  return 0;
}

static int completion_shell_case(peer_t *p, unsigned short port) {
  sl_queue_request_t request;
  demo_packet_t packet = {0};
  p->serial = 0;
  p->delay_us = 20000;
  CHECK(!attach(p, port, "completion-shell"));
  memset(&request, 0, sizeof(request));
  request.operation = SL_QUEUE_OFFER;
  request.text = "completion seam";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  request.text = "following turn";
  CHECK(!call(p, &request) && p->status == SL_QUEUE_ACCEPTED);
  p->source_tail[0] = 0;
  p->shells = 0;
  demo_put_number(&packet, DEMO_IDLE);
  demo_put_number(&packet, 0);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  /* Request after the final paragraph begins. Completion is the next seam;
   * the already accepted following turn must not delay the terminal grant. */
  while (!strstr(p->source_tail, "Try another"))
    CHECK(!receive(p));
  demo_put_number(&packet, DEMO_SHELL_BEGIN);
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  while (!p->shells)
    CHECK(!receive(p));
  CHECK(!p->active && strstr(p->source_tail, "Try another prompt.\n"));
  demo_link_close(&p->link);
  return 0;
}

static int remote_terminal_case(unsigned short port) {
  int master, slave, status, sent = 0, binary = 0;
  pid_t frontend;
  struct winsize size;
  struct pollfd wait;
  char bytes[2048];
  size_t used = 0;
  const char expected[] = "REMOTE_BINARY_\000BYTE";
  memset(&size, 0, sizeof(size));
  size.ws_row = 12;
  size.ws_col = 80;
  CHECK(!openpty(&master, &slave, NULL, NULL, &size));
  frontend = fork();
  CHECK(frontend >= 0);
  if (!frontend) {
    sl_config_t config;
    sl_t *editor;
    struct sockaddr_in address;
    int exit_status = -1, result;
    alarm(3);
    close(master);
    sl_config_init(&config);
    config.input_fd = config.output_fd = slave;
    editor = sl_create_with_config(&config);
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(0x7f000001UL);
    result = editor ? demo_terminal_remote(editor, &address, &exit_status)
                    : SL_ERROR;
    sl_destroy(editor);
    close(slave);
    _exit(result == SL_OK && exit_status == 7 ? 0 : 1);
  }
  close(slave);
  wait.fd = master;
  wait.events = POLLIN;
  wait.revents = 0;
  while (used < sizeof(bytes) - 1 && poll(&wait, 1, 3500) > 0) {
    ssize_t got = read(master, bytes + used, sizeof(bytes) - used - 1);
    size_t i;
    if (got <= 0)
      break;
    used += (size_t)got;
    bytes[used] = 0;
    if (!sent && strstr(bytes, "REMOTE_READY> ")) {
      const char command[] = "printf 'REMOTE_BINARY_\\000BYTE\\n'; exit 7\n";
      if (write(master, command, sizeof(command) - 1) !=
          (ssize_t)sizeof(command) - 1)
        break;
      sent = 1;
    }
    for (i = 0; i + sizeof(expected) - 1 <= used; ++i)
      if (!memcmp(bytes + i, expected, sizeof(expected) - 1))
        binary = 1;
  }
  close(master);
  CHECK(waitpid(frontend, &status, 0) == frontend && WIFEXITED(status) &&
        !WEXITSTATUS(status) && sent && binary);
  return 0;
}

/* Stand in for a shell that ignores hangup and never drains its input. Avoid
 * timing external stty/sleep startup under Memcheck's child instrumentation. */
static int nonreader_shell(void) {
  struct termios attributes;
  char marker[64];
  size_t length;
  CHECK(!tcgetattr(STDIN_FILENO, &attributes));
  attributes.c_lflag &= ~(ICANON | ECHO);
  CHECK(!tcsetattr(STDIN_FILENO, TCSANOW, &attributes));
  CHECK(signal(SIGHUP, SIG_IGN) != SIG_ERR);
  alarm(10);
  snprintf(marker, sizeof(marker), "REMOTE_NONREADER %ld\n", (long)getpid());
  length = strlen(marker);
  CHECK(write(STDOUT_FILENO, marker, length) == (ssize_t)length);
  for (;;)
    pause();
}

static int terminal_disconnect_case(peer_t *p, unsigned short port,
                                    int saturate) {
  struct sockaddr_in address;
  demo_packet_t packet = {0};
  char text[2048] = {0}, bytes[2048];
  const char marker[] = "REMOTE_NONREADER ";
  size_t used = 0;
  long shell = 0;
  double deadline;
  int fd, i;
  demo_link_close(&p->link);
  fd = socket(AF_INET, SOCK_STREAM, 0);
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(fd >= 0 && !connect(fd, (struct sockaddr *)&address, sizeof(address)) &&
        !demo_nonblock(fd));
  demo_link_init(&p->link, fd);
  demo_put_number(&packet, DEMO_PTY_OPEN);
  demo_put_number(&packet, 12);
  demo_put_number(&packet, 80);
  demo_put_string(&packet, "xterm-256color");
  CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
  deadline = now() + 2000;
  for (;;) {
    int got = demo_link_read(&p->link, &packet);
    CHECK(got >= 0);
    if (got) {
      unsigned long kind = demo_number(&packet);
      demo_packet_free(&packet);
      CHECK(kind == DEMO_PTY_READY);
      break;
    }
    CHECK(!wait_fd(fd, POLLIN, deadline));
  }
  deadline = now() + 2000;
  while (!shell) {
    int got = demo_link_read(&p->link, &packet);
    CHECK(got >= 0);
    if (got) {
      size_t length;
      const char *data, *at;
      CHECK(demo_number(&packet) == DEMO_PTY_DATA);
      data = demo_bytes(&packet, &length);
      CHECK(!packet.failed && length < sizeof(text) - used);
      memcpy(text + used, data, length);
      used += length;
      text[used] = 0;
      at = text;
      while ((at = strstr(at, marker)) != NULL) {
        if (strchr(at, '\n') &&
            sscanf(at + sizeof(marker) - 1, "%ld", &shell) == 1)
          break;
        at += sizeof(marker) - 1;
      }
      demo_packet_free(&packet);
    } else
      CHECK(!wait_fd(fd, POLLIN, deadline));
  }
  CHECK(shell > 0);
  if (saturate) {
    memset(bytes, 'x', sizeof(bytes));
    for (i = 0; i < 16; ++i) {
      struct pollfd observation;
      demo_put_number(&packet, DEMO_PTY_DATA);
      demo_put_bytes(&packet, bytes, sizeof(bytes));
      CHECK(!demo_link_queue(&p->link, &packet) && !flush(p));
      /* Let the real PTY apply backpressure and observe that the session
       * stays alive until the frontend, rather than the owner, closes it. */
      observation.fd = fd;
      observation.events = POLLIN;
      observation.revents = 0;
      CHECK(poll(&observation, 1, 20) >= 0 && kill((pid_t)shell, 0) == 0);
    }
  }
  demo_link_close(&p->link);
  deadline = now() + 700;
  while (kill((pid_t)shell, 0) == 0 && now() < deadline)
    (void)poll(NULL, 0, 5);
  CHECK(kill((pid_t)shell, 0) < 0 && errno == ESRCH);
  return 0;
}

int main(int argc, char **argv) {
  int startup[2], status, result, port;
  FILE *output;
  char line[128];
  int completion[2];
  pid_t child;
  peer_t *p;
  int terminal_only = argc == 3 && !strcmp(argv[1], "disconnect");
  int readiness_only = argc == 3 && !strcmp(argv[1], "readiness");
  int stream_only = argc == 3 && !strcmp(argv[1], "stream");
  const char *owner_path = terminal_only || readiness_only || stream_only
                               ? argv[2]
                           : argc == 2 ? argv[1]
                                       : NULL;
  if (argc == 2 && !strcmp(argv[1], "-i"))
    return nonreader_shell();
  if (argc == 2 && !strcmp(argv[1], "closed-peer"))
    return closed_peer();
  CHECK(owner_path && !framing() && !closed_peer());
  child = fork();
  CHECK(child >= 0);
  if (!child) {
    execl(owner_path, owner_path, "invalid-port", (char *)NULL);
    _exit(127);
  }
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) &&
        WEXITSTATUS(status) == 1);
  CHECK(!pipe(startup));
  {
    CHECK(!pipe(completion));
    completion_fd = completion[0];
    CHECK(!demo_nonblock(completion_fd));
    {
      char number[32];
      snprintf(number, sizeof(number), "%d", completion[1]);
      CHECK(!setenv("SOFTLINE_CHAT_TEST_COMPLETION_FD", number, 1));
    }
  }
  child = fork();
  CHECK(child >= 0);
  if (!child) {
    close(completion[0]);
    dup2(startup[1], STDOUT_FILENO);
    close(startup[0]);
    close(startup[1]);
    setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "0", 1);
    if (stream_only)
      setenv("SOFTLINE_CHAT_CHAR_MS", "20", 1);
    else
      unsetenv("SOFTLINE_CHAT_CHAR_MS");
    setenv("SOFTLINE_CHAT_TEST_SIGNALS", "1", 1);
    setenv("SHELL", terminal_only ? argv[0] : "/bin/sh", 1);
    setenv("ENV", "", 1);
    setenv("PS1", "REMOTE_READY> ", 1);
    execl(owner_path, owner_path, "0", (char *)NULL);
    _exit(127);
  }
  close(startup[1]);
  close(completion[1]);
  unsetenv("SOFTLINE_CHAT_TEST_COMPLETION_FD");
  output = fdopen(startup[0], "r");
  CHECK(output && fgets(line, sizeof(line), output) &&
        sscanf(line, "LISTEN 127.0.0.1 %d", &port) == 1);
  p = calloc(1, sizeof(*p));
  CHECK(p);
  demo_link_init(&p->link, -1);
  signal(SIGPIPE, SIG_IGN);
  if (terminal_only)
    result = terminal_disconnect_case(p, (unsigned short)port, 0) ||
             terminal_disconnect_case(p, (unsigned short)port, 1);
  else if (readiness_only)
    result = readiness_case(p, (unsigned short)port);
  else if (stream_only)
    result = stream_case(p, (unsigned short)port);
  else {
    result = large_owner_case(p, (unsigned short)port);
    if (!result)
      result = owner_cases(p, (unsigned short)port);
    if (!result)
      result = frontend_case(p, (unsigned short)port);
    if (!result)
      result = live_case(p, (unsigned short)port);
    if (!result)
      result = shell_case(p, (unsigned short)port);
    if (!result)
      result = completion_shell_case(p, (unsigned short)port);
    if (!result)
      result = command_barrier(p, (unsigned short)port, child);
    if (!result)
      result = remote_terminal_case((unsigned short)port);
  }
  demo_link_close(&p->link);
  free(p);
  kill(child, SIGTERM);
  CHECK(waitpid(child, &status, 0) == child);
  fclose(output);
  close(completion_fd);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  return result;
}
