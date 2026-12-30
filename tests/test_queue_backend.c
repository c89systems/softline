#define _DEFAULT_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <softline/form.h>
#include <softline/softline.h>
#include <softline/transcript.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(test)                                                            \
  do {                                                                         \
    if (!(test)) {                                                             \
      fprintf(stderr, "%d: %s\n", __LINE__, #test);                            \
      return 1;                                                                \
    }                                                                          \
  } while (0)

#define LARGE_PASTE_LEN (128u * 1024u)

enum approval_outcome {
  APPROVAL_ACCEPTED,
  APPROVAL_REFUSED,
  APPROVAL_WITHDRAW_REJECTED,
  APPROVAL_REJECTED,
  APPROVAL_REPLACED,
  APPROVAL_SUPERSEDED,
  APPROVAL_LIFTED,
  APPROVAL_REHELD,
  APPROVAL_EXPLICIT,
  APPROVAL_EXPLICIT_REJECTED,
  APPROVAL_AFTER_METADATA,
  APPROVAL_AFTER_REPLACEMENT,
  APPROVAL_BEFORE_DELTA,
  APPROVAL_REJECTED_BEFORE_DELTA,
  WITHDRAW_BEFORE_DELTA,
  WITHDRAW_REJECTED_BEFORE_PUMP,
  WITHDRAW_REJECTED_AFTER_PUMP,
  APPROVAL_WITHDRAWN
};

enum sync_outcome {
  SYNC_SNAPSHOT,
  SYNC_REFUSED,
  SYNC_REJECTED,
  SYNC_RECONNECT,
  SYNC_ITEM_BUSY,
  SYNC_WITHDRAW_OLD_REVISION,
  SYNC_GAP,
  SYNC_GAP_SKIPPED_SAVE,
  SYNC_GAP_BEFORE_ACK,
  SYNC_EARLY_SNAPSHOT,
  SYNC_EARLY_DELTA,
  SYNC_HOLD_BEFORE_ACK,
  SYNC_REMOVE_BEFORE_ACK,
  SYNC_EVICTED,
  SYNC_EVICT_METADATA,
  SYNC_EVICT_BEFORE_CANCEL,
  SYNC_EVICT_BEFORE_ACK,
  SYNC_PARTIAL_BEFORE_ACK,
  SYNC_COMPLETE_BEFORE_ACK,
  SYNC_EVICT_AFTER_ACK
};

enum edit_case {
  EDIT_SAVE,
  EDIT_STEER,
  EDIT_BOUND,
  EDIT_SUPERSEDED,
  DISCARD_ACK_FIRST,
  DISCARD_REJECTED,
  DISCARD_EMPTY_REJECTED,
  DISCARD_REPLACED,
  DISCARD_RESOLVED,
  DISCARD_RESOLVED_REPLACED,
  DISCARD_HOLD_REFUSED
};

enum review_update {
  RELEASE_REVIEW,
  REMOVE_REVIEW,
  REPLACE_REVIEW,
  REPLACE_INLINE,
  REPLACE_INLINE_TYPING
};

struct bridge {
  sl_t *sl;
  int calls, detached, reentry, failed, stage, master, signal[2], version;
  enum edit_case edit_case;
  int reject_sync;
  int mirror_limit;
  unsigned long unsupported;
  int wake_requests;
  int state_before_save;
  const char *review_keys;
  enum review_update review_update;
  int suspend_review;
  sl_transcript_id_t transcript;
  enum approval_outcome approval_outcome;
  enum sync_outcome save_sync;
  sl_queue_request_id_t save_request;
  int stops, aborts, stop_order, abort_order, reject_abort;
  sl_queue_request_id_t stop_id, abort_id;
  sl_prompt_id_t local_id;
  sl_queue_request_t request;
  char text[256], id[128], revision[128], token[128];
};

static int request(void *context, const sl_queue_request_t *value) {
  struct bridge *bridge = context;
  sl_queue_change_t change;
  ++bridge->calls;
  if (value->operation == SL_QUEUE_STOP) {
    ++bridge->stops;
    bridge->stop_id = value->request_id;
    bridge->stop_order = bridge->calls;
  }
  if (value->operation == SL_QUEUE_ABORT_EDIT) {
    ++bridge->aborts;
    bridge->abort_id = value->request_id;
    bridge->abort_order = bridge->calls;
    if (bridge->reject_abort)
      return SL_ERROR_IO;
  }
  bridge->request = *value;
  if (bridge->reject_sync && value->operation == SL_QUEUE_SYNCHRONIZE)
    return SL_ERROR_NOT_READY;
  if (value->operation == SL_QUEUE_SYNCHRONIZE &&
      bridge->save_sync == SYNC_REFUSED) {
    CHECK(write(bridge->signal[1], "d", 1) == 1);
    return SL_ERROR_NOT_READY;
  }
  snprintf(bridge->text, sizeof(bridge->text), "%s",
           value->text ? value->text : "");
  snprintf(bridge->id, sizeof(bridge->id), "%s",
           value->item_id ? value->item_id : "");
  snprintf(bridge->revision, sizeof(bridge->revision), "%s",
           value->item_revision ? value->item_revision : "");
  snprintf(bridge->token, sizeof(bridge->token), "%s",
           value->edit_token ? value->edit_token : "");
  bridge->request.text = value->text ? bridge->text : NULL;
  bridge->request.item_id = value->item_id ? bridge->id : NULL;
  bridge->request.item_revision =
      value->item_revision ? bridge->revision : NULL;
  bridge->request.edit_token = value->edit_token ? bridge->token : NULL;
  if (value->operation == SL_QUEUE_BEGIN_EDIT &&
      bridge->edit_case == DISCARD_HOLD_REFUSED)
    return SL_ERROR_NOT_READY;
  if (value->operation == SL_QUEUE_APPROVE && bridge->calls == 4 &&
      (bridge->approval_outcome == APPROVAL_REFUSED ||
       bridge->approval_outcome == APPROVAL_WITHDRAW_REJECTED)) {
    CHECK(write(bridge->signal[1], "f", 1) == 1);
    return SL_ERROR_FULL;
  }
  if (bridge->reentry) {
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_DISCONNECTED;
    CHECK(sl_queue_backend_update(bridge->sl, &change) == SL_ERROR_INVALID);
    sl_destroy(bridge->sl);
    CHECK(bridge->sl && !bridge->detached);
  }
  if (bridge->failed ||
      (bridge->wake_requests && write(bridge->signal[1], "r", 1) != 1))
    return SL_ERROR_IO;
  return SL_OK;
}

static void detach(void *context) {
  struct bridge *bridge = context;
  ++bridge->detached;
  bridge->sl = NULL;
}

static int snapshot(sl_t *sl, const char *revision,
                    const sl_queue_entry_t *entries, size_t count) {
  sl_queue_change_t change;
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_SNAPSHOT;
  change.revision = revision;
  change.entries = entries;
  change.count = change.total_count = count;
  return sl_queue_backend_update(sl, &change);
}

static sl_t *create(struct bridge *bridge, int input, int output,
                    size_t limit) {
  sl_config_t config;
  sl_queue_backend_t backend;
  sl_config_init(&config);
  memset(&backend, 0, sizeof(backend));
  backend.request = request;
  backend.detach = detach;
  backend.capabilities = (1UL << (SL_QUEUE_RESOLVE + 1)) - 1;
  backend.capabilities &= ~bridge->unsupported;
  if (bridge->save_sync == SYNC_RECONNECT)
    backend.capabilities &= ~(1UL << SL_QUEUE_RESOLVE);
  backend.max_pending_requests = limit;
  config.input_fd = input;
  config.output_fd = output;
  config.prompt_queue = 1;
  if (bridge->mirror_limit)
    config.prompt_queue_max_entries = bridge->mirror_limit;
  config.queue_backend = &backend;
  config.queue_backend_context = bridge;
  bridge->sl = sl_create_with_config(&config);
  /* The constructor must copy this stack callback table. */
  backend.request = NULL;
  return bridge->sl;
}

static int api(void) {
  struct bridge bridge;
  sl_t *sl;
  sl_queue_request_t offer;
  sl_queue_request_id_t first, second, third;
  sl_queue_backend_info_t info;
  sl_queue_pending_info_t pending;
  sl_queue_entry_t entry, borrowed;
  sl_queue_change_t change;
  sl_queue_result_t result;
  sl_prompt_queue_entry_info_t local;
  char *text = NULL;
  int pipefd[2], calls;
  memset(&bridge, 0, sizeof(bridge));
  CHECK(pipe(pipefd) == 0);
  sl = create(&bridge, pipefd[0], pipefd[1], 2);
  CHECK(sl && sl->queue_backend_entry && snapshot(sl, "q0", NULL, 0) == SL_OK);
  CHECK(bridge.calls == 0);
  bridge.reentry = 1;
  memset(&offer, 0, sizeof(offer));
  offer.operation = SL_QUEUE_OFFER;
  offer.text = " first ";
  CHECK(sl_queue_backend_request(sl, &offer, &first) == SL_OK && first);
  CHECK(sl_queue_backend_pending(sl, 0, &pending) == SL_OK && pending.pending);
  CHECK(!strcmp(pending.request.text, " first "));
  CHECK(sl_set_buffer(sl, "newer draft") == SL_OK);
  memset(&entry, 0, sizeof(entry));
  entry.id = "opaque/backend-A";
  entry.revision = "item-A:1";
  entry.text = "first";
  entry.ready = 1;
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q0";
  change.revision = "q1";
  change.entries = &entry;
  change.count = 1;
  change.total_count = 1;
  change.request_id = first;
  calls = bridge.calls;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK && bridge.calls == calls);
  CHECK(sl_queue_backend_entry(sl, 0, &borrowed) == SL_OK && borrowed.ready);
  CHECK(sl_prompt_queue_info(sl, 0, &local) == SL_OK && !local.eligible);
  CHECK(sl_prompt_queue_take(sl, 0, &text) == SL_ERROR_UNSUPPORTED && !text);
  CHECK(sl_prompt_queue_clear(sl) == SL_ERROR_UNSUPPORTED);
  CHECK(sl_set_auto_approval(sl, 1) == SL_ERROR_UNSUPPORTED);
  CHECK(sl_prompt_queue_replace(sl, 0, "unauthorized") == SL_ERROR_UNSUPPORTED);
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  change.kind = SL_QUEUE_REMOVE;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.item_id = entry.id;
  change.count = 0;
  change.total_count = 0;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  memset(&result, 0, sizeof(result));
  result.request_id = first;
  result.item_id = entry.id;
  result.item_revision = entry.revision;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_prompt_queue_count(sl) == 0 &&
        !strcmp(sl_buffer(sl), "newer draft"));
  CHECK(sl_queue_backend_request(sl, &offer, &first) == SL_OK);
  CHECK(sl_queue_backend_request(sl, &offer, &second) == SL_OK &&
        second != first);
  CHECK(sl_queue_backend_request(sl, &offer, &third) == SL_ERROR_FULL &&
        !third);
  result.request_id = first;
  result.status = SL_QUEUE_REJECTED;
  result.reason = "admission rejected";
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_queue_backend_recover(sl, first) == SL_ERROR_INVALID);
  CHECK(sl_set_buffer(sl, "") == SL_OK);
  CHECK(sl_queue_backend_recover(sl, first) == SL_OK &&
        !strcmp(sl_buffer(sl), " first "));
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_DISCONNECTED;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  CHECK(sl_set_buffer(sl, "") == SL_OK);
  CHECK(sl_queue_backend_recover(sl, second) == SL_ERROR_NOT_READY);
  CHECK(sl_queue_backend_request(sl, &offer, &third) == SL_ERROR_NOT_READY);
  CHECK(snapshot(sl, "q2", NULL, 0) == SL_OK);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.synchronized);
  result.request_id = second;
  result.status = SL_QUEUE_ACCEPTED;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  change.kind = SL_QUEUE_STATE;
  change.previous_revision = "wrong";
  change.revision = "q3";
  calls = bridge.calls;
  CHECK(sl_queue_backend_update(sl, &change) == SL_ERROR_CONFLICT &&
        calls == bridge.calls);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.synchronized);
  CHECK(snapshot(sl, "q3", NULL, 0) == SL_OK);
  CHECK(snapshot(sl, "q1", NULL, 0) == SL_ERROR_CONFLICT);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK &&
        !strcmp(info.revision, "q3"));
  sl_destroy(sl);
  CHECK(bridge.detached == 1 && bridge.sl == NULL);
  close(pipefd[0]);
  close(pipefd[1]);
  return 0;
}

static int failures(void) {
  struct bridge bridge;
  sl_queue_request_t request_value;
  sl_queue_request_id_t offer, control;
  sl_queue_result_t result;
  sl_queue_backend_info_t info;
  sl_queue_entry_t entries[2];
  sl_queue_change_t change;
  sl_queue_pending_info_t pending;
  sl_t *sl;
  int pipes[2], calls;
  memset(&bridge, 0, sizeof(bridge));
  CHECK(pipe(pipes) == 0);
  sl = create(&bridge, pipes[0], pipes[1], 1);
  CHECK(sl);
  memset(entries, 0, sizeof(entries));
  entries[0].id = "item";
  entries[0].revision = "v1";
  entries[0].text = "accepted";
  entries[0].held = 1;
  CHECK(snapshot(sl, "q0", entries, 1) == SL_OK);
  CHECK(sl_set_buffer(sl, "unsent") == SL_OK);
  memset(&request_value, 0, sizeof(request_value));
  request_value.text = "proposal";
  bridge.failed = 1;
  CHECK(sl_queue_backend_request(sl, &request_value, &offer) == SL_ERROR_IO &&
        !offer);
  CHECK(!strcmp(sl_buffer(sl), "unsent"));
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  bridge.failed = 0;
  request_value.operation = SL_QUEUE_BEGIN_EDIT;
  request_value.item_id = "item";
  request_value.text = NULL;
  CHECK(sl_queue_backend_request(sl, &request_value, &offer) == SL_OK);
  memset(&result, 0, sizeof(result));
  result.request_id = offer;
  result.status = SL_QUEUE_REJECTED;
  result.reason = "claim won before edit";
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK &&
        !strcmp(sl_buffer(sl), "unsent"));
  CHECK(sl_prompt_queue_count(sl) == 1 &&
        sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  memset(&request_value, 0, sizeof(request_value));
  request_value.text = "retained proposal";
  CHECK(sl_queue_backend_request(sl, &request_value, &offer) == SL_OK);
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_DISCONNECTED;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  entries[1] = entries[0];
  CHECK(snapshot(sl, "q1", entries, 2) ==
        SL_ERROR_INVALID); /* duplicate identity is atomic */
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.synchronized &&
        !strcmp(info.revision, "q0"));
  CHECK(sl_prompt_queue_count(sl) == 1 && !strcmp(sl_buffer(sl), "unsent"));
  CHECK(snapshot(sl, "q0", entries, 1) == SL_OK);
  CHECK(sl_queue_backend_request(sl, &request_value, &control) ==
        SL_ERROR_FULL);
  /* A saturated ordinary table still has room to reconcile original outcomes.
   */
  memset(&request_value, 0, sizeof(request_value));
  request_value.operation = SL_QUEUE_RESOLVE;
  request_value.target_request_id = offer;
  CHECK(sl_queue_backend_request(sl, &request_value, &control) == SL_OK);
  CHECK(bridge.request.target_request_id == offer);
  CHECK(sl_queue_backend_request(sl, &request_value, NULL) ==
        SL_ERROR_NOT_READY);
  request_value.operation = SL_QUEUE_SYNCHRONIZE;
  CHECK(sl_queue_backend_request(sl, &request_value, &control) == SL_OK);
  result.request_id = control;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_queue_backend_request(sl, &request_value, &control) ==
        SL_OK); /* explicit retry */
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.pending_count == 1);
  CHECK(sl_queue_backend_pending(sl, 0, &pending) == SL_OK &&
        pending.request.request_id == offer &&
        pending.status == SL_QUEUE_UNKNOWN);
  CHECK(snapshot(sl, "q0", entries, 1) == SL_OK);
  result.request_id = offer;
  result.status = SL_QUEUE_REJECTED;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_set_buffer(sl, "") == SL_OK &&
        sl_queue_backend_recover(sl, offer) == SL_OK);
  CHECK(!strcmp(sl_buffer(sl), "retained proposal"));
  calls = bridge.calls;
  sl_destroy(sl);
  CHECK(bridge.calls == calls && bridge.detached == 1);
  close(pipes[0]);
  close(pipes[1]);
  return 0;
}

enum withdrawal_ack { BEFORE_EVICTION, WHILE_EVICTED, AFTER_RETURN };

static int withdrawal_window(enum withdrawal_ack when) {
  struct bridge b = {0};
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_request_t withdrawal = {0};
  sl_queue_result_t ack = {0};
  int fds[2];
  CHECK(!pipe(fds) && create(&b, fds[0], fds[1], 1));
  entry.id = "a";
  entry.revision = "v1";
  entry.text = "first";
  CHECK(snapshot(b.sl, "q1", &entry, 1) == SL_OK);
  withdrawal.operation = SL_QUEUE_WITHDRAW;
  withdrawal.item_id = ack.item_id = entry.id;
  withdrawal.item_revision = ack.item_revision = entry.revision;
  CHECK(sl_queue_backend_request(b.sl, &withdrawal, &ack.request_id) == SL_OK);
  if (when == BEFORE_EVICTION)
    CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
  change.kind = SL_QUEUE_REMOVE;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.item_id = entry.id;
  change.total_count = 1;
  CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
  if (when != BEFORE_EVICTION)
    CHECK(sl_queue_backend_request(b.sl, &withdrawal, NULL) ==
          SL_ERROR_NOT_READY);
  if (when == WHILE_EVICTED)
    CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q2";
  change.revision = "q3";
  change.item_id = NULL;
  change.entries = &entry;
  change.count = 1;
  CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
  if (when == AFTER_RETURN) {
    CHECK(sl_queue_backend_request(b.sl, &withdrawal, NULL) ==
          SL_ERROR_NOT_READY);
    CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
    CHECK(sl_queue_backend_request(b.sl, &withdrawal, NULL) ==
              SL_ERROR_NOT_READY &&
          b.calls == 1);
  } else {
    /* No pending request or continuous row. The owner checks this retry. */
    CHECK(sl_queue_backend_request(b.sl, &withdrawal, NULL) == SL_OK &&
          b.calls == 2 && !strcmp(b.id, "a") && !strcmp(b.revision, "v1"));
  }
  sl_destroy(b.sl);
  close(fds[0]);
  close(fds[1]);
  return 0;
}

static int fifo(void) {
  struct bridge bridge;
  sl_queue_entry_t entries[2];
  sl_queue_request_t r;
  sl_queue_request_id_t id;
  sl_queue_result_t result;
  sl_queue_change_t change;
  sl_queue_backend_info_t info;
  sl_t *sl;
  int pipes[2], operation;
  memset(&bridge, 0, sizeof(bridge));
  CHECK(pipe(pipes) == 0);
  sl = create(&bridge, pipes[0], pipes[1], 4);
  CHECK(sl);
  memset(entries, 0, sizeof(entries));
  entries[0].id = "first";
  entries[0].revision = "v1";
  entries[0].text = "first held";
  entries[0].held = 1;
  entries[1] = entries[0];
  entries[1].id = "second";
  entries[1].text = "second held";
  CHECK(snapshot(sl, "q0", entries, 2) == SL_OK);
  memset(&r, 0, sizeof(r));
  r.item_id = "second";
  for (operation = SL_QUEUE_BEGIN_EDIT; operation <= SL_QUEUE_WITHDRAW;
       ++operation) {
    if (operation != SL_QUEUE_BEGIN_EDIT && operation != SL_QUEUE_APPROVE &&
        operation != SL_QUEUE_WITHDRAW)
      continue;
    r.operation = (sl_queue_operation_t)operation;
    CHECK(sl_queue_backend_request(sl, &r, NULL) == SL_ERROR_CONFLICT &&
          !bridge.calls);
  }
  r.item_id = "first";
  r.operation = SL_QUEUE_APPROVE;
  CHECK(sl_queue_backend_request(sl, &r, &id) == SL_OK);
  memset(&result, 0, sizeof(result));
  result.request_id = id;
  result.item_id = "first";
  result.item_revision = "v2";
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  r.item_id = "second";
  CHECK(sl_queue_backend_request(sl, &r, NULL) == SL_ERROR_CONFLICT);
  entries[0].held = 0;
  entries[0].revision = "v2";
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q0";
  change.revision = "q1";
  change.count = 1;
  change.entries = entries;
  change.total_count = 2;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  r.operation = SL_QUEUE_BEGIN_EDIT;
  CHECK(sl_queue_backend_request(sl, &r, &id) == SL_OK && bridge.calls == 2);
  change.kind = SL_QUEUE_REMOVE;
  change.count = 0;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.item_id = "outside-window";
  CHECK(sl_queue_backend_update(sl, &change) == SL_ERROR_CONFLICT);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.synchronized &&
        !strcmp(info.revision, "q1"));
  sl_destroy(sl);
  close(pipes[0]);
  close(pipes[1]);
  return 0;
}

static int native_watch(sl_t *sl, const sl_watch_event_t *event,
                        void *context) {
  struct bridge *bridge = context;
  sl_queue_result_t result;
  sl_queue_entry_t entry;
  sl_queue_change_t change;
  char byte;
  CHECK(read(event->fd, &byte, 1) == 1);
  if (byte == 'p') {
    CHECK(!strcmp(sl_buffer(sl), "alpha"));
    return sl_submit(sl);
  }
  CHECK(!strcmp(sl_buffer(sl), "new"));
  CHECK(!strcmp(bridge->text, "alpha"));
  memset(&result, 0, sizeof(result));
  result.request_id = bridge->request.request_id;
  if (bridge->stage == 2) {
    result.status = SL_QUEUE_REJECTED;
    result.reason = "deferred rejection";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(!strcmp(sl_buffer(sl), "new"));
    CHECK(write(bridge->master, "\033n\033e", 4) == 4);
    bridge->stage = 3;
  } else {
    memset(&entry, 0, sizeof(entry));
    entry.id = "backend/accepted";
    entry.revision = "v1";
    entry.text = "alpha";
    entry.ready = 1;
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = "q0";
    change.revision = "q1";
    change.entries = &entry;
    change.count = 1;
    change.total_count = 1;
    change.request_id = result.request_id;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    result.item_id = entry.id;
    result.item_revision = entry.revision;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(!strcmp(sl_buffer(sl), "new"));
    CHECK(write(bridge->master, "\033n\004", 3) == 3);
    bridge->stage = 6;
  }
  return SL_OK;
}

static void native_idle(sl_t *sl, void *context) {
  struct bridge *bridge = context;
  char drain[2048];
  while (read(bridge->master, drain, sizeof(drain)) > 0) {
  }
  if (bridge->stage == -3) {
    static const char start[] = "\033[200~alpha";
    if (write(bridge->master, start, sizeof(start) - 1) != sizeof(start) - 1)
      bridge->failed = 1;
    ++bridge->stage;
  } else if (bridge->stage == -2) {
    if (write(bridge->signal[1], "p", 1) != 1)
      bridge->failed = 1;
    ++bridge->stage;
  } else if (bridge->stage == -1) {
    static const char end[] = "suffix\r\033[201~new";
    /* The watch requests submission before this tick's idle callback. */
    if (!bridge->calls)
      return;
    if (bridge->calls != 1 || *sl_buffer(sl) ||
        write(bridge->master, end, sizeof(end) - 1) != sizeof(end) - 1)
      bridge->failed = 1;
    bridge->stage = 1;
  } else if (!bridge->stage) {
    bridge->stage = 1;
    if (write(bridge->master, "  alpha \rnew", 12) != 12)
      bridge->failed = 1;
  } else if (bridge->stage == 1 || bridge->stage == 4) {
    if (strcmp(sl_buffer(sl), "new")) {
      fprintf(stderr, "expected fresh draft, got '%s'\n", sl_buffer(sl));
      bridge->failed = 1;
    }
    ++bridge->stage;
    if (write(bridge->signal[1], "x", 1) != 1)
      bridge->failed = 1;
  } else if (bridge->stage == 3 && !strcmp(sl_buffer(sl), "alpha")) {
    bridge->stage = 4;
    if (write(bridge->master, "\rnew", 4) != 4)
      bridge->failed = 1;
  }
  if (bridge->failed)
    (void)sl_cancel(sl);
}

static int native(int submit_paste) {
  struct bridge bridge;
  sl_prompt_source_t source;
  sl_watch_id_t watch;
  struct winsize size;
  int slave;
  char *delivered;
  memset(&bridge, 0, sizeof(bridge));
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(openpty(&bridge.master, &slave, NULL, NULL, &size) == 0);
  CHECK(fcntl(bridge.master, F_SETFL, O_NONBLOCK) == 0 &&
        pipe(bridge.signal) == 0);
  CHECK(create(&bridge, slave, slave, 4));
  bridge.stage = submit_paste ? -3 : 0;
  CHECK(snapshot(bridge.sl, "q0", NULL, 0) == SL_OK);
  CHECK(sl_watch_add(bridge.sl, bridge.signal[0], SL_WATCH_READ, native_watch,
                     &bridge, &watch) == SL_OK);
  CHECK(sl_set_idle_callback(bridge.sl, native_idle, &bridge) == SL_OK);
  delivered = sl_next_prompt(bridge.sl, "> ", &source);
  CHECK(!delivered && source == SL_PROMPT_SOURCE_NONE && bridge.stage == 6 &&
        !bridge.failed);
  CHECK(sl_last_readline_status(bridge.sl) == SL_READLINE_EOF &&
        bridge.calls == 2);
  CHECK(sl_prompt_queue_count(bridge.sl) == 1);
  sl_destroy(bridge.sl);
  CHECK(bridge.detached == 1);
  close(bridge.master);
  close(slave);
  close(bridge.signal[0]);
  close(bridge.signal[1]);
  return 0;
}

static int edit_watch(sl_t *sl, const sl_watch_event_t *event, void *context) {
  struct bridge *bridge = context;
  sl_queue_entry_t entry;
  sl_queue_change_t change;
  sl_queue_result_t result;
  char byte, previous[24], revision[24], item_revision[24];
  CHECK(read(event->fd, &byte, 1) == 1);
  snprintf(previous, sizeof(previous), "q%d", bridge->version);
  ++bridge->version;
  snprintf(revision, sizeof(revision), "q%d", bridge->version);
  snprintf(item_revision, sizeof(item_revision), "v%d", bridge->version);
  memset(&entry, 0, sizeof(entry));
  entry.id = "remote/edit";
  entry.revision = item_revision;
  entry.text = bridge->stage == 2 ? "original" : "edited";
  entry.mode = SL_PROMPT_QUEUE_MODE_STEER;
  entry.held = bridge->version < 4;
  entry.stopped = bridge->version <= 2 ||
                  (bridge->version == 3 && !bridge->request.enabled);
  if (bridge->request.operation == SL_QUEUE_BEGIN_EDIT) {
    entry.edit_held = 1;
    entry.edit_token = bridge->version == 2 ? "lease-one" : "lease-two";
  }
  memset(&change, 0, sizeof(change));
  change.kind = bridge->request.operation == SL_QUEUE_WITHDRAW
                    ? SL_QUEUE_REMOVE
                    : SL_QUEUE_UPSERT;
  change.previous_revision = previous;
  change.revision = revision;
  change.item_id = entry.id;
  change.entries = &entry;
  change.count = change.total_count = change.kind == SL_QUEUE_REMOVE ? 0 : 1;
  change.request_id = bridge->request.request_id;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  memset(&result, 0, sizeof(result));
  result.request_id = bridge->request.request_id;
  result.item_id = entry.id;
  result.item_revision = entry.revision;
  result.edit_token = entry.edit_token;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  if (bridge->stage == 6) {
    struct winsize size;
    if (bridge->edit_case == EDIT_SUPERSEDED) {
      entry.revision = "v4";
      entry.text = "concurrent replacement";
      change.previous_revision = revision;
      change.revision = "q4";
      change.request_id = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    memset(&size, 0, sizeof(size));
    size.ws_col = 40;
    size.ws_row = 12;
    CHECK(ioctl(bridge->master, TIOCSWINSZ, &size) == 0);
    CHECK(sl_output_stream_write(sl, "Concurrent output.\n", 19) == SL_OK);
    CHECK(!strcmp(sl_buffer(sl), "new"));
  }
  ++bridge->stage;
  return SL_OK;
}

static int replace_discard(sl_t *sl, struct bridge *bridge) {
  sl_queue_entry_t replacement = {0};
  sl_queue_change_t change = {0};
  replacement.id = bridge->id;
  replacement.revision = "v3";
  replacement.text = "replacement";
  replacement.held = 1;
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q2";
  change.revision = "q3";
  change.entries = &replacement;
  change.count = change.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  return SL_OK;
}

static int edit_step(sl_t *sl, struct bridge *bridge) {
  sl_prompt_queue_entry_info_t draft, info;
  int steer = bridge->edit_case == EDIT_STEER ||
              bridge->edit_case == EDIT_BOUND ||
              bridge->edit_case == EDIT_SUPERSEDED;
  int quick_discard = bridge->edit_case >= DISCARD_ACK_FIRST;
  char frame[8192];
  size_t used = 0;
  ssize_t n;
  while (used < sizeof(frame) - 1 &&
         (n = read(bridge->master, frame + used, sizeof(frame) - 1 - used)) > 0)
    used += (size_t)n;
  frame[used] = '\0';
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
  switch (bridge->stage) {
  case 0:
    if (bridge->edit_case == DISCARD_EMPTY_REJECTED)
      CHECK(write(bridge->master, "\033a\033e\025\r", 6) == 6);
    else if (quick_discard)
      CHECK(write(bridge->master, "\033a\033e\033n", 6) == 6);
    else
      CHECK(write(bridge->master, "\033a\033e", 4) == 4);
    bridge->stage = 1;
    break;
  case 1:
  case 11:
    if (bridge->edit_case == DISCARD_HOLD_REFUSED && bridge->calls) {
      /* A failed Alt-E must not reinterpret a queued discard as rejection. */
      CHECK(bridge->calls == 1 &&
            bridge->request.operation == SL_QUEUE_BEGIN_EDIT);
      CHECK(!draft.id && sl_prompt_queue_count(sl) == 1);
      bridge->stage = 18;
      CHECK(write(bridge->master, "\004", 1) == 1);
      break;
    }
    if (bridge->calls != (bridge->stage == 1 ? 1 : 4))
      break;
    CHECK(bridge->request.operation == SL_QUEUE_BEGIN_EDIT && !draft.id &&
          !*sl_buffer(sl));
    /* A quick hold must not insert a pending row or collapse the preview. */
    CHECK(!strstr(frame, "P 1 pending"));
    ++bridge->stage;
    CHECK(write(bridge->signal[1], "x", 1) == 1);
    break;
  case 3:
    CHECK(!strstr(frame, "Alt-A focus"));
    if (quick_discard) {
      if (bridge->calls == 1 && !draft.id)
        break;
      CHECK(bridge->calls == 2 &&
            bridge->request.operation == SL_QUEUE_WITHDRAW);
      CHECK(!strcmp(bridge->revision, "v2") &&
            !strcmp(bridge->token, "lease-one"));
      CHECK(!draft.id && !*sl_buffer(sl));
      CHECK(!strstr(frame, "original") && !strstr(frame, "P 1 pending"));
      /* The ordered mirror still owns the original until REMOVE. */
      CHECK(sl_prompt_queue_count(sl) == 1);
      if (bridge->edit_case == DISCARD_EMPTY_REJECTED) {
        sl_queue_result_t rejected = {0};
        sl_queue_backend_info_t pending;
        rejected.status = SL_QUEUE_REJECTED;
        rejected.request_id = bridge->request.request_id;
        CHECK(sl_queue_backend_result(sl, &rejected) == SL_OK);
        CHECK(sl_prompt_queue_reject(sl, bridge->local_id) == SL_OK);
        CHECK(bridge->calls == 3 &&
              bridge->request.operation == SL_QUEUE_WITHDRAW);
        CHECK(sl_queue_backend_info(sl, &pending) == SL_OK &&
              pending.pending_count == 1);
        bridge->stage = 15;
        CHECK(write(bridge->signal[1], "x", 1) == 1);
        break;
      }
      if (bridge->edit_case == DISCARD_RESOLVED ||
          bridge->edit_case == DISCARD_RESOLVED_REPLACED) {
        sl_queue_result_t unknown = {0};
        unknown.request_id = bridge->request.request_id;
        unknown.status = SL_QUEUE_UNKNOWN;
        CHECK(sl_queue_backend_result(sl, &unknown) == SL_OK);
        bridge->stage = 21;
        break;
      }
      if (bridge->edit_case == DISCARD_REPLACED) {
        CHECK(replace_discard(sl, bridge) == SL_OK);
      } else {
        sl_queue_result_t result = {0};
        result.request_id = bridge->request.request_id;
        result.item_id = bridge->id;
        result.item_revision = "v3";
        result.status = bridge->edit_case == DISCARD_REJECTED
                            ? SL_QUEUE_REJECTED
                            : SL_QUEUE_ACCEPTED;
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      }
      bridge->stage = 20;
      break;
    }
    if (!draft.id)
      break;
    /* The hold was reconciled before this idle tick. Its first paint
     * must already be on the terminal, without waiting for another key. */
    CHECK(strstr(frame, "H editing") && strstr(frame, "original"));
    CHECK(draft.id == bridge->local_id && draft.held && draft.stopped &&
          !strcmp(sl_buffer(sl), "original"));
    CHECK(sl_set_buffer(sl, "  edited \n") == SL_OK);
    if (steer)
      CHECK(write(bridge->master, "\033\r", 2) == 2);
    else
      CHECK(write(bridge->master, "\r", 1) == 1);
    bridge->stage = 4;
    break;
  case 4:
    if (bridge->calls != 2)
      break;
    CHECK(bridge->request.operation == SL_QUEUE_END_EDIT &&
          !strcmp(bridge->text, "edited"));
    CHECK(!strcmp(bridge->id, "remote/edit") &&
          !strcmp(bridge->revision, "v2"));
    CHECK(!strcmp(bridge->token, "lease-one") &&
          bridge->request.mode == SL_PROMPT_QUEUE_MODE_STEER &&
          bridge->request.enabled == steer);
    CHECK(!draft.id && !*sl_buffer(sl));
    CHECK(write(bridge->master, "new", 3) == 3);
    bridge->stage = 5;
    break;
  case 5:
    if (strcmp(sl_buffer(sl), "new"))
      break;
    bridge->stage = 6;
    CHECK(write(bridge->signal[1], "x", 1) == 1);
    break;
  case 7:
    CHECK(sl_prompt_queue_info(sl, 0, &info) == SL_OK &&
          info.id == bridge->local_id && info.held);
    if (steer && bridge->calls == 2) {
      sl_queue_backend_info_t backend;
      CHECK(sl_queue_backend_info(sl, &backend) == SL_OK);
      if (backend.pending_count)
        break;
    }
    if (bridge->edit_case == EDIT_SUPERSEDED) {
      sl_queue_entry_t entry;
      CHECK(bridge->calls == 2 && !strcmp(sl_buffer(sl), "new"));
      CHECK(sl_queue_backend_entry(sl, 0, &entry) == SL_OK &&
            !strcmp(entry.text, "concurrent replacement"));
      CHECK(strstr(sl_last_error(sl), "changed before it could be approved"));
      bridge->stage = 18;
      CHECK(write(bridge->master, "\033n\004", 3) == 3);
      break;
    }
    if (steer) {
      CHECK(bridge->calls == 3 && !strcmp(sl_buffer(sl), "new"));
      CHECK(sl_set_buffer(sl, "") == SL_OK);
    } else {
      CHECK(bridge->calls == 2);
      CHECK(write(bridge->master, "\033n\033a\033y", 6) == 6);
    }
    bridge->stage = 8;
    break;
  case 8:
    if (bridge->calls != 3)
      break;
    CHECK(bridge->request.operation == SL_QUEUE_APPROVE &&
          !strcmp(bridge->revision, "v3") &&
          !strcmp(bridge->id, "remote/edit"));
    CHECK(sl_prompt_queue_info(sl, 0, &info) == SL_OK && info.held);
    bridge->stage = 9;
    CHECK(write(bridge->signal[1], "x", 1) == 1);
    break;
  case 10:
    CHECK(sl_prompt_queue_info(sl, 0, &info) == SL_OK && !info.held &&
          !info.eligible);
    CHECK(write(bridge->master, "\033e", 2) == 2);
    bridge->stage = 11;
    break;
  case 13:
    if (!draft.id)
      break;
    CHECK(strstr(frame, "S editing") && strstr(frame, "edited"));
    CHECK(draft.id == bridge->local_id && !strcmp(sl_buffer(sl), "edited"));
    if (steer) {
      CHECK(sl_history_add(sl, "search candidate") == SL_OK);
      CHECK(write(bridge->master, "\022", 1) == 1);
      bridge->stage = 19;
      break;
    }
    CHECK(write(bridge->master, "\033n", 2) == 2);
    bridge->stage = 14;
    break;
  case 14:
    if (bridge->calls != 5)
      break;
    CHECK(bridge->request.operation == SL_QUEUE_WITHDRAW && !draft.id &&
          !*sl_buffer(sl));
    CHECK(!strstr(frame, "edited") && !strstr(frame, "P 1 pending"));
    bridge->stage = 15;
    CHECK(write(bridge->signal[1], "x", 1) == 1);
    break;
  case 16:
    CHECK(sl_prompt_queue_count(sl) == 0);
    if (steer || quick_discard) {
      CHECK(!*sl_buffer(sl) && !sl_history_search_active(sl));
      CHECK(write(bridge->master, "\007\004", 2) == 2);
      bridge->stage = 18;
      break;
    }
    CHECK(write(bridge->master, "\037", 1) == 1);
    bridge->stage = 17;
    break;
  case 17:
    if (strcmp(sl_buffer(sl), "edited"))
      break;
    CHECK(!draft.id && sl_prompt_queue_count(sl) == 0);
    CHECK(write(bridge->master, "\033n\004", 3) == 3);
    bridge->stage = 18;
    break;
  case 21: {
    sl_queue_result_t accepted = {0};
    CHECK(strstr(frame, "original"));
    if (bridge->edit_case == DISCARD_RESOLVED_REPLACED)
      CHECK(replace_discard(sl, bridge) == SL_OK);
    accepted.request_id = bridge->request.request_id;
    accepted.item_id = bridge->id;
    accepted.item_revision = "v3";
    CHECK(sl_queue_backend_result(sl, &accepted) == SL_OK);
    /* Inspect a fresh frame, not just the incremental removal of the notice. */
    CHECK(write(bridge->master, "\014", 1) == 1);
    bridge->stage = 20;
    break;
  }
  case 20:
    if (bridge->edit_case == DISCARD_ACK_FIRST ||
        bridge->edit_case == DISCARD_RESOLVED) {
      CHECK(!strstr(frame, "original"));
      bridge->stage = 15;
      CHECK(write(bridge->signal[1], "x", 1) == 1);
    } else {
      CHECK(strstr(frame, bridge->edit_case == DISCARD_REJECTED
                              ? "original"
                              : "replacement"));
      bridge->stage = 18;
      CHECK(write(bridge->master, "\004", 1) == 1);
    }
    break;
  case 19:
    if (!sl_history_search_active(sl))
      break;
    CHECK(sl_prompt_queue_reject(sl, draft.id) == SL_OK);
    CHECK(!sl_history_search_active(sl) && !*sl_buffer(sl));
    bridge->stage = 14;
    break;
  default:
    break;
  }
  return 0;
}
static void edit_idle(sl_t *sl, void *context) {
  struct bridge *bridge = context;
  if (edit_step(sl, bridge)) {
    bridge->failed = 1;
    (void)sl_cancel(sl);
  }
}
static int submit_alt_enter(sl_t *sl, sl_key_t key, void *context,
                            sl_key_action_t *action) {
  (void)sl;
  (void)key;
  (void)context;
  *action = SL_KEY_ACTION_SUBMIT;
  return SL_OK;
}
enum keyboard_target {
  FOCUSED_PENDING,
  FOCUSED_REJECTED,
  RECOVER_FULL,
  UNFOCUS_RECOVER_FULL,
  EDIT_VISIBLE,
  PROMOTE_VISIBLE,
  EDIT_WITHDRAWN_ONLY,
  PROMOTE_WITHDRAWN_ONLY
};

struct target_input {
  struct bridge bridge;
  const char *keys;
  int recover;
  sl_queue_request_id_t pending_offer;
};

static void target_idle(sl_t *sl, void *context) {
  struct target_input *input = context;
  int stage = input->bridge.stage++;
  if (stage == 1 && input->pending_offer) {
    sl_queue_result_t result = {0};
    result.request_id = input->pending_offer;
    result.item_id = "offered";
    result.item_revision = "v1";
    if (sl_queue_backend_result(sl, &result) == SL_OK)
      return;
    input->bridge.failed = 1;
  }
  if (stage == 1 && input->recover) {
    sl_queue_backend_info_t info;
    if (strcmp(sl_buffer(sl), "Different draft") || input->bridge.calls != 1 ||
        sl_queue_backend_info(sl, &info) != SL_OK || info.pending_count)
      input->bridge.failed = 1;
    /* Clear the recovered draft, then acquire the original approval. */
    input->keys = "\025\033a\033e";
  }
  if (!stage || (stage == 1 && input->recover)) {
    size_t len = strlen(input->keys);
    if (write(input->bridge.master, input->keys, len) == (ssize_t)len)
      return;
    input->bridge.failed = 1;
  }
  (void)sl_suspend(sl);
}

static int keyboard_target(enum keyboard_target scenario) {
  struct target_input input = {0};
  struct bridge *bridge = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entries[2] = {0};
  sl_queue_request_t request = {0};
  sl_queue_result_t result = {0};
  int held = scenario <= UNFOCUS_RECOVER_FULL;
  int promote =
      scenario == PROMOTE_VISIBLE || scenario == PROMOTE_WITHDRAWN_ONLY;
  int empty =
      scenario == EDIT_WITHDRAWN_ONLY || scenario == PROMOTE_WITHDRAWN_ONLY;
  int slave, ok;
  sl_t *sl;
  CHECK(!openpty(&bridge->master, &slave, NULL, NULL, &size));
  input.recover = scenario == RECOVER_FULL || scenario == UNFOCUS_RECOVER_FULL;
  sl = create(bridge, slave, slave, input.recover || empty ? 1 : 4);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  entries[0].id = "visible";
  entries[0].revision = "v1";
  entries[0].text = "Review this";
  entries[0].held = held;
  entries[1].id = "newer";
  entries[1].revision = "v2";
  entries[1].text = "Unrelated";
  CHECK(snapshot(sl, "q1", entries + empty, empty ? 1 : 2) == SL_OK);
  if (held) {
    request.operation = SL_QUEUE_OFFER;
    request.text = "Different draft";
    result.status = SL_QUEUE_REJECTED;
  } else {
    request.operation = SL_QUEUE_WITHDRAW;
    request.item_id = result.item_id = entries[1].id;
    result.item_revision = "v3";
    result.status = SL_QUEUE_ACCEPTED;
  }
  CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  if (empty)
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_ERROR_NOT_READY);
  if (scenario != FOCUSED_PENDING)
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  if (!held) {
    /* A duplicate must not take ownership of the confirmed withdrawal.
     * The keyboard checks below must still skip this revision. */
    sl_queue_request_id_t duplicate = result.request_id;
    request.item_revision = promote ? entries[1].revision : NULL;
    CHECK(sl_queue_backend_request(sl, &request, &duplicate) ==
          SL_ERROR_NOT_READY);
    CHECK(!duplicate && bridge->calls == 1);
  }
  input.keys = scenario == RECOVER_FULL           ? "\033e"
               : scenario == UNFOCUS_RECOVER_FULL ? "\033a\033a\033e"
               : held                             ? "\033a\033e"
               : promote                          ? "\033\r"
                                                  : "\033e";
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !bridge->failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  ok = bridge->calls == (empty ? 1 : 2) && !*sl_buffer(sl) &&
       (empty ||
        (bridge->request.operation ==
             (promote ? SL_QUEUE_SET_INTENT : SL_QUEUE_BEGIN_EDIT) &&
         !strcmp(bridge->id, "visible") && !strcmp(bridge->revision, "v1")));
  if (empty) {
    sl_queue_change_t change = {0};
    sl_queue_request_t offer = {0};
    /* A different mutation can fill the slot before REMOVE arrives. */
    offer.operation = SL_QUEUE_OFFER;
    offer.text = "new draft";
    CHECK(sl_queue_backend_request(sl, &offer, &result.request_id) == SL_OK);
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_ERROR_NOT_READY);
    result.item_id = "new";
    result.item_revision = "new1";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    /* The same identity with a new revision is eligible again. */
    entries[1].revision = "replacement";
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = "q1";
    change.revision = "q2";
    change.entries = entries + 1;
    change.count = change.total_count = 1;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    request.item_revision = NULL;
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK &&
          !strcmp(bridge->revision, "replacement"));
    result.request_id = bridge->request.request_id;
    result.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    /* A rejected request for another revision must not erase the
     * confirmed withdrawal that is still ahead of the mirror. */
    request.item_revision = "future";
    CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
    result.status = SL_QUEUE_ACCEPTED;
    result.item_id = request.item_id;
    result.item_revision = "removed";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_ERROR_NOT_READY);
    request.item_revision = "stale";
    CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
    result.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    entries[1].revision = "future";
    change.previous_revision = "q2";
    change.revision = "q3";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    request.item_revision = NULL;
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_ERROR_NOT_READY);
  }
  sl_destroy(sl);
  close(bridge->master);
  close(slave);
  CHECK(ok);
  return 0;
}

static int withdrawn_offer(const char *keys, int tagged) {
  struct target_input input = {0};
  struct bridge *bridge = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_queue_request_t request = {0};
  sl_queue_result_t result = {0};
  sl_queue_change_t change = {0};
  sl_queue_backend_info_t info;
  int slave;
  sl_t *sl;
  CHECK(!openpty(&bridge->master, &slave, NULL, NULL, &size));
  sl = create(bridge, slave, slave, 2);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  entry.id = "older";
  entry.revision = "original";
  entry.text = "still visible";
  CHECK(snapshot(sl, "q0", &entry, 1) == SL_OK);
  request.operation = SL_QUEUE_OFFER;
  request.text = "offered text";
  CHECK(sl_queue_backend_request(sl, &request, &input.pending_offer) == SL_OK);
  /* The subscription publishes the offer before its acknowledgement.
   * A withdrawal is accepted before the keyboard action resolves. */
  entry.id = "offered";
  entry.revision = "v1";
  entry.text = request.text;
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q0";
  change.revision = "q1";
  change.entries = &entry;
  change.index = 1;
  change.count = 1;
  change.total_count = 2;
  change.request_id = tagged ? input.pending_offer : 0;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  request.operation = SL_QUEUE_WITHDRAW;
  request.text = NULL;
  request.item_id = result.item_id = entry.id;
  result.item_revision = entry.revision;
  CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  input.keys = keys;
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !bridge->failed && bridge->stage == 3);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK);
  if (tagged) {
    /* A tagged update identifies the hidden offer before keypress. */
    CHECK(bridge->calls == 3 && !strcmp(bridge->id, "older"));
    CHECK(bridge->request.operation ==
          (keys[1] == 'e' ? SL_QUEUE_BEGIN_EDIT : SL_QUEUE_SET_INTENT));
  } else {
    /* Only the result can identify this target. Do not retarget it. */
    CHECK(bridge->calls == 2 && !info.pending_count && !*sl_buffer(sl));
  }
  sl_destroy(sl);
  close(bridge->master);
  close(slave);
  return 0;
}

enum edit_start { EDIT_QUEUED, EDIT_INLINE, EDIT_FOCUSED };

static int read_edit_shortcut(struct target_input *input, int slave,
                              enum edit_start start, size_t limit) {
  struct bridge *b = &input->bridge;
  sl_queue_entry_t entry = {0};
  sl_t *sl = create(b, slave, slave, limit);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  entry.id = "item";
  entry.revision = "v1";
  entry.text = "original";
  entry.held = start != EDIT_QUEUED;
  CHECK(snapshot(sl, "q1", &entry, 1) == SL_OK);
  if (!input->keys)
    input->keys = start == EDIT_FOCUSED ? "\033a\033e" : "\033e";
  CHECK(sl_set_idle_callback(sl, target_idle, input) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !b->failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  return 0;
}

static int edit_without_abort(enum edit_start start) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_request_t request = {0};
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  b->unsupported = 1UL << SL_QUEUE_ABORT_EDIT;
  if (start == EDIT_FOCUSED)
    input.keys = "\033a\033e\033[200~addendum\033[201~\r";
  else
    input.keys = "\033eaddendum\r";
  CHECK(!read_edit_shortcut(&input, slave, start, 1));
  sl = b->sl;
  CHECK(!b->calls && !*sl_buffer(sl));
  /* The slot remains available to a host managing its own edit lifecycle. */
  request.operation = SL_QUEUE_BEGIN_EDIT;
  request.item_id = "item";
  CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK &&
        b->calls == 1 && b->request.operation == SL_QUEUE_BEGIN_EDIT);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int superseded_hold(int ack_first, int replaced) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_queue_result_t ack = {0};
  sl_queue_change_t change = {0};
  sl_queue_backend_info_t info;
  sl_prompt_queue_entry_info_t draft;
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 1);
  entry.id = "item";
  entry.revision = "v1";
  entry.text = "original";
  entry.held = 1;
  CHECK(sl && snapshot(sl, "q1", &entry, 1) == SL_OK);
  input.keys = "\033e";
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !b->failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(b->calls == 1 && b->request.operation == SL_QUEUE_BEGIN_EDIT);
  ack.request_id = b->request.request_id;
  ack.item_id = entry.id;
  ack.item_revision = "v2";
  ack.edit_token = "owned";
  if (ack_first)
    CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
  /* Both untagged updates arrive before the next editor pump. */
  entry.edit_held = 1;
  entry.edit_token = ack.edit_token;
  entry.revision = ack.item_revision;
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.entries = &entry;
  change.count = change.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  change.previous_revision = "q2";
  change.revision = "q3";
  entry.revision = "v3";
  entry.held = 0;
  if (replaced)
    entry.edit_token = "other";
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  if (!ack_first)
    CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !b->failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK && !draft.id &&
        !*sl_buffer(sl));
  CHECK(!b->stops && b->aborts == !replaced && b->calls == 1 + !replaced);
  if (!replaced) {
    sl_queue_result_t released = {0};
    CHECK(b->request.operation == SL_QUEUE_ABORT_EDIT &&
          !strcmp(b->id, "item") && !strcmp(b->revision, "v3") &&
          !strcmp(b->token, "owned"));
    released.request_id = b->abort_id;
    released.item_id = entry.id;
    released.item_revision = "v4";
    CHECK(sl_queue_backend_result(sl, &released) == SL_OK);
  }
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int record_form(void *context, const sl_form_result_t *result) {
  int *answers = context;
  (void)result;
  ++*answers;
  return SL_OK;
}

/* target_idle writes the burst after a quiet poll, then suspends the editor. */
static int read_target_burst(struct target_input *input, const char *keys) {
  sl_t *sl = input->bridge.sl;
  input->bridge.stage = 0;
  input->keys = keys;
  CHECK(!sl_readline(sl, "> ") && !input->bridge.failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  return 0;
}

static int cycle_while_acquiring(enum edit_start start, int wrap) {
  static const sl_form_request_t forms[] = {
      {"first", "Service", "First?", NULL, 0, NULL, 0},
      {"second", "Service", "Second?", NULL, 0, NULL, 0}};
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_form_t *first, *second;
  sl_t *sl;
  int slave, answers[2] = {0};
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, start, 1));
  sl = b->sl;
  CHECK(b->calls == 1 && b->request.operation == SL_QUEUE_BEGIN_EDIT);
  CHECK(sl_form_open(sl, forms, record_form, NULL, answers, &first) == SL_OK);
  CHECK(sl_form_open(sl, forms + 1, record_form, NULL, answers + 1, &second) ==
        SL_OK);
  /* A pending Alt-E owns chat input. From the last form Alt-A must wrap
   * to the first, so x always acts on the form the operator sees. */
  CHECK(sl_form_focus(wrap ? second : first) == SL_OK);
  CHECK(!read_target_burst(&input, "\033ax"));
  CHECK(answers[0] == wrap && answers[1] == !wrap && b->calls == 1);
  sl_form_close(first);
  sl_form_close(second);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int returning_offer(int edit, int restore) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  const char *ids[] = {"older", "newer"};
  const char *revs[] = {"q0", "q1", "q2"};
  sl_queue_request_id_t offers[2];
  sl_queue_request_t request = {0};
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_result_t result = {0};
  sl_t *sl;
  int slave, i;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 2);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  CHECK(snapshot(sl, revs[0], NULL, 0) == SL_OK);
  request.operation = SL_QUEUE_OFFER;
  request.text = entry.text = "same text";
  entry.revision = "v1";
  change.kind = SL_QUEUE_UPSERT;
  change.entries = &entry;
  change.count = 1;
  for (i = 0; i < 2; ++i) {
    CHECK(sl_queue_backend_request(sl, &request, &offers[i]) == SL_OK);
    entry.id = ids[i];
    change.request_id = offers[i];
    change.previous_revision = revs[i];
    change.revision = revs[i + 1];
    change.index = i;
    change.total_count = i + 1;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  }
  /* Evict the newest row without withdrawing it. Its untagged return
   * gets a new mirror-local ID before either offer is acknowledged. */
  change.request_id = 0;
  change.kind = SL_QUEUE_REMOVE;
  change.previous_revision = "q2";
  change.revision = "q3";
  change.item_id = ids[1];
  change.entries = NULL;
  change.count = 0;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  if (restore) {
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = "q3";
    change.revision = "q4";
    change.item_id = NULL;
    change.entries = &entry;
    change.count = 1;
    entry.revision = "v2";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  }
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(!read_target_burst(&input, edit ? "\033e" : "\033\r"));
  CHECK(b->calls == 2);
  for (i = 0; i < 2; ++i) {
    result.request_id = offers[i];
    result.item_id = ids[i];
    result.item_revision = "v1";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  }
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(b->calls == 3 && !strcmp(b->id, ids[restore]) &&
        !strcmp(b->revision, restore ? "v2" : "v1") &&
        b->request.operation ==
            (edit ? SL_QUEUE_BEGIN_EDIT : SL_QUEUE_SET_INTENT));
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int keyboard_targets(void) {
  int i, failed = 0;
  for (i = 0; i <= 1; ++i) {
    failed += withdrawn_offer("\033e", i);
    failed += withdrawn_offer("\033\r", i);
  }
  failed += withdrawn_offer("\033eaddendum\r", 0);
  failed += withdrawn_offer("\033e\033[200~addendum\033[201~\r", 0);
  for (i = FOCUSED_PENDING; i <= PROMOTE_WITHDRAWN_ONLY; ++i)
    failed += keyboard_target(i);
  return failed;
}

static int native_edit(enum edit_case scenario) {
  struct bridge bridge;
  sl_queue_entry_t entry;
  sl_prompt_queue_entry_info_t info;
  sl_prompt_source_t source;
  sl_watch_id_t watch;
  struct winsize size;
  int slave;
  memset(&bridge, 0, sizeof(bridge));
  bridge.version = 1;
  bridge.edit_case = scenario;
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(openpty(&bridge.master, &slave, NULL, NULL, &size) == 0);
  CHECK(fcntl(bridge.master, F_SETFL, O_NONBLOCK) == 0 &&
        pipe(bridge.signal) == 0);
  CHECK(create(&bridge, slave, slave, 8));
  memset(&entry, 0, sizeof(entry));
  entry.id = "remote/edit";
  entry.revision = "v1";
  entry.text = "original";
  entry.mode = SL_PROMPT_QUEUE_MODE_STEER;
  entry.held = 1;
  entry.stopped = 1;
  CHECK(sl_set_prompt_queue_profile(
            bridge.sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  if (scenario == EDIT_BOUND)
    CHECK(sl_bind_key(bridge.sl, SL_KEY_ALT_ENTER, submit_alt_enter, NULL) ==
          SL_OK);
  CHECK(snapshot(bridge.sl, "q1", &entry, 1) == SL_OK);
  CHECK(sl_prompt_queue_info(bridge.sl, 0, &info) == SL_OK);
  bridge.local_id = info.id;
  CHECK(sl_watch_add(bridge.sl, bridge.signal[0], SL_WATCH_READ, edit_watch,
                     &bridge, &watch) == SL_OK);
  CHECK(sl_set_idle_callback(bridge.sl, edit_idle, &bridge) == SL_OK);
  CHECK(sl_output_stream_begin(bridge.sl) == SL_OK);
  CHECK(sl_next_prompt(bridge.sl, "> ", &source) == NULL);
  CHECK(source == SL_PROMPT_SOURCE_NONE && bridge.stage == 18 &&
        !bridge.failed &&
        bridge.calls == (scenario == DISCARD_EMPTY_REJECTED ? 3
                         : scenario == DISCARD_HOLD_REFUSED ? 1
                         : scenario >= EDIT_SUPERSEDED      ? 2
                                                            : 5));
  CHECK(sl_output_stream_end(bridge.sl) == SL_OK);
  sl_destroy(bridge.sl);
  close(bridge.master);
  close(slave);
  close(bridge.signal[0]);
  close(bridge.signal[1]);
  return 0;
}

enum {
  REVIEW_CLEAR = 2,
  REVIEW_RACE,
  REVIEW_RETURN,
  REVIEW_TAIL_CHANGE,
  REVIEW_RELEASE,
  REVIEW_REVISED,
  REVIEW_INTERRUPTED,
  REVIEW_REMOVE,
  REVIEW_WATCH_REMOVE,
  REVIEW_NEXT,
  REVIEW_EDIT_REMOVED,
  REVIEW_EDIT_CHANGED,
  OFFER_EDIT_REMOVED,
  OFFER_EDIT_CHANGED,
  OFFER_EDIT_SAME,
  REVIEW_LATE,
  REVIEW_LATE_CLEAR,
  INLINE_ESCAPE,
  FOCUSED_ESCAPE,
  INLINE_BOUND_EDIT,
  INLINE_BOUND_EDIT_ONLY,
  MODAL_EDIT,
  MODAL_EDIT_CHANGED,
  REVIEW_LIVE_NEXT,
  REVIEW_LIVE_LATE,
  CYCLE_NEXT,
  CYCLE_CHANGED,
  CYCLE_LATE,
  CYCLE_FORM_ARRIVAL,
  DRAFT_FORM_ARRIVAL,
  INLINE_FORM_ARRIVAL,
  INLINE_NEXT,
  INLINE_LATE
};

struct deferred_review {
  struct bridge bridge;
  const char *keys;
  sl_form_t *form;
  sl_form_t *arrival;
  int responses;
  int focus_deferred;
  int typed_after_escape;
  int draft_bindings;
  int modal;
};

static int review_draft_key(sl_t *sl, sl_key_t key, void *context,
                            sl_key_action_t *action) {
  struct deferred_review *review = context;
  (void)sl;
  ++review->draft_bindings;
  *action = key == 'x' && !review->typed_after_escape ? SL_KEY_ACTION_SUBMIT
                                                      : SL_KEY_ACTION_PASS;
  return SL_OK;
}

static int review_response(void *context, const sl_form_result_t *result) {
  struct deferred_review *review = context;
  CHECK(!strcmp(result->id, "confirm"));
  if (!strncmp(review->keys, "\033a\033a", 4))
    CHECK(result->count == 1 && !strcmp(result->values[0].text, "original"));
  ++review->responses;
  return SL_OK;
}

static int grant_review_edit(sl_t *sl, struct bridge *bridge, size_t total) {
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_result_t result = {0};
  entry.id = bridge->id;
  entry.revision = "v2";
  entry.text = "Original";
  entry.held = entry.edit_held = 1;
  entry.edit_token = "lease";
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.entries = &entry;
  change.count = 1;
  change.total_count = total;
  change.request_id = result.request_id = bridge->request.request_id;
  result.item_id = entry.id;
  result.item_revision = entry.revision;
  result.edit_token = entry.edit_token;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  return SL_OK;
}

static int withdraw_paste_while_acquiring(enum edit_start start, int accept) {
  static const sl_form_field_t field = {
      "answer", "Branch", SL_FORM_TEXT, 1, NULL, NULL, 0};
  static const sl_form_action_t action = {"answer", "Reply", SL_FORM_ANSWER};
  static const sl_form_request_t question = {
      "question", "Service", "Which branch?", &field, 1, &action, 1};
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_prompt_queue_entry_info_t draft;
  sl_form_t *form;
  sl_t *sl;
  int slave, answers = 0;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, start, 1));
  sl = b->sl;
  CHECK(b->calls == 1 && b->request.operation == SL_QUEUE_BEGIN_EDIT);
  CHECK(sl_form_open(sl, &question, record_form, NULL, &answers, &form) ==
        SL_OK);
  CHECK(sl_form_focus(form) == SL_OK);
  CHECK(!read_target_burst(&input, "\033[200~prefix"));
  sl_form_close(form);
  /* The withdrawal drain expires before the rest of the paste arrives.
   * Its terminator must finish the paste even while BEGIN_EDIT is pending. */
  CHECK(!read_target_burst(&input, accept ? "tail\rx\033[201~Y" : "\033[201~"));
  if (accept) {
    CHECK(!grant_review_edit(sl, b, 1));
  } else {
    sl_queue_result_t result = {0};
    result.request_id = b->request.request_id;
    result.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  }
  CHECK(!read_target_burst(&input, "Z"));
  CHECK(!answers && b->calls == 1);
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK &&
        !!draft.id == accept);
  /* Y immediately followed the delimiter, Z followed the hold result. */
  CHECK(!strcmp(sl_buffer(sl), accept ? "OriginalYZ" : "Z"));
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

/* Exercise typeahead on both sides of a watch waking the terminal read.
 * Alt-A cycles through the form to reach the modal queue with an empty draft.
 */
static int transition_watch(sl_t *sl, const sl_watch_event_t *event,
                            void *context) {
  struct deferred_review *review = context;
  struct bridge *bridge = &review->bridge;
  char byte;
  CHECK(read(event->fd, &byte, 1) == 1);
  if (!review->modal) {
    sl_form_close(review->form);
    review->form = NULL;
    CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
          (ssize_t)strlen(review->keys));
    return sl_suspend(sl);
  }
  CHECK(bridge->calls == 1 && bridge->request.operation == SL_QUEUE_BEGIN_EDIT);
  CHECK(grant_review_edit(sl, bridge, 1) == SL_OK);
  CHECK(write(bridge->master, "x", 1) == 1);
  return SL_OK;
}

static int transition_step(sl_t *sl, struct deferred_review *review) {
  struct bridge *bridge = &review->bridge;
  switch (bridge->stage) {
  case 0:
    if (!review->modal) {
      CHECK(sl_set_buffer(sl, "draft") == SL_OK);
      CHECK(sl_set_cursor(sl, 3) == SL_OK);
      CHECK(write(bridge->master, "\033a", 2) == 2);
    } else {
      CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
            (ssize_t)strlen(review->keys));
    }
    bridge->stage = 1;
    break;
  case 1:
    CHECK(write(bridge->signal[1], "w", 1) == 1);
    bridge->stage = 2;
    break;
  case 2:
    if (!review->modal)
      break; /* The watch requested suspension. */
    CHECK(bridge->calls == 1 && !review->responses);
    {
      sl_prompt_queue_entry_info_t draft;
      CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
      if (!draft.id)
        break;
      CHECK(draft.held && !strcmp(sl_buffer(sl), "OriginalZx"));
    }
    bridge->stage = 5;
    return sl_suspend(sl);
  case 3:
    CHECK(!bridge->calls && !strcmp(sl_buffer(sl), "draft") &&
          sl_cursor(sl) == 3);
    CHECK(write(bridge->master, "!", 1) == 1);
    bridge->stage = 4;
    break;
  case 4:
    CHECK(!bridge->calls && !strcmp(sl_buffer(sl), "dra!ft"));
    bridge->stage = 5;
    return sl_suspend(sl);
  default:
    CHECK(0);
  }
  return SL_OK;
}

static void transition_idle(sl_t *sl, void *context) {
  struct deferred_review *review = context;
  if (transition_step(sl, review)) {
    review->bridge.failed = 1;
    (void)sl_suspend(sl);
  }
}

static int dialog_transition(int edit, const char *keys) {
  static const sl_form_request_t form = {
      "confirm", "Service", "Confirm operation?", NULL, 0, NULL, 0};
  struct deferred_review review = {0};
  struct bridge *bridge = &review.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t held = {0};
  sl_watch_id_t watch;
  sl_t *sl;
  int slave;
  review.keys = keys;
  review.modal = edit;
  CHECK(openpty(&bridge->master, &slave, NULL, NULL, &size) == 0);
  CHECK(pipe(bridge->signal) == 0);
  sl = create(bridge, slave, slave, 2);
  CHECK(sl);
  held.id = "held";
  held.revision = "v1";
  held.text = "Original";
  held.held = 1;
  CHECK(snapshot(sl, "q1", &held, edit) == SL_OK);
  CHECK(sl_form_open(sl, &form, review_response, NULL, &review, &review.form) ==
        SL_OK);
  CHECK(sl_watch_add(sl, bridge->signal[0], SL_WATCH_READ, transition_watch,
                     &review, &watch) == SL_OK);
  CHECK(sl_set_idle_callback(sl, transition_idle, &review) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  if (!edit) {
    CHECK(bridge->stage == 2 && !review.form);
    bridge->stage = 3;
    CHECK(!sl_readline(sl, "> ") &&
          sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  }
  CHECK(!bridge->failed && bridge->stage == 5 && !review.responses);
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_form_close(review.form);
  sl_destroy(sl);
  close(bridge->signal[0]);
  close(bridge->signal[1]);
  close(bridge->master);
  close(slave);
  return 0;
}

static int deferred_review_step(sl_t *sl, struct deferred_review *review) {
  static const sl_form_request_t form = {
      "confirm", "Service", "Confirm operation?", NULL, 0, NULL, 0};
  static const sl_form_field_t field = {
      "answer", "Branch", SL_FORM_TEXT, 1, "original", NULL, 0};
  static const sl_form_action_t action = {"answer", "Reply", SL_FORM_ANSWER};
  static const sl_form_request_t question = {
      "confirm", "Service", "Which branch?", &field, 1, &action, 1};
  struct bridge *bridge = &review->bridge;
  int split_paste = strstr(review->keys, "\033[200~") != NULL;
  int cycle = !strncmp(review->keys, "\033a\033a", 4);
  int replaced = cycle && review->keys[4] == 'z';
  int late = cycle && !replaced && review->keys[4] != 'x';
  int focus_form = cycle || split_paste || !strcmp(review->keys, "\033a");
  int paired = strlen(review->keys) == 4;
  const char *answer = review->keys + (paired ? 2 : 0);
  switch (bridge->stage++) {
  case 0:
    if (focus_form)
      CHECK(sl_set_buffer(sl, "draft") == SL_OK);
    else if (!paired)
      CHECK(write(bridge->master, "\033a", 2) == 2);
    break;
  case 1: {
    sl_queue_request_t request = {0};
    request.operation = SL_QUEUE_SET_INTENT;
    request.item_id = "other";
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
    CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
          (ssize_t)strlen(review->keys));
    break;
  }
  case 2:
    if (cycle) {
      /* Announce a passive question either between the two Alt-A keys or
       * after both have been queued. The third key must reach neither draft. */
      if (replaced && review->focus_deferred) {
        /* Withdraw the second Alt-A's destination and reuse its public ID
         * before replay. Neither the shortcut nor z belongs to the new form. */
        sl_form_close(review->form);
        review->form = NULL;
      }
      if (replaced || review->focus_deferred == late)
        CHECK(sl_form_open(sl, &question, review_response, NULL, review,
                           &review->form) == SL_OK);
      if (!review->focus_deferred++)
        --bridge->stage;
      break;
    }
    /* Each deferred key reaches the idle callback. Wait for the answer
     * or the paste opener, then acknowledge after the first pasted byte. */
    if ((paired || split_paste) && !review->focus_deferred) {
      review->focus_deferred = 1;
      --bridge->stage;
      break;
    }
    if (focus_form) {
      CHECK(sl_form_open(sl, &form, review_response, NULL, review,
                         &review->form) == SL_OK);
      CHECK(sl_form_focus(review->form) == SL_OK);
    } else {
      sl_queue_change_t change = {0};
      sl_queue_entry_t entry = {0};
      entry.id = "held";
      entry.revision = "v2";
      entry.text = "Replacement";
      entry.held = 1;
      change.kind = SL_QUEUE_UPSERT;
      change.previous_revision = "q1";
      change.revision = "q2";
      change.entries = &entry;
      change.count = 1;
      change.total_count = 2;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    break;
  case 3: {
    sl_queue_result_t result = {0};
    result.request_id = bridge->request.request_id;
    result.item_id = "other";
    result.item_revision = "other2";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    if (split_paste) {
      CHECK(!strcmp(sl_buffer(sl), "draft"));
      CHECK(write(bridge->master, "x\033[201~", 7) == 7);
    }
    break;
  }
  case 4:
    CHECK(bridge->calls == 1 && review->responses == 0);
    break;
  case 5:
    if (cycle)
      CHECK(write(bridge->master, "\r", 1) == 1);
    else if (focus_form)
      CHECK(write(bridge->master, "x", 1) == 1);
    else
      CHECK(write(bridge->master, answer, 2) == 2);
    break;
  case 6:
    if ((replaced || late) && review->focus_deferred == 2) {
      /* A form that arrived after both shortcuts also needs a fresh Alt-A. */
      CHECK(!review->responses && bridge->calls == 1);
      ++review->focus_deferred;
      CHECK(write(bridge->master, "\033a\r", 3) == 3);
      --bridge->stage;
      break;
    }
    if (paired && !focus_form && review->focus_deferred == 1) {
      /* Even a fresh answer cannot act until a new Alt-A explicitly
       * focuses the replacement that arrived while the opener waited. */
      CHECK(bridge->calls == 1);
      CHECK(write(bridge->master, review->keys, 4) == 4);
      ++review->focus_deferred;
      --bridge->stage;
      break;
    }
    if (focus_form) {
      const char *expected =
          split_paste && review->keys[1] == 'y' ? "draftpx" : "draft";
      CHECK(bridge->calls == 1 && review->responses == 1);
      CHECK(!strcmp(sl_buffer(sl), expected));
      CHECK(sl_cursor(sl) == strlen(expected));
    } else {
      CHECK(bridge->calls == 2 && !strcmp(bridge->revision, "v2"));
      CHECK(bridge->request.operation ==
            (answer[1] == 'y' ? SL_QUEUE_APPROVE : SL_QUEUE_WITHDRAW));
    }
    CHECK(sl_suspend(sl) == SL_OK);
    break;
  default:
    CHECK(0);
  }
  return 0;
}

static int start_review_mutation(sl_t *sl, struct deferred_review *review) {
  struct bridge *bridge = &review->bridge;
  sl_queue_request_t request = {0};
  request.operation = SL_QUEUE_SET_INTENT;
  request.item_id = "held";
  CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
  CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
        (ssize_t)strlen(review->keys));
  return SL_OK;
}

static int change_review_target(sl_t *sl, struct deferred_review *review) {
  sl_queue_change_t change = {0};
  sl_queue_entry_t entry = {0};
  change.previous_revision = "q1";
  change.revision = "q2";
  if (review->modal == REVIEW_EDIT_REMOVED ||
      review->modal == OFFER_EDIT_REMOVED ||
      review->modal == REVIEW_LIVE_NEXT || review->modal == CYCLE_NEXT ||
      review->modal == INLINE_NEXT) {
    change.kind = SL_QUEUE_REMOVE;
    change.item_id = "held";
    change.total_count = 1;
  } else {
    entry.id = "held";
    entry.revision = "v2";
    entry.text = "Replacement";
    entry.held = 1;
    change.kind = SL_QUEUE_UPSERT;
    change.entries = &entry;
    change.count = 1;
    change.total_count = 2;
  }
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  return SL_OK;
}

static int review_mutation_watch(sl_t *sl, const sl_watch_event_t *event,
                                 void *context) {
  struct deferred_review *review = context;
  struct bridge *bridge = &review->bridge;
  sl_queue_result_t result = {0};
  const char *key = review->keys[0] == 'x' ? "\033n" : "x";
  char byte;
  CHECK(read(event->fd, &byte, 1) == 1);
  if (byte == 'a') {
    if (review->modal == CYCLE_FORM_ARRIVAL ||
        review->modal == DRAFT_FORM_ARRIVAL ||
        review->modal == INLINE_FORM_ARRIVAL) {
      static const sl_form_request_t next = {
          "later", "Service", "Another confirmation?", NULL, 0, NULL, 0};
      CHECK(sl_form_open(sl, &next, review_response, NULL, review,
                         &review->arrival) == SL_OK);
    } else
      CHECK(change_review_target(sl, review) == SL_OK);
    CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
          (ssize_t)strlen(review->keys));
    return SL_OK;
  }
  if (byte == 's')
    return start_review_mutation(sl, review);
  CHECK(bridge->calls == 1 && bridge->request.operation == SL_QUEUE_SET_INTENT);
  result.request_id = bridge->request.request_id;
  result.item_id = "held";
  result.item_revision = "v1";
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  /* The opposite decision arrives in the same read as the acknowledgement. */
  CHECK(write(bridge->master, key, strlen(key)) == (ssize_t)strlen(key));
  return SL_OK;
}

static int modal_review_step(sl_t *sl, struct deferred_review *review) {
  static const sl_form_request_t form = {
      "confirm", "Service", "Confirm operation?", NULL, 0, NULL, 0};
  struct bridge *bridge = &review->bridge;
  int clear = review->modal == REVIEW_CLEAR;
  int revisit = review->modal == REVIEW_RETURN;
  int reject =
      revisit ? review->keys[0] == 'x' : !strcmp(review->keys, "\033n");
  int dismissed = review->modal >= REVIEW_RELEASE;
  int escape = review->keys[strlen(review->keys) - 1] == '\033';
  int bound = !strncmp(review->keys, "\033ax", 3);
  /* Alt-Y queues the following q before the review opener. */
  int earlier = !strncmp(review->keys, "\033yq", 3);
  int paired = clear || earlier || !strncmp(review->keys, "\033a", 2);
  int extra_keys = clear ? 3
                   : earlier || strstr(review->keys, "\033[201~")
                       ? 2
                       : !strcmp(review->keys, "\033a\033e\r") ||
                             (escape && strlen(review->keys) == 4);
  switch (bridge->stage++) {
  case 0:
    if (bound) {
      CHECK(sl_bind_key(sl, 'x', review_draft_key, review) == SL_OK);
      CHECK(sl_bind_key(sl, 'z', review_draft_key, review) == SL_OK);
    }
    CHECK(sl_set_buffer(sl, "draft") == SL_OK);
    CHECK(sl_set_cursor(sl, clear ? 5 : 3) == SL_OK);
    if (!paired)
      CHECK(write(bridge->master, "\033a", 2) == 2);
    break;
  case 1:
    if (revisit)
      CHECK(sl_form_open(sl, &form, review_response, NULL, review,
                         &review->form) == SL_OK);
    /* A watch can start the mutation while the editor is reading Alt-A. */
    if (review->modal == REVIEW_WATCH_REMOVE)
      CHECK(write(bridge->signal[1], "s", 1) == 1);
    else
      CHECK(start_review_mutation(sl, review) == SL_OK);
    break;
  case 2:
    /* Each deferred key produces an idle callback. Wait through any
     * prefix, dialog input, or paste payload and closing delimiter. */
    if (paired && review->focus_deferred++ < extra_keys) {
      --bridge->stage;
      break;
    }
    /* Let Enter queue behind Alt+A, or move the selection after x. */
    if (revisit)
      CHECK(write(bridge->master, "\033a\033a", 4) == 4);
    else if (review->modal == REVIEW_RACE)
      CHECK(write(bridge->signal[1], "r", 1) == 1);
    else if (!strcmp(review->keys, "x"))
      CHECK(write(bridge->master, "l", 1) == 1);
    break;
  case 3: {
    sl_queue_result_t result = {0};
    if (review->modal == REVIEW_RACE)
      break;
    if (bound)
      CHECK(review->draft_bindings == review->typed_after_escape);
    CHECK(bridge->calls == 1);
    /* Send a distinct key after standalone Escape, before the result.
     * It must edit chat even if the original item disappears. */
    if (escape && !review->typed_after_escape) {
      review->typed_after_escape = 1;
      CHECK(write(bridge->master, "z", 1) == 1);
      --bridge->stage;
      break;
    }
    if (review->modal == REVIEW_REVISED)
      CHECK(change_review_target(sl, review) == SL_OK);
    else if (review->modal == REVIEW_INTERRUPTED ||
             review->modal == REVIEW_TAIL_CHANGE) {
      /* No pump between updates. The final mirror matches the original,
       * but inserting at the front interrupted ownership of the dialog. */
      sl_queue_change_t change = {0};
      sl_queue_entry_t entry = {0};
      entry.id = "temporary";
      entry.revision = "t1";
      entry.text = "Temporary hold";
      entry.held = 1;
      change.kind = SL_QUEUE_UPSERT;
      change.index = review->modal == REVIEW_INTERRUPTED ? 0 : 2;
      change.previous_revision = "q1";
      change.revision = "q2";
      change.entries = &entry;
      change.count = 1;
      change.total_count = 3;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      change.kind = SL_QUEUE_REMOVE;
      change.previous_revision = "q2";
      change.revision = "q3";
      change.item_id = entry.id;
      change.entries = NULL;
      change.count = 0;
      change.total_count = 2;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    } else if (dismissed) {
      sl_queue_change_t change = {0};
      sl_queue_entry_t entry = {0};
      change.previous_revision = "q1";
      change.revision = "q2";
      if (review->modal == REVIEW_RELEASE) {
        entry.id = "held";
        entry.revision = "v2";
        entry.text = "Original";
        change.kind = SL_QUEUE_UPSERT;
        change.entries = &entry;
        change.count = 1;
        change.total_count = 2;
      } else {
        change.kind = SL_QUEUE_REMOVE;
        change.item_id = "held";
        change.total_count = 1;
      }
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    result.request_id = bridge->request.request_id;
    result.item_id = "held";
    result.item_revision = "v1";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    break;
  }
  case 4:
    if (clear)
      CHECK(!*sl_buffer(sl) && !sl_cursor(sl));
    else
      CHECK(!strcmp(sl_buffer(sl), earlier  ? "draqzft"
                                   : escape ? "drazft"
                                            : "draft") &&
            sl_cursor(sl) == strlen(sl_buffer(sl)) - 2);
    if (revisit) {
      const char *fresh = reject ? "\033n" : "x";
      CHECK(bridge->calls == 1 && !review->responses);
      CHECK(write(bridge->master, fresh, strlen(fresh)) ==
            (ssize_t)strlen(fresh));
    } else if (paired) {
      CHECK(bridge->calls == 1);
      if (dismissed && !strcmp(review->keys, "\033a\033[200~"))
        CHECK(write(bridge->master, "tail\033[201~", 10) == 10);
      CHECK(write(bridge->master, "x", 1) == 1);
    }
    break;
  case 5:
    if (bound)
      CHECK(review->draft_bindings == (escape ? 2 : 0));
    if (dismissed || escape) {
      CHECK(bridge->calls == 1);
      CHECK(!strcmp(sl_buffer(sl), earlier  ? "draqzxft"
                                   : escape ? "drazxft"
                                            : "draxft") &&
            sl_cursor(sl) == strlen(sl_buffer(sl)) - 2);
      CHECK(sl_suspend(sl) == SL_OK);
      break;
    }
    CHECK(bridge->calls == 2 && !strcmp(bridge->revision, "v1"));
    CHECK(bridge->request.operation ==
          (reject ? SL_QUEUE_WITHDRAW : SL_QUEUE_APPROVE));
    CHECK(!strcmp(sl_buffer(sl), clear ? "" : "draft") &&
          sl_cursor(sl) == (clear ? 0u : 3u));
    CHECK(sl_suspend(sl) == SL_OK);
    break;
  default:
    CHECK(0);
  }
  return 0;
}

/* Block the shortcut behind a mutation until the whole burst arrives. */
static int focused_shortcut_step(sl_t *sl, struct deferred_review *review) {
  static const sl_form_request_t form = {
      "confirm", "Service", "Confirm operation?", NULL, 0, NULL, 0};
  struct bridge *bridge = &review->bridge;
  int edit = review->modal != FOCUSED_ESCAPE;
  int bound = review->modal == INLINE_BOUND_EDIT ||
              review->modal == INLINE_BOUND_EDIT_ONLY;
  int paste = strstr(review->keys, "\033[200~") != NULL;
  sl_queue_request_t request = {0};
  sl_queue_result_t result = {0};
  switch (bridge->stage++) {
  case 0:
    if (bound) {
      if (review->modal == INLINE_BOUND_EDIT_ONLY) {
        /* Alt-E on an approval is independent of the edit-newest key. */
        sl_prompt_queue_keys_t keys = {0};
        CHECK(sl_set_prompt_queue_keys(sl, &keys) == SL_OK);
      }
      CHECK(sl_bind_key(sl, SL_KEY_ALT_E, review_draft_key, review) == SL_OK);
      break; /* Inline offers can be edited without Alt-A. */
    }
    if (edit)
      CHECK(sl_form_open(sl, &form, review_response, NULL, review,
                         &review->form) == SL_OK);
    CHECK(write(bridge->master, "\033a\033a", edit ? 4 : 2) == (edit ? 4 : 2));
    break;
  case 1:
    request.operation = SL_QUEUE_SET_INTENT;
    request.item_id = bound ? "held" : "other";
    CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
    CHECK(write(bridge->master, review->keys, strlen(review->keys)) ==
          (ssize_t)strlen(review->keys));
    break;
  case 2:
    /* Each deferred key can invoke this callback, including both paste
     * delimiters. Wait for an idle poll after the three-key burst. */
    if (review->focus_deferred++ < (paste ? 5 : 3)) {
      --bridge->stage;
      break;
    }
    CHECK(bridge->calls == 1 && !*sl_buffer(sl));
    if (review->modal == MODAL_EDIT_CHANGED)
      CHECK(change_review_target(sl, review) == SL_OK);
    result.request_id = bridge->request.request_id;
    result.item_id = bound ? "held" : "other";
    result.item_revision = bound ? "v1" : "other1";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    break;
  case 3:
    if (bound || review->modal == MODAL_EDIT) {
      CHECK(bridge->calls == 2 &&
            bridge->request.operation == SL_QUEUE_BEGIN_EDIT);
      CHECK(!strcmp(bridge->id, "held") && !strcmp(bridge->revision, "v1"));
      CHECK(grant_review_edit(sl, bridge, 2) == SL_OK);
    } else {
      CHECK(bridge->calls == 1 && !*sl_buffer(sl));
      if (!edit)
        CHECK(write(bridge->master, "\033y", 2) == 2);
    }
    break;
  case 4:
    CHECK(!review->responses && !review->draft_bindings);
    if (bound || review->modal == MODAL_EDIT) {
      sl_prompt_queue_entry_info_t draft;
      CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
      CHECK(bridge->calls == 2 && draft.id && draft.held);
      CHECK(!strcmp(sl_buffer(sl), "OriginalZx"));
    } else
      CHECK(bridge->calls == 1 && !*sl_buffer(sl));
    if (!edit) {
      /* Only a fresh focus and decision can approve the original item. */
      CHECK(write(bridge->master, "\033a\033y", 4) == 4);
      break;
    }
    bridge->stage = 6;
    return sl_suspend(sl);
  case 5:
    CHECK(bridge->calls == 2 && bridge->request.operation == SL_QUEUE_APPROVE);
    CHECK(!strcmp(bridge->id, "held") && !strcmp(bridge->revision, "v1"));
    return sl_suspend(sl);
  default:
    CHECK(0);
  }
  return SL_OK;
}

static int deferred_target_step(sl_t *sl, struct deferred_review *review) {
  struct bridge *bridge = &review->bridge;
  int late = review->modal == REVIEW_LATE;
  int clear = review->modal == REVIEW_LATE_CLEAR;
  int offered = review->modal == OFFER_EDIT_REMOVED ||
                review->modal == OFFER_EDIT_CHANGED ||
                review->modal == OFFER_EDIT_SAME;
  if (review->modal >= FOCUSED_ESCAPE && review->modal <= MODAL_EDIT_CHANGED)
    return focused_shortcut_step(sl, review);
  if (review->modal == INLINE_ESCAPE) {
    int typing = review->keys[2] == 'z';
    sl_queue_result_t result = {0};
    switch (bridge->stage++) {
    case 0:
      return start_review_mutation(sl, review);
    case 1:
      /* Each deferred key can run the idle callback. Allow the answer
       * and Escape to arrive before completing the mutation. */
      if (review->focus_deferred++ < 2)
        --bridge->stage;
      return SL_OK;
    case 2:
      result.request_id = bridge->request.request_id;
      result.item_id = "held";
      result.item_revision = "v1";
      return sl_queue_backend_result(sl, &result);
    case 3:
      CHECK(!review->draft_bindings);
      CHECK(!strcmp(sl_buffer(sl), typing ? "z" : ""));
      CHECK(write(bridge->master, "\033y", 2) == 2);
      return SL_OK;
    case 4:
      CHECK(bridge->calls == 1 && review->draft_bindings == 1);
      bridge->stage = 6;
      return sl_suspend(sl);
    default:
      CHECK(0);
    }
  }
  if (review->modal >= CYCLE_NEXT) {
    static const sl_form_request_t form = {
        "confirm", "Service", "Confirm operation?", NULL, 0, NULL, 0};
    int replaced = review->modal == CYCLE_NEXT || review->modal == INLINE_NEXT;
    int inline_offer = review->modal == INLINE_NEXT ||
                       review->modal == INLINE_LATE ||
                       review->modal == INLINE_FORM_ARRIVAL;
    switch (bridge->stage++) {
    case 0:
      if (inline_offer)
        return SL_OK;
      if (!replaced)
        CHECK(sl_set_buffer(sl, "draft") == SL_OK);
      if (review->modal == DRAFT_FORM_ARRIVAL)
        return SL_OK;
      CHECK(sl_form_open(sl, &form, review_response, NULL, review,
                         &review->form) == SL_OK);
      CHECK(write(bridge->master, "\033a", 2) == 2);
      return SL_OK;
    case 1:
      CHECK(write(bridge->signal[1], "a", 1) == 1);
      return SL_OK;
    case 2:
      if (review->arrival) {
        CHECK(!review->responses && bridge->calls == 1 &&
              bridge->request.operation == SL_QUEUE_APPROVE &&
              !strcmp(bridge->id, "held") && !strcmp(bridge->revision, "v1"));
        CHECK(!strcmp(sl_buffer(sl), inline_offer ? "" : "draft"));
        bridge->stage = 6;
        return sl_suspend(sl);
      }
      CHECK(!bridge->calls && !review->responses);
      CHECK(!strcmp(sl_buffer(sl), replaced || inline_offer ? "" : "draft"));
      /* Fresh keys can cycle to the replacement and approve it. */
      if (inline_offer)
        CHECK(write(bridge->master, "\033a\033y", 4) == 4);
      else
        CHECK(write(bridge->master, "\033ax", 3) == 3);
      return SL_OK;
    case 3:
      CHECK(!review->responses && bridge->calls == 1 &&
            bridge->request.operation == SL_QUEUE_APPROVE &&
            !strcmp(bridge->revision, replaced ? "other1" : "v2"));
      bridge->stage = 6;
      return sl_suspend(sl);
    default:
      CHECK(0);
    }
  }
  if (review->modal == REVIEW_LIVE_NEXT || review->modal == REVIEW_LIVE_LATE) {
    const char *draft = review->modal == REVIEW_LIVE_NEXT ? "draft" : "draftz";
    switch (bridge->stage++) {
    case 0:
      CHECK(sl_set_buffer(sl, "draft") == SL_OK);
      CHECK(write(bridge->signal[1], "a", 1) == 1);
      return SL_OK;
    case 1:
      CHECK(!bridge->calls && !strcmp(sl_buffer(sl), draft));
      CHECK(write(bridge->master, "!", 1) == 1);
      return SL_OK;
    case 2:
      CHECK(!bridge->calls &&
            !strcmp(sl_buffer(sl),
                    review->modal == REVIEW_LIVE_NEXT ? "draft!" : "draftz!"));
      bridge->stage = 6;
      return sl_suspend(sl);
    default:
      CHECK(0);
    }
  }
  switch (bridge->stage++) {
  case 0:
    if (late || clear)
      CHECK(sl_set_buffer(sl, "draft") == SL_OK);
    else if (!offered)
      CHECK(write(bridge->master, "\033a", 2) == 2);
    break;
  case 1:
    return start_review_mutation(sl, review);
  case 2: {
    sl_queue_result_t result = {0};
    /* Include typeahead behind Alt-E and any edits preceding Alt-A. */
    if ((late || clear || offered) &&
        review->focus_deferred++ < (review->modal == OFFER_EDIT_SAME ? 1 : 2)) {
      --bridge->stage;
      break;
    }
    if (review->modal != OFFER_EDIT_SAME)
      CHECK(change_review_target(sl, review) == SL_OK);
    result.request_id = bridge->request.request_id;
    result.item_id = "held";
    result.item_revision = "v1";
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    break;
  }
  case 3:
    if (review->modal == OFFER_EDIT_SAME) {
      CHECK(bridge->calls == 2 &&
            bridge->request.operation == SL_QUEUE_BEGIN_EDIT &&
            !strcmp(bridge->revision, "v1"));
      bridge->stage = 6;
      return sl_suspend(sl);
    } else if (clear) {
      CHECK(!*sl_buffer(sl) && bridge->calls == 1);
      CHECK(write(bridge->master, "\033y", 2) == 2);
    } else if (late) {
      CHECK(bridge->calls == 2 && bridge->request.operation == SL_QUEUE_OFFER &&
            !strcmp(bridge->text, "draftz"));
    } else {
      CHECK(bridge->calls == 1 && !*sl_buffer(sl));
      CHECK(write(bridge->master, "\033e", 2) == 2);
    }
    break;
  case 4:
    if (clear)
      CHECK(bridge->calls == 1);
    else if (!late)
      CHECK(
          bridge->calls == 2 &&
          bridge->request.operation == SL_QUEUE_BEGIN_EDIT &&
          !strcmp(bridge->revision, review->modal == REVIEW_EDIT_REMOVED ||
                                            review->modal == OFFER_EDIT_REMOVED
                                        ? "other1"
                                        : "v2"));
    bridge->stage = 6;
    return sl_suspend(sl);
  default:
    CHECK(0);
  }
  return SL_OK;
}

static void deferred_review_idle(sl_t *sl, void *context) {
  struct deferred_review *review = context;
  if (review->modal >= REVIEW_EDIT_REMOVED ? deferred_target_step(sl, review)
      : review->modal                      ? modal_review_step(sl, review)
                                           : deferred_review_step(sl, review)) {
    review->bridge.failed = 1;
    (void)sl_suspend(sl);
  }
}

static int deferred_review_keys(const char *keys, int modal) {
  struct deferred_review review = {0};
  struct bridge *bridge = &review.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entries[2] = {0};
  sl_watch_id_t watch;
  int slave;
  int watched = modal == REVIEW_RACE || modal == REVIEW_WATCH_REMOVE ||
                modal >= REVIEW_LIVE_NEXT;
  review.keys = keys;
  review.modal = modal;
  CHECK(openpty(&bridge->master, &slave, NULL, NULL, &size) == 0);
  CHECK(create(bridge, slave, slave, 1));
  entries[0].id = "held";
  entries[0].revision = "v1";
  entries[0].text = "Original";
  entries[0].held = modal != REVIEW_LATE && modal != REVIEW_LATE_CLEAR &&
                    modal != REVIEW_LIVE_LATE && modal != CYCLE_LATE &&
                    modal != INLINE_LATE;
  entries[1].id = "other";
  entries[1].revision = "other1";
  entries[1].text = "Other";
  entries[1].held = modal == REVIEW_NEXT || modal == REVIEW_LIVE_NEXT ||
                    modal == OFFER_EDIT_REMOVED || modal == CYCLE_NEXT ||
                    modal == INLINE_NEXT;
  CHECK(snapshot(bridge->sl, "q1", entries, 2) == SL_OK);
  if (modal == INLINE_ESCAPE) {
    CHECK(sl_bind_key(bridge->sl, SL_KEY_ALT_Y, review_draft_key, &review) ==
          SL_OK);
    CHECK(sl_bind_key(bridge->sl, SL_KEY_ALT_BASE + 'n', review_draft_key,
                      &review) == SL_OK);
  }
  if (watched) {
    CHECK(!pipe(bridge->signal));
    CHECK(sl_watch_add(bridge->sl, bridge->signal[0], SL_WATCH_READ,
                       review_mutation_watch, &review, &watch) == SL_OK);
  }
  CHECK(sl_set_idle_callback(bridge->sl, deferred_review_idle, &review) ==
        SL_OK);
  CHECK(!sl_readline(bridge->sl, "> "));
  CHECK(!bridge->failed && bridge->stage == (modal ? 6 : 7));
  sl_form_close(review.arrival);
  sl_form_close(review.form);
  sl_destroy(bridge->sl);
  if (watched) {
    close(bridge->signal[0]);
    close(bridge->signal[1]);
  }
  close(bridge->master);
  close(slave);
  return 0;
}

static int update_review_revision(sl_t *sl, struct bridge *bridge) {
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  entry.id = "remote/review";
  entry.revision = "v2";
  entry.text = "Replacement plan";
  entry.held = bridge->review_update >= REPLACE_REVIEW;
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.entries = &entry;
  change.count = change.total_count = 1;
  if (bridge->review_update == REMOVE_REVIEW) {
    change.kind = SL_QUEUE_REMOVE;
    change.item_id = entry.id;
    change.entries = NULL;
    change.count = change.total_count = 0;
  }
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  return SL_OK;
}

static int watch_review_revision(sl_t *sl, const sl_watch_event_t *event,
                                 void *context) {
  struct bridge *bridge = context;
  char byte, frame[8192];
  size_t used = 0;
  ssize_t n;
  CHECK(read(event->fd, &byte, 1) == 1);
  while (used < sizeof(frame) - 1 &&
         (n = read(bridge->master, frame + used, sizeof(frame) - 1 - used)) > 0)
    used += (size_t)n;
  frame[used] = '\0';
  switch (byte) {
  case 's':
    if (bridge->review_update < REPLACE_INLINE) {
      CHECK(sl_set_buffer(sl, "unsent draft") == SL_OK);
      CHECK(sl_set_cursor(sl, 3) == SL_OK);
    }
    bridge->stage = 1;
    if (bridge->transcript)
      CHECK(write(bridge->master, "\033a\024", 3) == 3);
    else
      CHECK(write(bridge->master, "\033a", 2) == 2);
    return SL_OK;
  case 'u': {
    const char *keys = bridge->review_keys;
    CHECK(strstr(frame, "Original plan"));
    CHECK(!bridge->transcript || sl_transcript_visible(sl));
    CHECK(write(bridge->master, keys, strlen(keys)) == (ssize_t)strlen(keys));
    if (bridge->suspend_review) {
      bridge->stage = 0;
      return sl_suspend(sl);
    }
    return update_review_revision(sl, bridge);
  }
  case 'n':
    CHECK(bridge->calls == 0);
    CHECK(strstr(frame, "Replacement plan"));
    if (bridge->review_update == REPLACE_INLINE)
      CHECK(write(bridge->master, "\033y", 2) == 2);
    else
      CHECK(write(bridge->master, "x", 1) == 1);
    return SL_OK;
  case 'r':
    CHECK(bridge->stage == 5);
    CHECK(bridge->calls == 1 && bridge->request.operation == SL_QUEUE_APPROVE);
    CHECK(!strcmp(bridge->id, "remote/review") &&
          !strcmp(bridge->revision, "v2"));
    CHECK(bridge->review_update == REPLACE_INLINE
              ? !*sl_buffer(sl)
              : !strcmp(sl_buffer(sl), "unsent draft") && sl_cursor(sl) == 3);
    CHECK(sl_set_buffer(sl, "") == SL_OK);
    CHECK(write(bridge->master, "\004", 1) == 1);
    return SL_OK;
  default:
    return SL_ERROR_INVALID;
  }
}

static void idle_review_revision(sl_t *sl, void *context) {
  struct bridge *bridge = context;
  /* Send fresh input only after the old view's typeahead has drained. */
  if (bridge->stage == 2 && bridge->review_update >= REPLACE_REVIEW) {
    if (bridge->review_update == REPLACE_INLINE_TYPING) {
      if (bridge->calls || strcmp(sl_buffer(sl), "chat") ||
          sl_cursor(sl) != 4 || sl_set_buffer(sl, "") != SL_OK ||
          write(bridge->master, "\004", 1) != 1) {
        bridge->failed = 1;
        (void)sl_suspend(sl);
      }
      bridge->stage = 4;
      return;
    }
    if (bridge->calls || write(bridge->signal[1], "n", 1) != 1) {
      bridge->failed = 1;
      (void)sl_suspend(sl);
    }
    bridge->stage = 5;
    return;
  }
  if (bridge->stage == 2 && bridge->review_update < REPLACE_REVIEW) {
    if (sl_transcript_visible(sl) || bridge->calls ||
        strcmp(sl_buffer(sl), "unsent draft") || sl_cursor(sl) != 3 ||
        write(bridge->master, "!", 1) != 1) {
      bridge->failed = 1;
      (void)sl_suspend(sl);
    }
    bridge->stage = 3;
    return;
  }
  if (bridge->stage == 3) {
    if (strcmp(sl_buffer(sl), "uns!ent draft") || sl_cursor(sl) != 4 ||
        sl_set_buffer(sl, "") != SL_OK ||
        write(bridge->master, "\004", 1) != 1) {
      bridge->failed = 1;
      (void)sl_suspend(sl);
    }
    bridge->stage = 4;
    return;
  }
  if (bridge->stage != 1)
    return;
  bridge->stage = 2;
  if (write(bridge->signal[1], "u", 1) != 1) {
    bridge->failed = 1;
    (void)sl_suspend(sl);
  }
}

static volatile sig_atomic_t stop_signals;
static void stop_signal(int sig) {
  (void)sig;
  ++stop_signals;
}

static int review_change_run(const char *keys, enum review_update update,
                             int suspend) {
  struct bridge bridge = {0};
  struct sigaction action = {0}, previous;
  int interrupt = keys && !strcmp(keys, "\003");
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_prompt_source_t source;
  sl_watch_id_t watch;
  int slave;
  CHECK(openpty(&bridge.master, &slave, NULL, NULL, &size) == 0);
  CHECK(fcntl(bridge.master, F_SETFL, O_NONBLOCK) == 0 &&
        pipe(bridge.signal) == 0);
  bridge.wake_requests = 1;
  bridge.review_keys = keys;
  bridge.review_update = update;
  bridge.suspend_review = suspend;
  CHECK(create(&bridge, slave, slave, 1));
  /* Escape belongs to the viewer even if the review underneath disappears. */
  if (keys && !strcmp(keys, "\033"))
    CHECK(sl_transcript_add(bridge.sl, "Log", 1, 80, &bridge.transcript) ==
          SL_OK);
  CHECK(sl_set_prompt_queue_profile(
            bridge.sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  entry.id = "remote/review";
  entry.revision = "v1";
  entry.text = "Original plan";
  entry.held = 1;
  CHECK(snapshot(bridge.sl, "q1", &entry, 1) == SL_OK);
  CHECK(sl_watch_add(bridge.sl, bridge.signal[0], SL_WATCH_READ,
                     watch_review_revision, &bridge, &watch) == SL_OK);
  CHECK(sl_set_idle_callback(bridge.sl, idle_review_revision, &bridge) ==
        SL_OK);
  if (interrupt) {
    action.sa_handler = stop_signal;
    sigemptyset(&action.sa_mask);
    stop_signals = 0;
    CHECK(!sigaction(SIGINT, &action, &previous));
  }
  if (suspend)
    CHECK(sl_output_stream_begin(bridge.sl) == SL_OK);
  CHECK(write(bridge.signal[1], "s", 1) == 1);
  CHECK(!sl_next_prompt(bridge.sl, "> ", &source));
  if (suspend) {
    CHECK(sl_last_readline_status(bridge.sl) == SL_READLINE_SUSPENDED);
    CHECK(bridge.stage == 0 && !bridge.calls);
    CHECK(update_review_revision(bridge.sl, &bridge) == SL_OK);
    bridge.stage = 2;
    CHECK(!sl_next_prompt(bridge.sl, "> ", &source));
    CHECK(sl_output_stream_end(bridge.sl) == SL_OK);
  }
  CHECK(!bridge.failed);
  if (interrupt) {
    CHECK(!sigaction(SIGINT, &previous, NULL));
    CHECK(sl_last_readline_status(bridge.sl) == SL_READLINE_INTERRUPTED &&
          stop_signals == 1 && bridge.stops == 1 && bridge.calls == 1);
  } else {
    int answered = update == REPLACE_REVIEW || update == REPLACE_INLINE;
    CHECK(sl_last_readline_status(bridge.sl) == SL_READLINE_EOF &&
          bridge.calls == answered && bridge.stage == (answered ? 5 : 4));
  }
  sl_destroy(bridge.sl);
  close(bridge.master);
  close(slave);
  close(bridge.signal[0]);
  close(bridge.signal[1]);
  return 0;
}

static int review_change(const char *keys, enum review_update update) {
  return review_change_run(keys, update, 0);
}

static int review_revision(void) {
  enum review_update remove;
  int failures = deferred_review_keys("\033ax", CYCLE_NEXT);
  failures += deferred_review_keys("\033a\033y", CYCLE_CHANGED);
  failures += deferred_review_keys("\033ax", CYCLE_LATE);
  failures += deferred_review_keys("\033ax", CYCLE_FORM_ARRIVAL);
  failures += deferred_review_keys("\033ax", DRAFT_FORM_ARRIVAL);
  failures += deferred_review_keys("\033a\033y", INLINE_FORM_ARRIVAL);
  failures += deferred_review_keys("\033a\033y", INLINE_NEXT);
  failures += deferred_review_keys("\033a\033y", INLINE_LATE);
  failures += deferred_review_keys("\033a\033", INLINE_ESCAPE);
  failures += deferred_review_keys("\033az\033", INLINE_ESCAPE);
  failures += deferred_review_keys("\033a\033n\033", INLINE_ESCAPE);
  failures += deferred_review_keys("\033az\033y\033", INLINE_ESCAPE);
  failures += deferred_review_keys("\033az\033n\033", INLINE_ESCAPE);
  failures += deferred_review_keys("\033a\033y\033", FOCUSED_ESCAPE);
  failures += deferred_review_keys("\033a\033n\033", FOCUSED_ESCAPE);
  failures += deferred_review_keys("\033eZx", INLINE_BOUND_EDIT);
  failures += deferred_review_keys("\033eZx", INLINE_BOUND_EDIT_ONLY);
  failures += deferred_review_keys("\033eZx", MODAL_EDIT);
  failures += deferred_review_keys("\033e\033[200~Zx\033[201~", MODAL_EDIT);
  failures += deferred_review_keys("\033eZx", MODAL_EDIT_CHANGED);
  CHECK(!failures);
  CHECK(!deferred_review_keys("\033a\033a\r", 0));
  CHECK(!deferred_review_keys("\033a\033ax", 0));
  CHECK(!deferred_review_keys("\033a\033az", 0));
  CHECK(!deferred_review_keys("\033a\033a\033[200~", 0));
  CHECK(!deferred_review_keys("\033y\025\033ax\r", REVIEW_CLEAR));
  CHECK(!deferred_review_keys("\033n", REVIEW_RACE));
  CHECK(!deferred_review_keys("x", REVIEW_RACE));
  CHECK(!deferred_review_keys("x", REVIEW_RETURN));
  CHECK(!deferred_review_keys("\033n", REVIEW_RETURN));
  CHECK(!review_change_run("x", REPLACE_REVIEW, 1));
  CHECK(!review_change_run("\r", RELEASE_REVIEW, 1));
  CHECK(!review_change_run("xyz\r", REMOVE_REVIEW, 1));
  CHECK(!review_change("xx", REPLACE_REVIEW));
  CHECK(!review_change("lx", REPLACE_REVIEW));
  CHECK(!review_change("\033y\033n", REPLACE_INLINE));
  CHECK(!review_change("\014\033y", REPLACE_INLINE));
  CHECK(!review_change("\033nchat", REPLACE_INLINE_TYPING));
  CHECK(!deferred_review_keys("\033a\033", 1));
  CHECK(!deferred_review_keys("\033yq\033a\033", 1));
  CHECK(!deferred_review_keys("\033a\r\033", 1));
  CHECK(!deferred_review_keys("\033ax", 1));
  CHECK(!deferred_review_keys("\033ax\033", REVIEW_REMOVE));
  CHECK(!deferred_review_keys("\033a\033", REVIEW_NEXT));
  CHECK(!deferred_review_keys("\033a\r", REVIEW_REMOVE));
  CHECK(!deferred_review_keys("\033a\r", REVIEW_WATCH_REMOVE));
  CHECK(!deferred_review_keys("\033a\033\r", REVIEW_RELEASE));
  CHECK(!deferred_review_keys("\033a\r", REVIEW_NEXT));
  CHECK(!deferred_review_keys("\033a\033[200~x\033[201~", REVIEW_REMOVE));
  CHECK(!deferred_review_keys("\033a\033[200~", REVIEW_RELEASE));
  for (remove = RELEASE_REVIEW; remove <= REMOVE_REVIEW; ++remove) {
    CHECK(!review_change("\003", remove));
    CHECK(!review_change("\033", remove));
    CHECK(!review_change("\r", remove));
    CHECK(!review_change("\033\r", remove));
    CHECK(!review_change("x\r", remove));
    CHECK(!review_change("\033n", remove));
    CHECK(!review_change("zab\r", remove));
    CHECK(!review_change("\xc3\xa9", remove));
    CHECK(!review_change("\033[200~hidden\033[201~", remove));
  }
  return 0;
}

static int watch_saved_edit(sl_t *sl, const sl_watch_event_t *event,
                            void *context) {
  struct bridge *bridge = context;
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_result_t result = {0};
  int replaced = bridge->approval_outcome == APPROVAL_REPLACED;
  int early_withdrawal = bridge->approval_outcome == WITHDRAW_BEFORE_DELTA;
  int immediate = bridge->approval_outcome == WITHDRAW_REJECTED_BEFORE_PUMP;
  int delayed = bridge->approval_outcome == WITHDRAW_REJECTED_AFTER_PUMP;
  int old_withdrawal = bridge->save_sync == SYNC_WITHDRAW_OLD_REVISION;
  int withdrawn = bridge->approval_outcome == APPROVAL_WITHDRAWN ||
                  early_withdrawal || immediate || delayed;
  int result_first =
      bridge->approval_outcome == APPROVAL_REJECTED_BEFORE_DELTA ||
      early_withdrawal;
  int ahead = bridge->approval_outcome == APPROVAL_BEFORE_DELTA || result_first;
  int changed_text = bridge->approval_outcome == APPROVAL_AFTER_REPLACEMENT;
  int advanced =
      bridge->approval_outcome == APPROVAL_AFTER_METADATA || changed_text;
  int manual_rejected =
      bridge->approval_outcome == APPROVAL_EXPLICIT_REJECTED || advanced ||
      (ahead && !withdrawn);
  int manual = bridge->approval_outcome == APPROVAL_EXPLICIT || manual_rejected;
  int retry = bridge->approval_outcome == APPROVAL_WITHDRAW_REJECTED;
  int reheld = bridge->approval_outcome == APPROVAL_REHELD;
  int lifted = bridge->approval_outcome == APPROVAL_LIFTED || reheld;
  int superseded = bridge->approval_outcome == APPROVAL_SUPERSEDED || lifted;
  int rejected = bridge->approval_outcome == APPROVAL_REJECTED || replaced;
  int reconnect = bridge->save_sync == SYNC_RECONNECT;
  int skipped = bridge->save_sync == SYNC_GAP_SKIPPED_SAVE;
  int before_ack = bridge->save_sync == SYNC_GAP_BEFORE_ACK;
  int gap = bridge->save_sync == SYNC_GAP || skipped || before_ack;
  int early = bridge->save_sync == SYNC_EARLY_SNAPSHOT ||
              bridge->save_sync == SYNC_EARLY_DELTA;
  int check_capacity =
      bridge->approval_outcome == APPROVAL_ACCEPTED &&
      (bridge->save_sync == SYNC_REFUSED || bridge->save_sync == SYNC_REJECTED);
  int promote_offer = check_capacity && bridge->save_sync == SYNC_REFUSED;
  int save_delta;
  const char *saved_queue_revision = bridge->state_before_save ? "q4" : "q3";
  const char *advanced_queue_revision = bridge->state_before_save ? "q5" : "q4";
  char byte, drain[2048];
  size_t used = 0;
  ssize_t n;
  CHECK(read(event->fd, &byte, 1) == 1);
  save_delta = byte == 'd';
  while (used < sizeof(drain) - 1 && (n = read(bridge->master, drain + used,
                                               sizeof(drain) - 1 - used)) > 0) {
    used += (size_t)n;
  }
  if (byte == 'f') {
    sl_queue_entry_t saved;
    drain[used] = '\0';
    CHECK(bridge->calls == 4 && bridge->request.operation == SL_QUEUE_APPROVE);
    CHECK(strstr(drain, "Edit saved. Approval failed. Alt+A to review."));
    CHECK(sl_queue_backend_entry(sl, 0, &saved) == SL_OK && saved.held &&
          !strcmp(saved.revision, rejected ? "v4" : "v3") &&
          !strcmp(saved.text, "original!"));
    if (retry) {
      sl_queue_request_t request = {0};
      request.operation = SL_QUEUE_WITHDRAW;
      request.item_id = saved.id;
      request.item_revision = saved.revision;
      CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
      CHECK(sl_set_prompt_theme(sl, SL_PROMPT_THEME_PLAIN) == SL_OK);
      CHECK(sl_set_status_message(sl, "Withdrawing edit") == SL_OK);
    } else if (replaced) {
      CHECK(write(bridge->master, "\033e", 2) == 2);
    } else if (rejected) {
      CHECK(!strcmp(sl_buffer(sl), "new draft") && sl_cursor(sl) == 3);
      CHECK(write(bridge->master, "\033ax", 3) == 3);
    } else {
      CHECK(write(bridge->master, "\033a\033y", 4) == 4);
    }
    return SL_OK;
  }
  if (retry && bridge->calls == 5) {
    drain[used] = '\0';
    CHECK(bridge->request.operation == SL_QUEUE_WITHDRAW);
    if (byte == 'r') {
      CHECK(strstr(drain, "Withdrawing edit"));
      CHECK(!strstr(drain, "Approval failed"));
      result.request_id = bridge->request.request_id;
      result.status = SL_QUEUE_REJECTED;
      result.reason = "withdrawal refused";
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(write(bridge->signal[1], "u", 1) == 1);
    } else {
      CHECK(byte == 'u' && strstr(drain, "Approval failed. Alt+A to review."));
      CHECK(write(bridge->master, "\004", 1) == 1);
    }
    return SL_OK;
  }
  if (byte == 'v') {
    drain[used] = '\0';
    CHECK(strstr(drain, "Replacement saved"));
    CHECK(!strstr(drain, "Approval failed"));
    CHECK(write(bridge->master, "\004", 1) == 1);
    return SL_OK;
  }
  if (byte == 'o') {
    sl_queue_request_t offer = {0};
    sl_queue_backend_info_t info;
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
    if (bridge->save_sync == SYNC_GAP) {
      /* The approval heading must replace the pending row before input. */
      const char *pending;
      drain[used] = '\0';
      pending = strstr(drain, "P 1 pending");
      CHECK(pending && strstr(pending, "1 approval /"));
    }
    CHECK(bridge->calls == (reconnect ? 2 : 3));
    offer.operation = SL_QUEUE_OFFER;
    offer.text = "next prompt";
    CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
    return SL_OK;
  }
  if (byte == 'c') {
    CHECK(bridge->calls == 3 && bridge->request.operation == SL_QUEUE_APPROVE);
    return SL_OK;
  }
  if (byte == 'w') {
    /* No subscription update yet. The explicit action must have
     * the last word even after the only mutation slot becomes available. */
    sl_queue_backend_info_t info;
    CHECK(bridge->calls == 4 && sl_queue_backend_info(sl, &info) == SL_OK &&
          !info.pending_count);
    drain[used] = '\0';
    CHECK((strstr(drain, "Approval failed. Alt+A to review.") != NULL) ==
          (manual_rejected && !changed_text));
    CHECK(write(bridge->master, "\004", 1) == 1);
    return SL_OK;
  }
  if (check_capacity && save_delta && bridge->calls == 3) {
    sl_queue_request_t offer = {0};
    offer.operation = SL_QUEUE_OFFER;
    offer.text = "unrelated prompt";
    CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
    if (promote_offer)
      CHECK(write(bridge->master, "\033\r", 2) == 2);
    return SL_OK;
  }
  if (byte == 't') {
    /* No further input should be required to use the slot freed by
     * retiring the redundant promotion. */
    CHECK(bridge->calls == 5 && bridge->request.operation == SL_QUEUE_APPROVE);
    return SL_OK;
  }
  if (byte == 'a') {
    CHECK(bridge->calls == 4 && bridge->request.operation == SL_QUEUE_OFFER);
    result.request_id = bridge->request.request_id;
    result.item_id = "remote/next";
    result.item_revision = "v1";
    if (promote_offer) {
      sl_queue_backend_info_t info;
      entry.id = result.item_id;
      entry.revision = result.item_revision;
      entry.text = "unrelated prompt";
      entry.mode = SL_PROMPT_QUEUE_MODE_STEER;
      change.kind = SL_QUEUE_UPSERT;
      change.previous_revision = saved_queue_revision;
      change.revision = "promoted";
      change.entries = &entry;
      change.index = change.count = 1;
      change.total_count = 2;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(sl_queue_backend_info(sl, &info) == SL_OK &&
            info.pending_count == 2);
      CHECK(write(bridge->signal[1], "t", 1) == 1);
      return SL_OK;
    }
    return sl_queue_backend_result(sl, &result);
  }
  entry.id = "remote/edit";
  entry.mode = SL_PROMPT_QUEUE_MODE_STEER;
  entry.held = 1;
  result.request_id = bridge->request.request_id;
  change.kind = SL_QUEUE_UPSERT;
  change.entries = &entry;
  change.count = change.total_count = 1;
  change.request_id = result.request_id;
  switch (reconnect && bridge->calls == 3 ? 4
          : (check_capacity || before_ack) && bridge->calls == 4
              ? 3
              : bridge->calls) {
  case 0:
    CHECK(write(bridge->master, "\033a\033e", 4) == 4);
    return SL_OK;
  case 1:
    CHECK(bridge->request.operation == SL_QUEUE_BEGIN_EDIT);
    entry.revision = "v2";
    entry.text = "original";
    entry.edit_held = 1;
    entry.edit_token = "owned";
    change.previous_revision = "q1";
    change.revision = "q2";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    result.item_id = entry.id;
    result.item_revision = entry.revision;
    result.edit_token = entry.edit_token;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(write(bridge->master, "\005!\033\r", 4) == 4);
    return SL_OK;
  case 2:
    CHECK(bridge->request.operation == SL_QUEUE_END_EDIT);
    CHECK(!strcmp(bridge->text, "original!"));
    bridge->save_request = result.request_id;
    result.item_id = entry.id;
    result.item_revision = "v3";
    if (!early && !before_ack)
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    if (bridge->save_sync == SYNC_ITEM_BUSY || old_withdrawal) {
      /* The old revision is still visible when a second operation starts.
       * Deliver the save before that operation gets its own result. */
      sl_queue_request_t request = {0};
      request.operation =
          old_withdrawal ? SL_QUEUE_WITHDRAW : SL_QUEUE_SET_INTENT;
      request.item_id = entry.id;
      CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
      CHECK(!strcmp(bridge->revision, "v2"));
      entry.revision = "v3";
      entry.text = "original!";
      change.previous_revision = "q2";
      change.revision = "q3";
      return sl_queue_backend_update(sl, &change);
    }
    if (gap || early) {
      /* Force recovery for the subscription, independently of the save. */
      change.kind = SL_QUEUE_STATE;
      change.previous_revision = "missed";
      change.revision = "gap";
      change.count = 0;
      change.request_id = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_ERROR_CONFLICT);
    } else if (reconnect) {
      change.kind = SL_QUEUE_DISCONNECTED;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      entry.revision = superseded ? "v4" : "v3";
      entry.text = superseded ? "superseding edit" : "original!";
      CHECK(snapshot(sl, superseded ? "q4" : "q3", &entry, 1) == SL_OK);
      CHECK(write(bridge->signal[1], superseded ? "o" : "c", 1) == 1);
    } else if (bridge->state_before_save) {
      /* The acknowledgement and a queue-wide change precede the item delta. */
      change.kind = SL_QUEUE_STATE;
      change.previous_revision = "q2";
      change.revision = "q3";
      change.entries = NULL;
      change.count = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    return SL_OK;
  case 3:
    if (bridge->save_sync == SYNC_ITEM_BUSY || old_withdrawal) {
      sl_queue_backend_info_t info;
      CHECK(bridge->request.operation ==
            (old_withdrawal ? SL_QUEUE_WITHDRAW : SL_QUEUE_SET_INTENT));
      CHECK(sl_queue_backend_info(sl, &info) == SL_OK &&
            info.pending_count == 2);
      if (superseded) {
        entry.revision = "v4";
        entry.text = "superseding edit";
        change.previous_revision = "q3";
        change.revision = "q4";
        change.request_id = 0;
        CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
        CHECK(write(bridge->signal[1], "o", 1) == 1);
      }
      result.status = SL_QUEUE_REJECTED;
      return sl_queue_backend_result(sl, &result);
    }
    if (before_ack && bridge->calls == 3) {
      /* Recovery was requested before the save was acknowledged. A stale
       * snapshot arriving after the acknowledgement must not retire it. */
      sl_queue_result_t saved = {0};
      CHECK(bridge->request.operation == SL_QUEUE_SYNCHRONIZE);
      saved.request_id = bridge->save_request;
      saved.item_id = entry.id;
      saved.item_revision = "v3";
      CHECK(sl_queue_backend_result(sl, &saved) == SL_OK);
      entry.revision = "v2";
      entry.text = "original";
      entry.edit_held = 1;
      entry.edit_token = "owned";
      CHECK(snapshot(sl, "q2", &entry, 1) == SL_OK);
      return sl_queue_backend_result(sl, &result);
    }
    if (check_capacity && bridge->calls == 4) {
      CHECK(bridge->request.operation == SL_QUEUE_OFFER);
      CHECK(write(bridge->signal[1], "a", 1) == 1);
      save_delta = 1;
    } else
      CHECK(bridge->request.operation == SL_QUEUE_SYNCHRONIZE);
    if (!save_delta && bridge->save_sync == SYNC_REJECTED) {
      result.status = SL_QUEUE_REJECTED;
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      if (!reheld) {
        CHECK(write(bridge->signal[1], "d", 1) == 1);
        return SL_OK;
      }
      /* Batch the rejection, release and new hold in one watch callback. */
      save_delta = 1;
    }
    if (bridge->save_sync == SYNC_EARLY_DELTA) {
      entry.revision = "v2";
      entry.text = "original";
      entry.edit_held = 1;
      entry.edit_token = "owned";
      CHECK(snapshot(sl, "q2", &entry, 1) == SL_OK);
      entry.edit_held = 0;
      entry.edit_token = NULL;
      save_delta = 1;
    }
    entry.revision = "v3";
    entry.text = "original!";
    if (lifted) {
      /* Another controller approved before we observed the saved revision. */
      sl_queue_backend_info_t info;
      CHECK(save_delta && sl_queue_backend_info(sl, &info) == SL_OK &&
            info.pending_count == (early ? 2u : 1u));
      entry.held = 0;
      entry.revision = "v4";
    }
    if (ahead) {
      /* The save result gives the owner a usable revision even though
       * the subscription still shows the acquired edit hold. */
      sl_queue_request_t request = {0};
      request.operation = withdrawn ? SL_QUEUE_WITHDRAW : SL_QUEUE_APPROVE;
      request.item_id = entry.id;
      request.item_revision = entry.revision;
      CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
      if (early_withdrawal) {
        CHECK(sl_queue_backend_request(sl, &request, NULL) ==
              SL_ERROR_NOT_READY);
        CHECK(bridge->calls == 4);
      }
      return SL_OK;
    }
    if (skipped) {
      /* The first recovery snapshot is already past the accepted edit. */
      entry.revision = "v4";
      entry.text = "superseding edit";
      CHECK(snapshot(sl, "q4", &entry, 1) == SL_OK);
    } else if (bridge->state_before_save || save_delta) {
      sl_queue_entry_t borrowed;
      CHECK(sl_queue_backend_entry(sl, 0, &borrowed) == SL_OK);
      entry.id = borrowed.id;
      change.previous_revision = bridge->state_before_save ? "q3" : "q2";
      change.revision = saved_queue_revision;
      change.request_id = save_delta ? 0 : bridge->save_request;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    } else {
      /* Recover a dropped item update with a fresh snapshot. */
      CHECK(snapshot(sl, "q3", &entry, 1) == SL_OK);
    }
    if (withdrawn || manual) {
      sl_queue_request_t request = {0};
      sl_queue_backend_info_t info;
      request.operation = manual ? SL_QUEUE_APPROVE : SL_QUEUE_WITHDRAW;
      request.item_id = "remote/edit";
      if (advanced) {
        /* The host still targets the acknowledged save, but the ordered
         * subscription has already moved past it in this callback. */
        entry.id = request.item_id;
        entry.revision = "v4";
        entry.stopped = 1;
        if (changed_text)
          entry.text = "replacement";
        change.previous_revision = saved_queue_revision;
        change.revision = advanced_queue_revision;
        change.request_id = 0;
        CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
        request.item_revision = "v3";
      }
      CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_OK);
      if (immediate) {
        /* Reject in this same watch, before the next editor pump. */
        result.request_id = bridge->request.request_id;
        result.status = SL_QUEUE_REJECTED;
        return sl_queue_backend_result(sl, &result);
      }
      if (manual)
        CHECK(sl_queue_backend_info(sl, &info) == SL_OK &&
              info.pending_count == 1);
      return SL_OK;
    }
    if (reheld) {
      entry.id = "remote/edit";
      entry.held = 1;
      entry.revision = "v5";
      change.previous_revision = saved_queue_revision;
      change.revision = advanced_queue_revision;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    } else if (superseded && !lifted && !skipped) {
      /* Both ordered updates arrive before the readline loop can pump. */
      entry.id = "remote/edit";
      entry.revision = "v4";
      entry.text = "superseding edit";
      change.previous_revision = saved_queue_revision;
      change.revision = advanced_queue_revision;
      change.request_id = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    if (!save_delta || early)
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    if (early) {
      /* Only now does the owner identify the saved revision. */
      result.request_id = bridge->save_request;
      result.item_id = "remote/edit";
      result.item_revision = "v3";
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    }
    if (superseded) {
      CHECK(write(bridge->signal[1], "o", 1) == 1);
      return SL_OK;
    }
    return SL_OK;
  case 4:
  case 5:
    if (withdrawn || manual) {
      CHECK(bridge->calls == 4 &&
            bridge->request.operation ==
                (manual ? SL_QUEUE_APPROVE : SL_QUEUE_WITHDRAW) &&
            !strcmp(bridge->revision, "v3"));
      if (manual_rejected || delayed)
        result.status = SL_QUEUE_REJECTED;
      result.item_id = entry.id;
      result.item_revision = "v4";
      if (result_first)
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      if (ahead) {
        entry.text = "original!";
        entry.revision = "v3";
        change.previous_revision = "q2";
        change.revision = "q3";
        change.request_id = 0;
        CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      }
      if (!result_first && !immediate)
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(write(bridge->signal[1], "w", 1) == 1);
      return SL_OK;
    }
    if (superseded) {
      CHECK(bridge->request.operation == SL_QUEUE_OFFER &&
            !strcmp(bridge->text, "next prompt"));
      result.item_id = "remote/next";
      result.item_revision = "v1";
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(write(bridge->master, "\004", 1) == 1);
      return SL_OK;
    }
    if (replaced && bridge->calls == 5) {
      CHECK(bridge->request.operation == SL_QUEUE_BEGIN_EDIT);
      entry.revision = "v5";
      entry.text = "original!";
      entry.edit_held = 1;
      entry.edit_token = "second";
      change.previous_revision = advanced_queue_revision;
      change.revision = "q5";
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      result.item_id = entry.id;
      result.item_revision = entry.revision;
      result.edit_token = entry.edit_token;
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(write(bridge->master, "\001\013replacement\r", 14) == 14);
      return SL_OK;
    }
    CHECK(bridge->request.operation == SL_QUEUE_APPROVE);
    CHECK(!strcmp(bridge->revision,
                  rejected && bridge->calls == 5 ? "v4" : "v3"));
    entry.text = "original!";
    if (rejected && bridge->calls == 4) {
      if (!replaced) {
        CHECK(sl_set_buffer(sl, "new draft") == SL_OK);
        CHECK(sl_set_cursor(sl, 3) == SL_OK);
      }
      result.status = SL_QUEUE_REJECTED;
      result.reason = "approval revision changed";
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      entry.revision = "v4";
      change.previous_revision = saved_queue_revision;
      change.revision = advanced_queue_revision;
      change.request_id = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      CHECK(write(bridge->signal[1], "f", 1) == 1);
      return SL_OK;
    }
    if (rejected)
      CHECK(!strcmp(sl_buffer(sl), "new draft") && sl_cursor(sl) == 3);
    entry.revision = rejected ? "v5" : "v4";
    entry.held = 0;
    change.previous_revision =
        rejected ? advanced_queue_revision : saved_queue_revision;
    if (promote_offer) {
      change.previous_revision = "promoted";
      change.total_count = 2;
    }
    change.revision = rejected ? (bridge->state_before_save ? "q6" : "q5")
                               : advanced_queue_revision;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    result.item_id = entry.id;
    result.item_revision = entry.revision;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    if (rejected)
      CHECK(write(bridge->master, "\001\013\004", 3) == 3);
    else
      CHECK(write(bridge->master, "\004", 1) == 1);
    return SL_OK;
  case 6:
    CHECK(replaced && bridge->request.operation == SL_QUEUE_END_EDIT);
    CHECK(!bridge->request.enabled && !strcmp(bridge->text, "replacement"));
    entry.revision = "v6";
    entry.text = "replacement";
    change.previous_revision = "q5";
    change.revision = "q6";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    result.item_id = entry.id;
    result.item_revision = entry.revision;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(sl_set_prompt_theme(sl, SL_PROMPT_THEME_PLAIN) == SL_OK);
    CHECK(sl_set_status_message(sl, "Replacement saved") == SL_OK);
    CHECK(write(bridge->signal[1], "v", 1) == 1);
    return SL_OK;
  default:
    return SL_ERROR_INVALID;
  }
}

static int recover_saved_edit(int state_before_save,
                              enum approval_outcome outcome,
                              enum sync_outcome sync) {
  struct bridge bridge = {0};
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_prompt_queue_entry_info_t info;
  sl_prompt_source_t source;
  sl_watch_id_t watch;
  int slave;
  int explicit_decision = outcome == APPROVAL_EXPLICIT ||
                          outcome == APPROVAL_AFTER_METADATA ||
                          outcome == APPROVAL_AFTER_REPLACEMENT ||
                          outcome == WITHDRAW_BEFORE_DELTA ||
                          outcome == WITHDRAW_REJECTED_BEFORE_PUMP ||
                          outcome == WITHDRAW_REJECTED_AFTER_PUMP ||
                          outcome == APPROVAL_EXPLICIT_REJECTED ||
                          outcome == APPROVAL_BEFORE_DELTA ||
                          outcome == APPROVAL_REJECTED_BEFORE_DELTA;
  int superseded = outcome == APPROVAL_SUPERSEDED ||
                   outcome == APPROVAL_LIFTED || outcome == APPROVAL_REHELD ||
                   outcome == APPROVAL_WITHDRAWN || explicit_decision;
  int check_capacity = outcome == APPROVAL_ACCEPTED &&
                       (sync == SYNC_REFUSED || sync == SYNC_REJECTED);
  CHECK(openpty(&bridge.master, &slave, NULL, NULL, &size) == 0);
  CHECK(fcntl(bridge.master, F_SETFL, O_NONBLOCK) == 0 &&
        pipe(bridge.signal) == 0);
  bridge.wake_requests = 1;
  bridge.state_before_save = state_before_save;
  bridge.approval_outcome = outcome;
  bridge.save_sync = sync;
  CHECK(create(&bridge, slave, slave,
               sync == SYNC_ITEM_BUSY                                   ? 2
               : sync == SYNC_RECONNECT || superseded || check_capacity ? 1
                                                                        : 8));
  CHECK(sl_set_prompt_queue_profile(
            bridge.sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  CHECK(sl_set_prompt_queue_display_delay(bridge.sl, 0) == SL_OK);
  entry.id = "remote/edit";
  entry.revision = "v1";
  entry.text = "original";
  entry.mode = SL_PROMPT_QUEUE_MODE_STEER;
  entry.held = 1;
  CHECK(snapshot(bridge.sl, "q1", &entry, 1) == SL_OK);
  CHECK(sl_watch_add(bridge.sl, bridge.signal[0], SL_WATCH_READ,
                     watch_saved_edit, &bridge, &watch) == SL_OK);
  CHECK(write(bridge.signal[1], "s", 1) == 1);
  CHECK(!sl_next_prompt(bridge.sl, "> ", &source));
  CHECK(sl_last_readline_status(bridge.sl) == SL_READLINE_EOF);
  CHECK(source == SL_PROMPT_SOURCE_NONE &&
        bridge.calls + (sync == SYNC_RECONNECT) - check_capacity -
                (sync == SYNC_GAP_BEFORE_ACK) ==
            (outcome == APPROVAL_ACCEPTED || superseded ? 4
             : outcome == APPROVAL_REPLACED             ? 6
                                                        : 5));
  CHECK(sl_prompt_queue_info(bridge.sl, 0, &info) == SL_OK &&
        info.held ==
            (outcome == APPROVAL_REPLACED || outcome == APPROVAL_SUPERSEDED ||
             outcome == APPROVAL_REHELD || outcome == APPROVAL_WITHDRAWN ||
             explicit_decision || outcome == APPROVAL_WITHDRAW_REJECTED));
  if (outcome == APPROVAL_SUPERSEDED) {
    CHECK(sl_queue_backend_entry(bridge.sl, 0, &entry) == SL_OK);
    CHECK(!strcmp(entry.revision, "v4") &&
          !strcmp(entry.text, "superseding edit"));
  }
  sl_destroy(bridge.sl);
  close(bridge.master);
  close(slave);
  close(bridge.signal[0]);
  close(bridge.signal[1]);
  return 0;
}

struct delayed {
  struct bridge bridge;
  enum sync_outcome cleanup_sync;
  int kind, phase, ticks, version;
  sl_queue_request_id_t original;
  int slave;
  size_t written;
  char *paste;
  int control_calls;
};

static int metadata_changed(const struct delayed *d) {
  return d->cleanup_sync == SYNC_EVICT_METADATA ||
         d->cleanup_sync == SYNC_EVICT_BEFORE_CANCEL;
}

static int delayed_result(struct delayed *d, sl_queue_request_id_t id,
                          int hold) {
  sl_queue_entry_t entry;
  sl_queue_result_t result;
  sl_queue_change_t change;
  char previous[32], revision[32], item_revision[32];
  snprintf(previous, sizeof(previous), "q%d", d->version);
  snprintf(revision, sizeof(revision), "q%d", ++d->version);
  snprintf(item_revision, sizeof(item_revision), "v%d", d->version);
  memset(&entry, 0, sizeof(entry));
  entry.id = "delayed";
  entry.text = "original";
  /* Re-entry alone keeps the revision. An approval policy change can
   * advance it while the same edit token is still owned. */
  entry.revision = hold && (d->cleanup_sync == SYNC_EVICT_BEFORE_ACK ||
                            d->cleanup_sync == SYNC_PARTIAL_BEFORE_ACK ||
                            d->cleanup_sync == SYNC_EVICT_AFTER_ACK)
                       ? "v2"
                       : item_revision;
  entry.held = !metadata_changed(d) || d->version < 3;
  if (hold && !entry.held)
    entry.revision = "v3";
  entry.edit_held = hold;
  entry.edit_token = hold ? "owned" : NULL;
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = previous;
  change.revision = revision;
  change.entries = &entry;
  change.count = change.total_count = 1;
  change.request_id = id;
  if (hold && d->cleanup_sync == SYNC_RECONNECT)
    CHECK(snapshot(d->bridge.sl, revision, &entry, 1) == SL_OK);
  else
    CHECK(sl_queue_backend_update(d->bridge.sl, &change) == SL_OK);
  if (hold && d->cleanup_sync != SYNC_SNAPSHOT)
    return 0; /* The edit acknowledgement is delivered separately. */
  memset(&result, 0, sizeof(result));
  result.request_id = id;
  result.item_id = entry.id;
  result.item_revision = entry.revision;
  result.edit_token = entry.edit_token;
  CHECK(sl_queue_backend_result(d->bridge.sl, &result) == SL_OK);
  return 0;
}

static int remove_delayed_item(struct delayed *d, size_t total) {
  sl_queue_change_t removal = {0};
  char previous[32], revision[32];
  snprintf(previous, sizeof(previous), "q%d", d->version);
  snprintf(revision, sizeof(revision), "q%d", ++d->version);
  removal.kind = SL_QUEUE_REMOVE;
  removal.item_id = "delayed";
  removal.previous_revision = previous;
  removal.revision = revision;
  removal.total_count = total;
  return sl_queue_backend_update(d->bridge.sl, &removal);
}

static int replace_delayed_hold(sl_t *sl) {
  /* Ownership changed again in the same watch. Never release a
   * replacement hold or retain the completed acquisition. */
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  entry.id = "delayed";
  entry.revision = "v3";
  entry.text = "replacement";
  entry.edit_held = entry.held = 1;
  entry.edit_token = "new-owner";
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q2";
  change.revision = "q3";
  change.entries = &entry;
  change.count = change.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  return 0;
}

static const char *delayed_expected(const struct delayed *d) {
  if (d->kind == 5)
    return d->paste + 6;
  if (d->kind == 0)
    return "x\303\251tail";
  return d->kind == 1 ? "x\303\251\nz" : "x\303\251";
}

static int delayed_step(sl_t *sl, struct delayed *d) {
  struct bridge *b = &d->bridge;
  char drain[2048];
  sl_prompt_queue_entry_info_t draft;
  const char *expected = delayed_expected(d);
  if (d->kind != 5)
    while (read(b->master, drain, sizeof(drain)) > 0) {
    }
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
  if (!d->phase) {
    const char *keys = d->kind == 5   ? "original\r\033e\025"
                       : d->kind == 0 ? "original\r\033e\025\303x\303\251"
                       : d->kind == 1
                           ? "original\r\033e\025\033[200~x\303\251\nz\033[201~"
                           : "original\r\033e\025x\303\251";
    CHECK(write(b->master, keys, strlen(keys)) == (ssize_t)strlen(keys));
    d->phase = 1;
  } else if (d->phase == 1 && b->calls == 1 && ++d->ticks >= 4) {
    CHECK(b->request.operation == SL_QUEUE_OFFER && !*sl_buffer(sl) &&
          !draft.id);
    d->original = b->request.request_id;
    d->ticks = 0;
    if (d->kind >= 7) {
      sl_queue_change_t change;
      sl_queue_result_t result;
      memset(&change, 0, sizeof(change));
      change.kind = SL_QUEUE_DISCONNECTED;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      memset(&result, 0, sizeof(result));
      result.request_id = d->original;
      result.item_id = "already-consumed";
      result.item_revision = "accepted-version";
      d->bridge.reject_sync = d->kind == 10;
      if (d->kind == 8)
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      CHECK(snapshot(sl, "reconnected", NULL, 0) == SL_OK);
      if (d->kind != 8)
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      d->phase = d->kind == 10 ? 3 : 2;
    } else if (d->kind == 2) {
      CHECK(sl_cancel(sl) == SL_OK);
      d->phase = 6;
    } else {
      CHECK(delayed_result(d, d->original, 0) == 0);
      d->phase = 2;
    }
  } else if (d->phase == 2 && b->calls == 1 && d->kind == 7 && !d->version) {
    sl_queue_change_t change;
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_STATE;
    change.previous_revision = "reconnected";
    change.revision = "before-sync-request";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    d->version = 1;
  } else if (d->phase == 2 && b->calls == 2 && ++d->ticks >= 4) {
    if (d->kind == 7 || d->kind == 8 || d->kind == 9) {
      sl_queue_change_t change;
      CHECK(b->request.operation == SL_QUEUE_SYNCHRONIZE);
      if (d->kind == 9) {
        sl_queue_result_t result;
        memset(&result, 0, sizeof(result));
        result.request_id = b->request.request_id;
        result.status = SL_QUEUE_REJECTED;
        CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
        d->phase = 3;
        return 0;
      }
      memset(&change, 0, sizeof(change));
      change.kind = SL_QUEUE_STATE;
      change.previous_revision =
          d->version ? "before-sync-request" : "reconnected";
      change.revision = "while-synchronizing";
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      d->phase = 9;
      return 0;
    }
    CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT && !*sl_buffer(sl) &&
          !draft.id);
    d->original = b->request.request_id;
    if (d->kind == 6) {
      CHECK(write(b->master, "\033q", 2) == 2);
      d->phase = 8;
    } else if (d->kind == 5) {
      int pending;
      size_t length = LARGE_PASTE_LEN + 12;
      if (d->written < length) {
        size_t chunk = length - d->written;
        ssize_t sent;
        if (chunk > 4096)
          chunk = 4096;
        sent = write(b->master, d->paste + d->written, chunk);
        if (sent > 0)
          d->written += (size_t)sent;
        return 0;
      }
      CHECK(!ioctl(d->slave, FIONREAD, &pending));
      if (pending)
        return 0;
      d->paste[6 + LARGE_PASTE_LEN] = 0;
      CHECK(delayed_result(d, d->original, 1) == 0);
      d->phase = 3;
    } else if (d->kind >= 3) {
      if (d->cleanup_sync == SYNC_EVICT_BEFORE_CANCEL) {
        /* Observe the same token at v2 and v3, then lose sight of it
         * while BEGIN_EDIT is still live. Cancellation precedes the ACK. */
        CHECK(!delayed_result(d, 0, 1));
        CHECK(!delayed_result(d, 0, 1));
        CHECK(remove_delayed_item(d, 1) == SL_OK);
      }
      if (d->kind == 4)
        CHECK(write(b->master, "\033", 1) == 1);
      else
        CHECK(sl_cancel(sl) == SL_OK);
      d->phase = 6;
    } else {
      CHECK(d->control_calls == 1);
      CHECK(delayed_result(d, d->original, 1) == 0);
      /* The discarded lead byte cannot consume this later stray
       * continuation and turn it into an edit during replay. */
      if (d->kind == 0)
        CHECK(write(b->master, "\251tail", 5) == 5);
      d->phase = 3;
    }
  } else if (d->phase == 9) {
    sl_queue_result_t result;
    CHECK(b->calls == 2 && b->request.operation == SL_QUEUE_SYNCHRONIZE);
    memset(&result, 0, sizeof(result));
    result.request_id = b->request.request_id;
    if (d->kind == 8)
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    /* A fresh query can acknowledge an unchanged queue revision. */
    CHECK(snapshot(sl, d->kind == 8 ? "while-synchronizing" : "post-acceptance",
                   NULL, 0) == SL_OK);
    if (d->kind != 8)
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    d->phase = 3;
  } else if (d->phase == 3 && !strcmp(sl_buffer(sl), expected)) {
    if (d->kind >= 7) {
      sl_queue_backend_info_t info;
      CHECK(!draft.id && b->calls == 2);
      CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.synchronized &&
            !info.pending_count && !info.visible_count);
    } else
      CHECK(draft.id && draft.held && b->calls == 2);
    CHECK(sl_suspend(sl) == SL_OK);
    d->phase = 7;
  } else if (d->phase == 11) {
    CHECK(!draft.id && !*sl_buffer(sl) &&
          b->calls == 4 + (d->cleanup_sync == SYNC_PARTIAL_BEFORE_ACK) &&
          b->request.operation == SL_QUEUE_SYNCHRONIZE);
    if (d->cleanup_sync == SYNC_REJECTED) {
      sl_queue_result_t result = {0};
      sl_queue_change_t state = {0};
      result.request_id = b->request.request_id;
      result.status = SL_QUEUE_REJECTED;
      CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
      state.kind = SL_QUEUE_STATE;
      state.request_id = d->original;
      state.previous_revision = "q1";
      state.revision = "q2";
      state.total_count = 1;
      CHECK(sl_queue_backend_update(sl, &state) == SL_OK);
      ++d->version;
    } else if (d->cleanup_sync == SYNC_RECONNECT) {
      sl_queue_change_t lost = {0};
      lost.kind = SL_QUEUE_DISCONNECTED;
      CHECK(sl_queue_backend_update(sl, &lost) == SL_OK);
    }
    d->phase = 12;
  } else if (d->phase == 12) {
    sl_queue_backend_info_t info;
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.pending_count == 1);
    CHECK(!delayed_result(d, 0, 1));
    if (d->cleanup_sync == SYNC_EARLY_DELTA) {
      CHECK(!replace_delayed_hold(sl));
    }
    d->phase = 4;
  } else if (d->phase == 4) {
    CHECK(!draft.id && !*sl_buffer(sl));
    if (d->cleanup_sync == SYNC_EARLY_DELTA ||
        d->cleanup_sync == SYNC_HOLD_BEFORE_ACK ||
        d->cleanup_sync == SYNC_COMPLETE_BEFORE_ACK ||
        d->cleanup_sync == SYNC_REMOVE_BEFORE_ACK) {
      sl_queue_request_t offer = {0};
      sl_queue_backend_info_t info;
      CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count &&
            !b->aborts);
      /* No extra synchronization is needed after a definitive removal. */
      if (d->cleanup_sync != SYNC_EARLY_DELTA)
        CHECK(b->calls == 3 + (d->cleanup_sync == SYNC_COMPLETE_BEFORE_ACK));
      offer.operation = SL_QUEUE_OFFER;
      offer.text = "next prompt";
      CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
    } else if (d->kind >= 3) {
      sl_queue_result_t result;
      CHECK(b->request.operation == SL_QUEUE_ABORT_EDIT);
      if (metadata_changed(d))
        CHECK(!strcmp(b->revision, "v3") && b->aborts == 1);
      CHECK(b->calls == 4 + (d->cleanup_sync != SYNC_SNAPSHOT) +
                            (d->cleanup_sync == SYNC_PARTIAL_BEFORE_ACK) &&
            b->stops == 1 && !strcmp(b->token, "owned"));
      memset(&result, 0, sizeof(result));
      result.request_id = b->request.request_id;
      CHECK(delayed_result(d, result.request_id, 0) == 0);
      if (metadata_changed(d)) {
        sl_queue_request_t offer = {0};
        offer.operation = SL_QUEUE_OFFER;
        offer.text = "next prompt";
        CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
      }
    } else
      CHECK(b->calls == 2);
    CHECK(write(b->master, "\004", 1) == 1);
    d->phase = 5;
  }
  return 0;
}
static void delayed_idle(sl_t *sl, void *context) {
  struct delayed *d = context;
  if (delayed_step(sl, d)) {
    d->bridge.failed = 1;
    (void)sl_cancel(sl);
  }
}
static int cancel_key(sl_t *sl, sl_key_t key, void *context,
                      sl_key_action_t *action) {
  (void)sl;
  (void)key;
  (void)context;
  *action = SL_KEY_ACTION_CANCEL;
  return SL_OK;
}
static int deferred_control(sl_t *sl, sl_key_t key, void *context,
                            sl_key_action_t *action) {
  struct delayed *d = context;
  (void)sl;
  ++d->control_calls;
  *action =
      key == SL_KEY_ALT_BASE + 'q' ? SL_KEY_ACTION_SUSPEND : SL_KEY_ACTION_PASS;
  return SL_OK;
}
static int delayed_edit_case(int kind, enum sync_outcome cleanup_sync) {
  struct delayed *d = calloc(1, sizeof(*d));
  sl_prompt_source_t source;
  struct winsize size;
  int slave;
  pid_t drainer = -1;
  CHECK(d);
  d->kind = kind;
  d->cleanup_sync = cleanup_sync;
  if (kind >= 7)
    fprintf(stderr, "Deferred edit reconciliation case %d\n", kind);
  if (kind == 5) {
    size_t i;
    d->paste = malloc(LARGE_PASTE_LEN + 13);
    CHECK(d->paste);
    memcpy(d->paste, "\033[200~", 6);
    for (i = 0; i < LARGE_PASTE_LEN; ++i)
      d->paste[i + 6] = i % 67 == 66 ? '\n' : (char)('a' + i % 26);
    memcpy(d->paste + 6 + LARGE_PASTE_LEN, "\033[201~", 7);
  }
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(!openpty(&d->bridge.master, &slave, NULL, NULL, &size));
  d->slave = slave;
  CHECK(fcntl(d->bridge.master, F_SETFL, O_NONBLOCK) == 0);
  if (kind == 5) {
    /* A real terminal drains output during replay too, when no idle callback
     * runs. Do not let this fixture's PTY output capacity throttle the editor.
     */
    drainer = fork();
    CHECK(drainer >= 0);
    if (!drainer) {
      struct pollfd fd;
      char bytes[2048];
      close(slave);
      fd.fd = d->bridge.master;
      fd.events = POLLIN;
      while (poll(&fd, 1, -1) > 0 && read(fd.fd, bytes, sizeof(bytes)) > 0) {
      }
      _exit(0);
    }
  }
  CHECK(create(&d->bridge, slave, slave, kind >= 3 && kind != 5 ? 1 : 8));
  CHECK(sl_bind_key(d->bridge.sl, SL_KEY_ESCAPE, cancel_key, NULL) == SL_OK);
  if (kind < 2 || kind == 6)
    CHECK(sl_bind_key(d->bridge.sl,
                      kind == 6 ? SL_KEY_ALT_BASE + 'q' : SL_KEY_CTRL_U,
                      deferred_control, d) == SL_OK);
  CHECK(sl_suspend(d->bridge.sl) == SL_ERROR_INVALID);
  CHECK(snapshot(d->bridge.sl, "q0", NULL, 0) == SL_OK);
  CHECK(sl_set_idle_callback(d->bridge.sl, delayed_idle, d) == SL_OK);
  CHECK(!sl_next_prompt(d->bridge.sl, "> ", &source) && !d->bridge.failed);
  CHECK(source == SL_PROMPT_SOURCE_NONE);
  if (kind == 6) {
    CHECK(d->phase == 8 && d->control_calls == 1 && d->bridge.calls == 2 &&
          sl_last_readline_status(d->bridge.sl) == SL_READLINE_SUSPENDED);
  } else if (kind < 2 || kind == 5 || kind >= 7) {
    CHECK(d->phase == 7 &&
          sl_last_readline_status(d->bridge.sl) == SL_READLINE_SUSPENDED);
    CHECK(!strcmp(sl_buffer(d->bridge.sl), delayed_expected(d)));
    CHECK(d->bridge.calls == 2);
    if (kind < 2)
      CHECK(d->control_calls == 1);
  } else {
    sl_queue_result_t stopped;
    CHECK(d->phase == 6 &&
          sl_last_readline_status(d->bridge.sl) == SL_READLINE_CANCELLED);
    if (kind >= 3) {
      /* The single ordinary slot still holds BEGIN_EDIT. Cleanup must reuse
       * that slot after its late acknowledgement, without opening a draft. */
      sl_queue_pending_info_t acquisition;
      CHECK(sl_queue_backend_pending(d->bridge.sl, 0, &acquisition) == SL_OK &&
            acquisition.request.operation == SL_QUEUE_BEGIN_EDIT);
    }
    CHECK(d->bridge.request.operation == SL_QUEUE_STOP && d->bridge.stops == 1);
    memset(&stopped, 0, sizeof(stopped));
    stopped.request_id = d->bridge.stop_id;
    CHECK(sl_queue_backend_result(d->bridge.sl, &stopped) == SL_OK);
    if (cleanup_sync != SYNC_SNAPSHOT) {
      sl_queue_result_t acquired = {0};
      int settled = cleanup_sync == SYNC_HOLD_BEFORE_ACK ||
                    cleanup_sync == SYNC_COMPLETE_BEFORE_ACK ||
                    cleanup_sync == SYNC_REMOVE_BEFORE_ACK;
      if (cleanup_sync == SYNC_REMOVE_BEFORE_ACK) {
        /* No owned hold or request tag was ever visible. The complete
         * queue alone proves there is nothing left to release. */
        CHECK(remove_delayed_item(d, 0) == SL_OK);
      }
      if (cleanup_sync == SYNC_HOLD_BEFORE_ACK) {
        CHECK(!delayed_result(d, 0, 1));
        CHECK(!replace_delayed_hold(d->bridge.sl));
      }
      if (cleanup_sync == SYNC_EVICT_BEFORE_ACK) {
        CHECK(!delayed_result(d, 0, 1));
        CHECK(remove_delayed_item(d, 1) == SL_OK);
      }
      if (cleanup_sync == SYNC_PARTIAL_BEFORE_ACK ||
          cleanup_sync == SYNC_COMPLETE_BEFORE_ACK) {
        sl_queue_request_t sync = {0};
        sl_queue_result_t result = {0};
        sl_queue_change_t view = {0};
        if (cleanup_sync == SYNC_PARTIAL_BEFORE_ACK)
          CHECK(!delayed_result(d, 0, 1));
        sync.operation = SL_QUEUE_SYNCHRONIZE;
        CHECK(sl_queue_backend_request(d->bridge.sl, &sync,
                                       &result.request_id) == SL_OK);
        view.kind = SL_QUEUE_SNAPSHOT;
        view.revision = cleanup_sync == SYNC_PARTIAL_BEFORE_ACK ? "q3" : "q2";
        view.total_count = cleanup_sync == SYNC_PARTIAL_BEFORE_ACK;
        CHECK(sl_queue_backend_update(d->bridge.sl, &view) == SL_OK);
        ++d->version;
        CHECK(sl_queue_backend_result(d->bridge.sl, &result) == SL_OK);
      }
      acquired.request_id = d->original;
      acquired.item_id = "delayed";
      acquired.item_revision =
          cleanup_sync == SYNC_REJECTED || cleanup_sync == SYNC_EVICTED ? "v3"
                                                                        : "v2";
      acquired.edit_token = "owned";
      CHECK(sl_queue_backend_result(d->bridge.sl, &acquired) == SL_OK);
      if (cleanup_sync == SYNC_EVICT_AFTER_ACK)
        CHECK(!delayed_result(d, 0, 1));
      if (cleanup_sync == SYNC_EVICTED || cleanup_sync == SYNC_EVICT_METADATA ||
          cleanup_sync == SYNC_EVICT_AFTER_ACK)
        CHECK(remove_delayed_item(d, 1) == SL_OK);
      d->bridge.reject_sync =
          cleanup_sync == SYNC_REFUSED || cleanup_sync == SYNC_EVICTED ||
          metadata_changed(d) || cleanup_sync == SYNC_EVICT_BEFORE_ACK ||
          cleanup_sync == SYNC_PARTIAL_BEFORE_ACK ||
          cleanup_sync == SYNC_EVICT_AFTER_ACK ||
          cleanup_sync == SYNC_EARLY_DELTA || settled;
      d->phase = settled ? 4 : 11;
    } else {
      CHECK(delayed_result(d, d->original, kind >= 3) == 0);
      d->phase = 4;
    }
    CHECK(!sl_next_prompt(d->bridge.sl, "> ", &source) && !d->bridge.failed);
    CHECK(d->phase == 5 &&
          sl_last_readline_status(d->bridge.sl) == SL_READLINE_EOF);
  }
  sl_destroy(d->bridge.sl);
  if (drainer > 0) {
    int status;
    CHECK(!kill(drainer, SIGTERM) && waitpid(drainer, &status, 0) == drainer);
  }
  close(d->bridge.master);
  close(slave);
  free(d->paste);
  free(d);
  return 0;
}

static int headless_edit(void) {
  struct bridge b;
  sl_queue_entry_t entry, visible;
  sl_queue_request_t req;
  sl_queue_result_t ack;
  sl_queue_change_t change;
  sl_queue_backend_info_t info;
  sl_prompt_queue_entry_info_t draft;
  char previous[32], revision[32], item_revision[32];
  int fds[2], cycle, version = 0, calls;
  memset(&b, 0, sizeof(b));
  CHECK(!pipe(fds) && create(&b, fds[0], fds[1], 1));
  memset(&entry, 0, sizeof(entry));
  entry.id = "headless";
  entry.revision = "v0";
  entry.text = "original";
  entry.held = 1;
  CHECK(snapshot(b.sl, "q0", &entry, 1) == SL_OK);
  CHECK(sl_set_buffer(b.sl, "unrelated draft") == SL_OK);
  for (cycle = 0; cycle < 6; ++cycle) {
    memset(&req, 0, sizeof(req));
    req.operation = SL_QUEUE_BEGIN_EDIT;
    req.item_id = entry.id;
    CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_OK);
    memset(&ack, 0, sizeof(ack));
    ack.request_id = b.request.request_id;
    ack.item_id = entry.id;
    snprintf(previous, sizeof(previous), "q%d", version);
    snprintf(revision, sizeof(revision), "q%d", ++version);
    snprintf(item_revision, sizeof(item_revision), "v%d", version);
    entry.revision = item_revision;
    entry.edit_held = 1;
    entry.edit_token = "owned";
    ack.item_revision = entry.revision;
    ack.edit_token = entry.edit_token;
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = previous;
    change.revision = revision;
    change.entries = &entry;
    change.count = change.total_count = 1;
    change.request_id = ack.request_id;
    calls = b.calls;
    if (cycle >= 4) {
      sl_queue_change_t lost;
      memset(&lost, 0, sizeof(lost));
      lost.kind = SL_QUEUE_DISCONNECTED;
      CHECK(sl_queue_backend_update(b.sl, &lost) == SL_OK);
      if (cycle == 4)
        CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
      CHECK(snapshot(b.sl, revision, &entry, 1) == SL_OK);
      if (cycle == 5)
        CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
    } else if (cycle % 2) {
      CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
      CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
    } else {
      CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
      req.operation = SL_QUEUE_ABORT_EDIT;
      CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_ERROR_CONFLICT);
      CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
    }
    CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK && b.calls == calls);
    CHECK(sl_queue_backend_info(b.sl, &info) == SL_OK && !info.pending_count);
    req.operation = cycle % 2 ? SL_QUEUE_END_EDIT : SL_QUEUE_ABORT_EDIT;
    req.text = "replacement";
    CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_OK);
    CHECK(!strcmp(b.token, "owned"));
    ack.request_id = b.request.request_id;
    snprintf(previous, sizeof(previous), "q%d", version);
    snprintf(revision, sizeof(revision), "q%d", ++version);
    snprintf(item_revision, sizeof(item_revision), "v%d", version);
    entry.revision = item_revision;
    entry.edit_held = 0;
    entry.edit_token = NULL;
    if (cycle % 2)
      entry.text = "replacement";
    change.request_id = ack.request_id;
    ack.item_revision = item_revision;
    ack.edit_token = NULL;
    CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
    CHECK(sl_queue_backend_result(b.sl, &ack) == SL_OK);
    CHECK(sl_queue_backend_info(b.sl, &info) == SL_OK && !info.pending_count);
    CHECK(sl_queue_backend_entry(b.sl, 0, &visible) == SL_OK && visible.held &&
          !visible.edit_held && !strcmp(visible.id, entry.id));
    CHECK(sl_prompt_queue_draft_info(b.sl, &draft) == SL_OK && !draft.id &&
          !strcmp(sl_buffer(b.sl), "unrelated draft"));
  }
  CHECK(b.calls == 12);
  sl_destroy(b.sl);
  close(fds[0]);
  close(fds[1]);
  return 0;
}

struct reconnect_edit {
  struct bridge bridge;
  int kind, phase, ticks;
  sl_queue_request_id_t acquisition;
};

#define RECONNECT_CHAT_PASTE 11
#define RECONNECT_EMPTY_PASTE 12

/* Cases: missing item, changed revision, lost ownership, refused/rejected sync,
 * ACK before snapshot, clear/submit a newer draft, recovered hold, stale seen,
 * a second disconnect before resolution, and a live chat paste.
 */
static int reconnect_step(sl_t *sl, struct reconnect_edit *r) {
  struct bridge *b = &r->bridge;
  sl_queue_entry_t entry;
  sl_queue_result_t ack;
  sl_queue_change_t change;
  sl_queue_backend_info_t info;
  sl_prompt_queue_entry_info_t draft;
  const char *new_draft = "newer", *typed = new_draft;
  char drain[4096];
  if (r->kind == RECONNECT_CHAT_PASTE) {
    typed = "newer\033[200~fragment";
    new_draft = "newerfragment";
  } else if (r->kind == RECONNECT_EMPTY_PASTE) {
    typed = "\033[200~";
    new_draft = "";
  }
  while (read(b->master, drain, sizeof(drain)) > 0) {
  }
  CHECK(++r->ticks < 30);
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
  memset(&entry, 0, sizeof(entry));
  entry.id = "recovered";
  entry.revision = "v2";
  entry.text = "original";
  entry.held = entry.edit_held = 1;
  entry.edit_token = "owned";
  memset(&ack, 0, sizeof(ack));
  ack.request_id = r->acquisition;
  ack.item_id = entry.id;
  ack.item_revision = entry.revision;
  ack.edit_token = entry.edit_token;
  if (!r->phase) {
    CHECK(write(b->master, "\033e", 2) == 2);
    r->phase = 1;
  } else if (r->phase == 1 && b->calls == 1) {
    CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
    r->acquisition = b->request.request_id;
    if (r->kind == 9) {
      memset(&change, 0, sizeof(change));
      change.kind = SL_QUEUE_UPSERT;
      change.previous_revision = "q0";
      change.revision = "before-disconnect";
      change.entries = &entry;
      change.count = change.total_count = 1;
      change.request_id = r->acquisition;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_DISCONNECTED;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    CHECK(write(b->master, typed, strlen(typed)) == (ssize_t)strlen(typed));
    r->phase = 2;
  } else if (r->phase == 2 && !strcmp(sl_buffer(sl), new_draft)) {
    if (r->kind >= RECONNECT_CHAT_PASTE) {
      static const char tail[] = "tail\033[201~X\r";
      /* Acceptance precedes a complete view without the old edit hold.
       * This paste belongs to chat and may still have an empty buffer. */
      CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
      CHECK(snapshot(sl, "reconnected", NULL, 0) == SL_OK);
      CHECK(write(b->master, tail, sizeof(tail) - 1) == sizeof(tail) - 1);
      r->phase = 8;
      return 0;
    }
    if (r->kind == 10) {
      CHECK(snapshot(sl, "first-reconnect", &entry, 1) == SL_OK);
      memset(&change, 0, sizeof(change));
      change.kind = SL_QUEUE_UPSERT;
      change.previous_revision = "first-reconnect";
      change.revision = "observed-while-unknown";
      change.entries = &entry;
      change.count = change.total_count = 1;
      change.request_id = r->acquisition;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      change.kind = SL_QUEUE_DISCONNECTED;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    }
    if (r->kind == 1)
      entry.revision = "changed";
    if (r->kind == 2)
      entry.edit_token = NULL;
    b->reject_sync = r->kind == 3;
    if (r->kind == 5)
      CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
    CHECK(snapshot(sl, "reconnected",
                   r->kind == 1 || r->kind == 2 || r->kind == 6 || r->kind == 7
                       ? &entry
                       : NULL,
                   r->kind == 1 || r->kind == 2 || r->kind == 6 || r->kind == 7
                       ? 1
                       : 0) == SL_OK);
    if (r->kind != 5)
      CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
    CHECK(!draft.id && b->calls == 1);
    r->phase = 3;
  } else if (r->phase == 3 && (r->kind < 5 || r->kind >= 8) && b->calls == 2) {
    CHECK(b->request.operation == SL_QUEUE_SYNCHRONIZE);
    if (r->kind != 3) {
      memset(&ack, 0, sizeof(ack));
      ack.request_id = b->request.request_id;
      if (r->kind == 4) {
        ack.status = SL_QUEUE_REJECTED;
        CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
      } else {
        if (r->kind == 1)
          entry.revision = "changed";
        if (r->kind == 2)
          entry.edit_token = NULL;
        CHECK(snapshot(sl, "reconnected",
                       r->kind == 1 || r->kind == 2 || r->kind == 8 ? &entry
                                                                    : NULL,
                       r->kind == 1 || r->kind == 2 || r->kind == 8 ? 1 : 0) ==
              SL_OK);
        CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
      }
    }
    if (r->kind == 8) {
      CHECK(!draft.id && !strcmp(sl_buffer(sl), "newer"));
      CHECK(write(b->master, "\025", 1) == 1);
      r->phase = 5;
    } else
      r->phase = 4;
  } else if (r->phase == 3 && r->kind >= 5 && r->kind < 8) {
    if (r->kind == 5) {
      CHECK(b->calls == 1);
      CHECK(write(b->master, "\025done", 5) == 5);
      r->phase = 4;
    } else {
      CHECK(!draft.id && !strcmp(sl_buffer(sl), "newer") && b->calls == 1);
      CHECK(write(b->master, r->kind == 6 ? "\025" : "\r", 1) == 1);
      r->phase = 5;
    }
  } else if (r->phase == 4 && (r->kind == 3 || r->kind == 4)) {
    /* A failed query cannot settle a known acquisition. A new complete
     * snapshot after the acknowledgement can prove the hold is gone. */
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.pending_count == 1);
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_DISCONNECTED;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    CHECK(snapshot(sl, "confirmed-missing", NULL, 0) == SL_OK);
    r->phase = 9;
  } else if (r->phase == 4 || r->phase == 9) {
    if (r->kind == 1) {
      /* The fresh snapshot confirmed a new revision of our own hold. */
      sl_queue_result_t released = {0};
      CHECK(!draft.id && !strcmp(sl_buffer(sl), "newer") && b->aborts == 1 &&
            !strcmp(b->revision, "changed") && !strcmp(b->token, "owned"));
      released.request_id = b->abort_id;
      released.item_id = entry.id;
      released.item_revision = "released";
      CHECK(sl_queue_backend_result(sl, &released) == SL_OK);
    }
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
    if (r->kind != 5) {
      CHECK(write(b->master, "\025done", 5) == 5);
      r->phase = 6;
    } else if (!strcmp(sl_buffer(sl), "done")) {
      CHECK(!draft.id);
      CHECK(sl_suspend(sl) == SL_OK);
      r->phase = 7;
    }
  } else if (r->phase == 5 && draft.id) {
    CHECK(draft.held && !strcmp(sl_buffer(sl), "original"));
    if (r->kind == 7) {
      CHECK(b->calls == 2 && b->request.operation == SL_QUEUE_OFFER &&
            !strcmp(b->text, "newer"));
      memset(&ack, 0, sizeof(ack));
      ack.request_id = b->request.request_id;
      ack.item_id = "new-draft";
      ack.item_revision = "v1";
      CHECK(sl_queue_backend_result(sl, &ack) == SL_OK);
    } else
      CHECK(b->calls == (r->kind == 8 ? 2 : 1));
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
    CHECK(sl_queue_backend_entry(sl, 0, &entry) == SL_OK && entry.held &&
          entry.edit_held && !strcmp(entry.edit_token, "owned"));
    CHECK(sl_suspend(sl) == SL_OK);
    r->phase = 7;
  } else if (r->phase == 6 && !strcmp(sl_buffer(sl), "done")) {
    CHECK(!draft.id);
    CHECK(sl_suspend(sl) == SL_OK);
    r->phase = 7;
  } else if (r->phase == 8) {
    CHECK(
        !draft.id && b->calls == 2 && b->request.operation == SL_QUEUE_OFFER &&
        !strcmp(b->text, r->kind == RECONNECT_CHAT_PASTE ? "newerfragmenttailX"
                                                         : "tailX"));
    CHECK(sl_suspend(sl) == SL_OK);
    r->phase = 7;
  }
  return 0;
}

static void reconnect_idle(sl_t *sl, void *context) {
  struct reconnect_edit *r = context;
  if (reconnect_step(sl, r)) {
    r->bridge.failed = 1;
    (void)sl_cancel(sl);
  }
}

static int reconnect_edit(int kind) {
  struct reconnect_edit r;
  struct winsize size;
  sl_queue_entry_t entry;
  sl_prompt_source_t source;
  int slave;
  memset(&r, 0, sizeof(r));
  r.kind = kind;
  fprintf(stderr, "Edit acquisition reconnect case %d\n", kind);
  memset(&size, 0, sizeof(size));
  size.ws_col = 80;
  size.ws_row = 24;
  CHECK(!openpty(&r.bridge.master, &slave, NULL, NULL, &size));
  CHECK(!fcntl(r.bridge.master, F_SETFL, O_NONBLOCK));
  CHECK(create(&r.bridge, slave, slave, kind == 7 ? 2 : 1));
  memset(&entry, 0, sizeof(entry));
  entry.id = "recovered";
  entry.revision = "v1";
  entry.text = "original";
  entry.held = 1;
  CHECK(snapshot(r.bridge.sl, "q0", &entry, 1) == SL_OK);
  CHECK(sl_set_idle_callback(r.bridge.sl, reconnect_idle, &r) == SL_OK);
  CHECK(!sl_next_prompt(r.bridge.sl, "> ", &source));
  CHECK(!r.bridge.failed && r.phase == 7 &&
        sl_last_readline_status(r.bridge.sl) == SL_READLINE_SUSPENDED);
  sl_destroy(r.bridge.sl);
  close(r.bridge.master);
  close(slave);
  return 0;
}

struct stop_fixture {
  struct bridge b;
  int phase, ticks, kind;
};
static int stop_step(sl_t *sl, struct stop_fixture *f) {
  sl_prompt_queue_entry_info_t draft;
  sl_queue_entry_t entry;
  sl_queue_change_t change;
  sl_queue_result_t result;
  char drain[2048];
  while (read(f->b.master, drain, sizeof(drain)) > 0) {
  }
  CHECK(++f->ticks < 30);
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
  if (!f->phase) {
    CHECK(write(f->b.master, "\033e", 2) == 2);
    f->phase = 1;
  } else if (f->phase == 1 && f->b.calls == 1) {
    CHECK(f->b.request.operation == SL_QUEUE_BEGIN_EDIT);
    memset(&entry, 0, sizeof(entry));
    entry.id = "owned";
    entry.revision = "v2";
    entry.text = "original";
    entry.held = entry.edit_held = 1;
    entry.edit_token = "token";
    memset(&change, 0, sizeof(change));
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = "q0";
    change.revision = "q1";
    change.entries = &entry;
    change.count = change.total_count = 1;
    change.request_id = f->b.request.request_id;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    memset(&result, 0, sizeof(result));
    result.request_id = change.request_id;
    result.item_id = entry.id;
    result.item_revision = entry.revision;
    result.edit_token = entry.edit_token;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    f->phase = 2;
  } else if (f->phase == 2 && draft.id) {
    const char *key = f->kind == 2                   ? "\033"
                      : f->kind == 1 || f->kind == 3 ? "\024"
                                                     : "\003";
    CHECK(draft.held && !strcmp(sl_buffer(sl), "original"));
    f->b.local_id = draft.id;
    CHECK(write(f->b.master, key, 1) == 1);
    f->phase = 3;
  }
  return 0;
}
static void stop_idle(sl_t *sl, void *context) {
  struct stop_fixture *f = context;
  if (stop_step(sl, f)) {
    f->b.failed = 1;
    (void)sl_cancel(sl);
  }
}
static int stop_key(sl_t *sl, sl_key_t key, void *context,
                    sl_key_action_t *action) {
  struct stop_fixture *f = context;
  (void)key;
  *action = f->kind == 1 ? SL_KEY_ACTION_INTERRUPT : SL_KEY_ACTION_CANCEL;
  if (f->kind == 3) {
    *action = SL_KEY_ACTION_HANDLED;
    return sl_cancel(sl);
  }
  return SL_OK;
}
static int stopped_edit(int native, int kind) {
  struct stop_fixture f;
  struct winsize size = {24, 80, 0, 0};
  struct sigaction action, previous;
  sl_queue_entry_t entry, observed;
  sl_queue_pending_info_t pending;
  sl_queue_backend_info_t info;
  sl_prompt_queue_entry_info_t draft;
  sl_queue_result_t result;
  sl_queue_change_t change;
  int slave, stopped, calls;
  memset(&f, 0, sizeof(f));
  f.kind = kind;
  f.b.reject_abort = kind == 4;
  CHECK(!openpty(&f.b.master, &slave, NULL, NULL, &size));
  CHECK(!fcntl(f.b.master, F_SETFL, O_NONBLOCK));
  CHECK(create(&f.b, slave, slave, 1));
  memset(&entry, 0, sizeof(entry));
  entry.id = "owned";
  entry.revision = "v1";
  entry.text = "original";
  entry.held = 1;
  CHECK(snapshot(f.b.sl, "q0", &entry, 1) == SL_OK);
  CHECK(sl_set_idle_callback(f.b.sl, stop_idle, &f) == SL_OK);
  CHECK(sl_bind_key(f.b.sl, SL_KEY_CTRL_T, stop_key, &f) == SL_OK);
  CHECK(sl_bind_key(f.b.sl, SL_KEY_ESCAPE, stop_key, &f) == SL_OK);
  memset(&action, 0, sizeof(action));
  action.sa_handler = stop_signal;
  sigemptyset(&action.sa_mask);
  CHECK(!sigaction(SIGINT, &action, &previous));
  stop_signals = 0;
  if (native)
    CHECK(sl_output_stream_begin(f.b.sl) == SL_OK);
  CHECK(!sl_readline(f.b.sl, "> "));
  CHECK(!sigaction(SIGINT, &previous, NULL));
  CHECK(!f.b.failed && f.phase == 3);
  CHECK(sl_last_readline_status(f.b.sl) == (kind == 2 || kind == 3
                                                ? SL_READLINE_CANCELLED
                                                : SL_READLINE_INTERRUPTED));
  CHECK(stop_signals == (kind == 2 || kind == 3 ? 0 : 1));
  CHECK(f.b.stops == 1 && f.b.aborts == 1 && f.b.stop_order < f.b.abort_order);
  CHECK(sl_queue_backend_info(f.b.sl, &info) == SL_OK &&
        info.pending_count == (kind == 4 ? 1u : 2u));
  CHECK(sl_queue_backend_pending(f.b.sl, 0, &pending) == SL_OK &&
        pending.request.operation == SL_QUEUE_STOP && pending.pending);
  CHECK(sl_prompt_queue_draft_info(f.b.sl, &draft) == SL_OK &&
        draft.id == (kind == 4 ? f.b.local_id : 0));
  CHECK(sl_queue_backend_entry(f.b.sl, 0, &observed) == SL_OK &&
        observed.held && observed.edit_held &&
        !strcmp(observed.edit_token, "token"));
  /* Handoffs/ACKs do not manufacture accepted state. Only the owner update
   * may release the edit hold, and it must retain both STOP and approval. */
  CHECK(sl_get_prompt_queue_stopped(f.b.sl, &stopped) == SL_OK && !stopped);
  memset(&result, 0, sizeof(result));
  result.request_id = f.b.stop_id;
  CHECK(sl_queue_backend_result(f.b.sl, &result) == SL_OK);
  if (kind != 4) {
    result.request_id = f.b.abort_id;
    result.item_id = "owned";
    result.item_revision = "v3";
    CHECK(sl_queue_backend_result(f.b.sl, &result) == SL_OK);
  }
  entry.revision = kind == 4 ? "v2" : "v3";
  entry.edit_held = kind == 4;
  entry.edit_token = kind == 4 ? "token" : NULL;
  entry.stopped = 1;
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.entries = &entry;
  change.count = change.total_count = 1;
  change.stopped = 1;
  CHECK(sl_queue_backend_update(f.b.sl, &change) == SL_OK);
  CHECK(sl_get_prompt_queue_stopped(f.b.sl, &stopped) == SL_OK && stopped);
  CHECK(sl_queue_backend_entry(f.b.sl, 0, &observed) == SL_OK &&
        observed.held && observed.stopped &&
        observed.edit_held == (kind == 4) &&
        !strcmp(observed.text, "original"));
  CHECK(sl_queue_backend_info(f.b.sl, &info) == SL_OK && !info.pending_count);
  calls = f.b.calls;
  sl_destroy(f.b.sl);
  CHECK(f.b.calls == calls && f.b.detached == 1);
  close(f.b.master);
  close(slave);
  return 0;
}

static void cancel_acquisition(sl_t *sl, void *context) {
  (void)context;
  (void)sl_cancel(sl);
}

static int pump_until_idle(sl_t *sl) {
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(!*sl_buffer(sl));
  return 0;
}

static void replace_draft_and_reject(sl_t *sl, void *context) {
  struct target_input *input = context;
  struct bridge *b = &input->bridge;
  if (!b->stage++) {
    sl_queue_result_t rejected = {0};
    rejected.request_id = input->pending_offer;
    rejected.status = SL_QUEUE_REJECTED;
    if (sl_set_buffer(sl, "new draft") == SL_OK &&
        sl_queue_backend_result(sl, &rejected) == SL_OK)
      return;
    b->failed = 1;
  }
  (void)sl_suspend(sl);
}

static int rejected_edit_input(int paste) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_request_t offer = {0};
  sl_queue_result_t rejected = {0};
  const char *chat = paste == 2 ? "new draft" : "";
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, paste ? EDIT_FOCUSED : EDIT_INLINE,
                            2));
  sl = b->sl;
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  rejected.request_id = b->request.request_id;
  rejected.status = SL_QUEUE_REJECTED;
  offer.operation = SL_QUEUE_OFFER;
  offer.text = "unrelated";
  CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!read_target_burst(&input, paste ? "\033[200~addendum" : "addendum\r"));
  CHECK(b->calls == 2 && !*sl_buffer(sl));
  if (paste == 2) {
    b->stage = 0;
    input.pending_offer = rejected.request_id;
    CHECK(sl_set_idle_callback(sl, replace_draft_and_reject, &input) == SL_OK);
  } else {
    CHECK(sl_queue_backend_result(sl, &rejected) == SL_OK);
  }
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED && !b->failed &&
        !strcmp(sl_buffer(sl), chat));
  if (paste == 2) {
    input.pending_offer = 0;
    CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  }
  if (paste)
    CHECK(!read_target_burst(&input, "tail\r\033[201~") &&
          !strcmp(sl_buffer(sl), chat));
  CHECK(b->calls == 2);
  CHECK(!read_target_burst(&input, "fresh\r"));
  CHECK(b->calls == 3 && b->request.operation == SL_QUEUE_OFFER &&
        !strcmp(b->text, paste == 2 ? "new draftfresh" : "fresh"));
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int reject_during_utf8(sl_t *sl, const sl_watch_event_t *event,
                              void *context) {
  struct bridge *b = context;
  sl_queue_result_t rejected = {0};
  char step;
  CHECK(read(event->fd, &step, 1) == 1);
  if (step == '1') {
    CHECK(write(b->master, "\303", 1) == 1);
    CHECK(write(b->signal[1], "2", 1) == 1);
  } else {
    rejected.request_id = b->request.request_id;
    rejected.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &rejected) == SL_OK);
    CHECK(write(b->master, "\251", 1) == 1);
  }
  return SL_OK;
}

static int pass_utf8_key(sl_t *sl, sl_key_t key, void *context,
                         sl_key_action_t *action) {
  int *calls = context;
  (void)sl;
  (void)key;
  ++*calls;
  *action = SL_KEY_ACTION_PASS;
  return SL_OK;
}

static void finish_utf8_test(sl_t *sl, void *context) {
  struct bridge *b = context;
  if (++b->stage > 4)
    (void)sl_suspend(sl);
}

static int rejected_edit_utf8(int bound) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_watch_id_t watch;
  sl_t *sl;
  int slave, binding_calls = 0;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, EDIT_INLINE, 2));
  sl = b->sl;
  if (bound)
    CHECK(sl_bind_key(sl, (sl_key_t)0xc3, pass_utf8_key, &binding_calls) ==
          SL_OK);
  CHECK(!pipe(b->signal));
  CHECK(sl_watch_add(sl, b->signal[0], SL_WATCH_READ, reject_during_utf8, b,
                     &watch) == SL_OK);
  b->stage = 0;
  CHECK(sl_set_idle_callback(sl, finish_utf8_test, b) == SL_OK);
  CHECK(write(b->signal[1], "1", 1) == 1);
  CHECK(!pump_until_idle(sl));
  CHECK(b->calls == 1 && binding_calls == bound);
  sl_destroy(sl);
  close(b->signal[0]);
  close(b->signal[1]);
  close(b->master);
  close(slave);
  return 0;
}

struct edit_paste_test {
  struct target_input input;
  int slave;
};

static void finish_edit_paste_test(sl_t *sl, void *context) {
  struct edit_paste_test *test = context;
  struct bridge *b = &test->input.bridge;
  int remaining;
  if (b->stage) {
    if (ioctl(test->slave, FIONREAD, &remaining) < 0) {
      b->failed = 1;
      (void)sl_suspend(sl);
      return;
    }
    if (remaining)
      return;
  }
  target_idle(sl, &test->input);
}

static int refused_edit_paste(void) {
  struct edit_paste_test test = {0};
  struct bridge *b = &test.input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t row = {0};
  sl_queue_request_t request = {0};
  sl_queue_result_t result = {0};
  sl_t *sl;
  CHECK(!openpty(&b->master, &test.slave, NULL, NULL, &size));
  sl = create(b, test.slave, test.slave, 4);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  row.id = "item";
  row.revision = "v1";
  row.text = "original";
  CHECK(snapshot(sl, "q1", &row, 1) == SL_OK);
  CHECK(sl_set_idle_callback(sl, finish_edit_paste_test, &test) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  request.operation = SL_QUEUE_SET_INTENT;
  request.item_id = row.id;
  CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  CHECK(!read_target_burst(&test.input, "\033e\033[200~prefix") &&
        b->calls == 1);
  result.status = SL_QUEUE_REJECTED;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  b->edit_case = DISCARD_HOLD_REFUSED;
  CHECK(!pump_until_idle(sl) && b->calls == 2 &&
        b->request.operation == SL_QUEUE_BEGIN_EDIT);
  CHECK(!read_target_burst(&test.input, "tail\r\033[201~Z"));
  CHECK(b->calls == 2 && !strcmp(sl_buffer(sl), "Z"));
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(test.slave);
  return 0;
}

static int failed_edit_behind_form(int withdraw) {
  static const sl_form_request_t question = {
      "confirm", "Service", "Confirm?", NULL, 0, NULL, 0};
  struct edit_paste_test test = {0};
  struct bridge *b = &test.input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_result_t result = {0};
  sl_form_t *form;
  sl_t *sl;
  int answers = 0;
  CHECK(!openpty(&b->master, &test.slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&test.input, test.slave, EDIT_QUEUED, 4));
  sl = b->sl;
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  CHECK(sl_form_open(sl, &question, record_form, NULL, &answers, &form) ==
        SL_OK);
  CHECK(sl_set_idle_callback(sl, finish_edit_paste_test, &test) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!read_target_burst(&test.input, "Z\r\033a"));
  CHECK(b->calls == 1 && !answers && !*sl_buffer(sl));

  if (withdraw) {
    sl_queue_request_t request = {0};
    CHECK(!grant_review_edit(sl, b, 1));
    request.operation = SL_QUEUE_WITHDRAW;
    request.item_id = result.item_id = "item";
    result.item_revision = "v2";
    CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  } else {
    result.request_id = b->request.request_id;
    result.status = SL_QUEUE_REJECTED;
  }
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(!read_target_burst(&test.input, "x"));
  CHECK(b->calls == 1 + withdraw && answers == 1 && !*sl_buffer(sl));
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_form_close(form);
  sl_destroy(sl);
  close(b->master);
  close(test.slave);
  return 0;
}

static int evict_from_older_snapshot(int complete) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t row = {0};
  sl_queue_request_t sync = {0};
  sl_queue_result_t result = {0}, older = {0}, stop = {0};
  sl_queue_change_t update = {0};
  sl_queue_backend_info_t info;
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 1);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  row.id = "item";
  row.revision = "v1";
  row.text = "original";
  CHECK(snapshot(sl, "q1", &row, 1) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  sync.operation = SL_QUEUE_SYNCHRONIZE;
  CHECK(sl_queue_backend_request(sl, &sync, &older.request_id) == SL_OK);
  CHECK(!read_target_burst(&input, "\033e"));
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  result.request_id = b->request.request_id;
  CHECK(sl_set_idle_callback(sl, cancel_acquisition, NULL) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && b->stops == 1);
  stop.request_id = b->stop_id;
  CHECK(sl_queue_backend_result(sl, &stop) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);

  row.edit_held = 1;
  row.revision = "v2";
  row.edit_token = "owned";
  update.kind = SL_QUEUE_UPSERT;
  update.previous_revision = "q1";
  update.revision = "q2";
  update.entries = &row;
  update.count = update.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  update.kind = SL_QUEUE_SNAPSHOT;
  update.previous_revision = NULL;
  update.revision = "q3";
  update.entries = NULL;
  update.count = 0;
  update.total_count = !complete;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &older) == SL_OK);
  result.item_id = row.id;
  result.item_revision = row.revision;
  result.edit_token = row.edit_token;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  b->reject_sync = 1;
  CHECK(!pump_until_idle(sl) && b->calls == 4 &&
        b->request.operation == SL_QUEUE_SYNCHRONIZE);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.pending_count == 1);

  update.kind = SL_QUEUE_UPSERT;
  update.previous_revision = "q3";
  update.revision = "q4";
  update.entries = &row;
  update.count = update.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  CHECK(!pump_until_idle(sl) && b->calls == 5 && b->aborts == 1 &&
        !strcmp(b->token, "owned"));
  result.request_id = b->abort_id;
  result.item_revision = "v3";
  result.edit_token = NULL;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int withdraw_inline_during_read(sl_t *sl, const sl_watch_event_t *event,
                                       void *context) {
  struct bridge *b = context;
  sl_queue_request_t request = {0};
  sl_queue_result_t result = {0};
  char wake;
  CHECK(read(event->fd, &wake, 1) == 1);
  request.operation = SL_QUEUE_WITHDRAW;
  request.item_id = result.item_id = "held";
  result.item_revision = "v1";
  CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(write(b->master, "\014\033e", 3) == 3);
  return SL_OK;
}

static int withdrawn_inline_edit(void) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t rows[2] = {{0}};
  sl_watch_id_t watch;
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 4);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  rows[0].id = "held";
  rows[0].revision = "v1";
  rows[0].text = "approval";
  rows[0].held = 1;
  rows[1].id = "queued";
  rows[1].revision = "v1";
  rows[1].text = "another item";
  CHECK(snapshot(sl, "q1", rows, 2) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!read_target_burst(&input, "\033a"));
  CHECK(!pipe(b->signal));
  CHECK(sl_watch_add(sl, b->signal[0], SL_WATCH_READ,
                     withdraw_inline_during_read, b, &watch) == SL_OK);
  CHECK(write(b->signal[1], "w", 1) == 1);
  CHECK(!pump_until_idle(sl));
  CHECK(b->calls == 1 && b->request.operation == SL_QUEUE_WITHDRAW);
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->signal[0]);
  close(b->signal[1]);
  close(b->master);
  close(slave);
  return 0;
}

static int edit_after_offer_state(int reject_sync) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t row = {0};
  sl_queue_request_t request = {0};
  sl_queue_result_t offer = {0}, edit = {0}, sync = {0};
  sl_queue_change_t update = {0};
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 4);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  CHECK(snapshot(sl, "q1", NULL, 0) == SL_OK);
  request.operation = SL_QUEUE_OFFER;
  request.text = "original";
  CHECK(sl_queue_backend_request(sl, &request, &offer.request_id) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!read_target_burst(&input, "\033e!\r") && b->calls == 1);
  update.kind = SL_QUEUE_STATE;
  update.previous_revision = "q1";
  update.revision = "q2";
  update.request_id = offer.request_id;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  offer.item_id = row.id = "offered";
  offer.item_revision = row.revision = "v1";
  CHECK(sl_queue_backend_result(sl, &offer) == SL_OK);
  CHECK(!pump_until_idle(sl) && b->calls == 2 &&
        b->request.operation == SL_QUEUE_SYNCHRONIZE);
  if (reject_sync) {
    sync.request_id = b->request.request_id;
    sync.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
  }

  row.text = request.text;
  update.kind = SL_QUEUE_UPSERT;
  update.previous_revision = "q2";
  update.revision = "q3";
  update.request_id = 0;
  update.entries = &row;
  update.count = update.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  CHECK(!pump_until_idle(sl));
  if (reject_sync) {
    CHECK(b->calls == 2);
  } else {
    CHECK(b->calls == 3 && b->request.operation == SL_QUEUE_BEGIN_EDIT);
    edit.request_id = b->request.request_id;
    edit.item_id = row.id;
    edit.item_revision = row.revision = "v2";
    edit.edit_token = row.edit_token = "owned";
    row.edit_held = 1;
    update.previous_revision = "q3";
    update.revision = "q4";
    CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &edit) == SL_OK);
    CHECK(!pump_until_idle(sl) && b->calls == 4 &&
          b->request.operation == SL_QUEUE_END_EDIT &&
          !strcmp(b->id, "offered") && !strcmp(b->text, "original!"));
  }
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int dismiss_review_before_alt_answer(void) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t row = {0};
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 2);
  CHECK(sl);
  row.id = "held";
  row.revision = "v1";
  row.text = "approval";
  row.held = 1;
  CHECK(snapshot(sl, "q1", &row, 1) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(!read_target_burst(&input, "draft\033a\033\033yZ"));
  CHECK(b->calls == 0 && !strcmp(sl_buffer(sl), "draftZ"));
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int withdraw_before_offer_ack(int edit, int retry_edit) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t row = {0};
  sl_queue_request_t request = {0};
  sl_queue_result_t offer = {0}, withdrawal = {0};
  sl_queue_change_t update = {0};
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  sl = create(b, slave, slave, 4);
  CHECK(sl && sl_set_prompt_queue_profile(
                  sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) == SL_OK);
  CHECK(snapshot(sl, "q1", NULL, 0) == SL_OK);
  request.operation = SL_QUEUE_OFFER;
  request.text = row.text = "original";
  CHECK(sl_queue_backend_request(sl, &request, &offer.request_id) == SL_OK);
  offer.item_id = row.id = "item";
  offer.item_revision = row.revision = "v1";
  update.kind = SL_QUEUE_UPSERT;
  update.previous_revision = "q1";
  update.revision = "q2";
  update.request_id = offer.request_id;
  update.entries = &row;
  update.count = update.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!read_target_burst(&input, edit ? "\033eZ\r" : "\033\r"));
  CHECK(b->calls == 1);
  request.operation = SL_QUEUE_WITHDRAW;
  request.text = NULL;
  request.item_id = withdrawal.item_id = row.id;
  withdrawal.item_revision = row.revision;
  CHECK(sl_queue_backend_request(sl, &request, &withdrawal.request_id) ==
        SL_OK);
  CHECK(sl_queue_backend_result(sl, &withdrawal) == SL_OK);
  /* The replacement returns before the original offer is acknowledged. */
  row.revision = "v2";
  row.text = "replacement";
  update.previous_revision = "q2";
  update.revision = "q3";
  update.request_id = 0;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  if (retry_edit)
    CHECK(!read_target_burst(&input, "\033e"));
  CHECK(sl_queue_backend_result(sl, &offer) == SL_OK);
  CHECK(!pump_until_idle(sl));
  CHECK(b->calls == 2 + retry_edit);
  if (retry_edit) {
    sl_queue_result_t hold = {0};
    CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT &&
          !strcmp(b->revision, "v2"));
    hold.request_id = b->request.request_id;
    hold.item_id = row.id;
    hold.item_revision = row.revision = "v3";
    hold.edit_token = row.edit_token = "owned";
    row.edit_held = 1;
    update.previous_revision = "q3";
    update.revision = "q4";
    CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &hold) == SL_OK);
    CHECK(!sl_readline(sl, "> ") &&
          sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
    CHECK(b->calls == 3 && !strcmp(sl_buffer(sl), "replacement"));
  }
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

enum edit_order { LATE_RESULT, EARLY_RESULT, QUEUED_SHORTCUT, UNKNOWN_RESULT };

static int edit_during_recovery(enum edit_order order) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t rows[2] = {{0}};
  sl_queue_result_t older = {0}, newer = {0}, sync = {0};
  sl_queue_change_t update = {0};
  const char *before_newer = "q2";
  sl_t *sl;
  int slave;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, EDIT_QUEUED, 4));
  sl = b->sl;
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  older.request_id = b->request.request_id;
  older.item_id = rows[0].id = "item";
  older.item_revision = rows[0].revision = "v2";
  older.edit_token = rows[0].edit_token = "older-token";
  rows[0].text = "older";
  rows[0].edit_held = 1;
  rows[1].id = "newer";
  rows[1].revision = "v1";
  rows[1].text = "newer";
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  if (order == UNKNOWN_RESULT) {
    older.status = SL_QUEUE_UNKNOWN;
    CHECK(sl_queue_backend_result(sl, &older) == SL_OK);
    update.kind = SL_QUEUE_UPSERT;
    update.previous_revision = "q1";
    update.revision = before_newer;
    update.entries = rows + 1;
    update.index = 1;
    update.count = 1;
    update.total_count = 2;
    CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  } else {
    update.kind = SL_QUEUE_DISCONNECTED;
    CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
    CHECK(snapshot(sl, before_newer, order == QUEUED_SHORTCUT ? rows : rows + 1,
                   order == QUEUED_SHORTCUT ? 2 : 1) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &older) == SL_OK);
    if (order == QUEUED_SHORTCUT) {
      sl_queue_request_t withdrawal = {0};
      withdrawal.operation = SL_QUEUE_WITHDRAW;
      withdrawal.item_id = rows[0].id;
      CHECK(sl_queue_backend_request(sl, &withdrawal, &sync.request_id) ==
            SL_OK);
    } else {
      CHECK(!pump_until_idle(sl) &&
            b->request.operation == SL_QUEUE_SYNCHRONIZE);
      sync.request_id = b->request.request_id;
    }
  }

  CHECK(!read_target_burst(&input, "\033e-B\r"));
  if (order == QUEUED_SHORTCUT) {
    CHECK(b->calls == 2 && b->request.operation == SL_QUEUE_WITHDRAW);
    sync.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
    CHECK(!pump_until_idle(sl));
  }
  CHECK(b->calls == (order == UNKNOWN_RESULT ? 2 : 3) &&
        b->request.operation == SL_QUEUE_BEGIN_EDIT && !strcmp(b->id, "newer"));
  newer.request_id = b->request.request_id;
  newer.item_id = rows[1].id;
  newer.item_revision = "v2";
  newer.edit_token = "newer-token";
  if (order == EARLY_RESULT)
    CHECK(sl_queue_backend_result(sl, &newer) == SL_OK);
  if (order == UNKNOWN_RESULT) {
    older.status = SL_QUEUE_REJECTED;
    CHECK(sl_queue_backend_result(sl, &older) == SL_OK);
  } else if (order != QUEUED_SHORTCUT) {
    /* The recovery query predates the newer edit and its hold. */
    before_newer = "q3";
    CHECK(snapshot(sl, before_newer, rows, 2) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
  }
  CHECK(!pump_until_idle(sl));

  update.kind = SL_QUEUE_UPSERT;
  update.previous_revision = before_newer;
  update.revision = "q4";
  update.entries = rows + 1;
  update.count = 1;
  update.index = 1;
  update.total_count = 2;
  rows[1].revision = newer.item_revision;
  rows[1].edit_token = newer.edit_token;
  rows[1].edit_held = 1;
  CHECK(sl_queue_backend_update(sl, &update) == SL_OK);
  if (order != EARLY_RESULT)
    CHECK(sl_queue_backend_result(sl, &newer) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && !b->failed &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(b->request.operation == SL_QUEUE_END_EDIT && !strcmp(b->id, "newer") &&
        !strcmp(b->text, "newer-B"));
  CHECK(sl_output_stream_end(sl) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

enum acquisition_withdrawal {
  WITHDRAW_REJECTS_EDIT,
  WITHDRAW_ACCEPTS_EDIT,
  WITHDRAW_DURING_EDIT_PASTE,
  WITHDRAW_REMOVES_EDIT_FIRST,
  WITHDRAW_FIFO_CHANGED
};

static int withdraw_after_acquisition(enum acquisition_withdrawal order) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_result_t result = {0};
  sl_queue_request_t request = {0};
  sl_queue_backend_info_t info;
  sl_prompt_queue_entry_info_t draft;
  int slave;
  int fifo_changed = order == WITHDRAW_FIFO_CHANGED;
  int accepted = order != WITHDRAW_REJECTS_EDIT && !fifo_changed;
  sl_t *sl;

  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, EDIT_INLINE, 2));
  sl = b->sl;
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  result.request_id = b->request.request_id;
  result.item_id = entry.id = "item";
  result.item_revision = entry.revision = "v2";
  result.edit_token = entry.edit_token = "owned";
  entry.text = "original";
  entry.edit_held = entry.held = 1;
  change.kind = SL_QUEUE_UPSERT;
  change.previous_revision = "q1";
  change.revision = "q2";
  change.entries = &entry;
  change.count = change.total_count = 1;
  CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  request.operation = SL_QUEUE_WITHDRAW;
  request.item_id = entry.id;
  CHECK(sl_queue_backend_request(sl, &request, &result.request_id) == SL_OK);
  if (order >= WITHDRAW_DURING_EDIT_PASTE) {
    b->stage = 0;
    input.keys = fifo_changed                          ? "blocked\r"
                 : order == WITHDRAW_DURING_EDIT_PASTE ? "\033[200~"
                                                       : "D";
  }
  CHECK(!pump_until_idle(sl));
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK && !draft.id);
  if (order == WITHDRAW_REMOVES_EDIT_FIRST) {
    change.kind = SL_QUEUE_REMOVE;
    change.previous_revision = "q2";
    change.revision = "q3";
    change.request_id = result.request_id;
    change.item_id = entry.id;
    change.entries = NULL;
    change.count = change.total_count = 0;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    CHECK(!pump_until_idle(sl));
  }
  if (fifo_changed) {
    sl_queue_entry_t earlier = {0};
    earlier.id = "earlier";
    earlier.revision = "v1";
    earlier.text = "earlier";
    earlier.held = 1;
    change.previous_revision = "q2";
    change.revision = "q3";
    change.entries = &earlier;
    change.total_count = 2;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
  }
  result.status = accepted ? SL_QUEUE_ACCEPTED : SL_QUEUE_REJECTED;
  result.item_revision = "v2";
  result.edit_token = NULL;
  CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  CHECK(sl_prompt_queue_draft_info(sl, &draft) == SL_OK);
  CHECK(accepted || fifo_changed
            ? !draft.id && !*sl_buffer(sl)
            : draft.id && !strcmp(sl_buffer(sl), "original"));
  if (fifo_changed) {
    CHECK(b->aborts == 1 && !strcmp(b->id, "item") &&
          !strcmp(b->token, "owned"));
    result.request_id = b->abort_id;
    result.status = SL_QUEUE_ACCEPTED;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
  }
  if (order == WITHDRAW_DURING_EDIT_PASTE) {
    b->stage = 0;
    input.keys = "tail\r\033[201~";
    CHECK(!pump_until_idle(sl));
  }
  if (order >= WITHDRAW_DURING_EDIT_PASTE) {
    b->stage = 0;
    input.keys = "Z";
    CHECK(!sl_readline(sl, "> ") &&
          sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
    CHECK(!strcmp(sl_buffer(sl), "Z"));
  }
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  CHECK(b->calls == 2 + fifo_changed && b->aborts == fifo_changed);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

enum cleanup_case {
  EVICT_AFTER_SYNC,
  EVICT_BEFORE_SYNC_ACK,
  COMPLETE_AFTER_REFUSAL,
  COMPLETE_AFTER_REJECTION,
  REJECT_AFTER_DELTA,
  REJECT_BEFORE_DELTA,
  REJECT_SYNC,
  RELEASE_OLDER_SNAPSHOT,
  CLEANUP_BUDGET,
  WITHDRAW_RELEASE,
  SUPERSEDED_INPUT,
  LATE_HOLD_AFTER_SYNC_REFUSAL,
  LATE_HOLD_AFTER_SYNC_REJECTION,
  TOKEN_REPLACED,
  HOLD_RELEASED,
  LATE_HOLD_AFTER_GAP_REFUSAL
};

enum eviction_order {
  NO_EVICTION,
  EVICT_BEFORE_REJECTION,
  EVICT_AFTER_REJECTION
};

static int cleanup_capacity(enum cleanup_case scenario,
                            enum eviction_order order) {
  struct target_input input = {0};
  struct bridge *b = &input.bridge;
  struct winsize size = {24, 80, 0, 0};
  sl_queue_entry_t entry = {0};
  sl_queue_change_t change = {0};
  sl_queue_result_t acquired = {0}, sync = {0}, abort_result = {0};
  sl_queue_request_t offer = {0};
  sl_queue_backend_info_t info;
  int completes = scenario == COMPLETE_AFTER_REFUSAL ||
                  scenario == COMPLETE_AFTER_REJECTION;
  int late_hold = scenario == LATE_HOLD_AFTER_SYNC_REFUSAL ||
                  scenario == LATE_HOLD_AFTER_SYNC_REJECTION ||
                  scenario == LATE_HOLD_AFTER_GAP_REFUSAL;
  int slave;
  sl_t *sl;
  if (scenario == CLEANUP_BUDGET || scenario == WITHDRAW_RELEASE)
    b->mirror_limit = 1;
  CHECK(!openpty(&b->master, &slave, NULL, NULL, &size));
  CHECK(!read_edit_shortcut(&input, slave, EDIT_INLINE, 1));
  sl = b->sl;
  CHECK(b->request.operation == SL_QUEUE_BEGIN_EDIT);
  acquired.request_id = b->request.request_id;
  acquired.item_id = entry.id = "item";
  acquired.item_revision = entry.revision = "v2";
  acquired.edit_token = entry.edit_token = "owned";
  if (scenario == SUPERSEDED_INPUT || late_hold) {
    CHECK(sl_output_stream_begin(sl) == SL_OK);
    CHECK(!read_target_burst(&input, "tail\r"));
    CHECK(!pump_until_idle(sl) && b->calls == 1);
  }
  entry.text = "original";
  entry.edit_held = entry.held = 1;
  change.entries = &entry;
  change.count = change.total_count = 1;
  if (late_hold) {
    b->reject_sync = scenario != LATE_HOLD_AFTER_SYNC_REJECTION;
    CHECK(sl_queue_backend_result(sl, &acquired) == SL_OK);
    if (scenario == LATE_HOLD_AFTER_GAP_REFUSAL) {
      sl_queue_change_t gap = {0};
      gap.kind = SL_QUEUE_STATE;
      gap.previous_revision = "missed";
      gap.revision = "after-gap";
      CHECK(sl_queue_backend_update(sl, &gap) == SL_ERROR_CONFLICT);
    }
    CHECK(!pump_until_idle(sl) && b->calls == 2 &&
          b->request.operation == SL_QUEUE_SYNCHRONIZE);
    if (!b->reject_sync) {
      sync.request_id = b->request.request_id;
      sync.status = SL_QUEUE_REJECTED;
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
    }
    CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.pending_count == 1);
    change.kind = scenario == LATE_HOLD_AFTER_GAP_REFUSAL ? SL_QUEUE_SNAPSHOT
                                                          : SL_QUEUE_UPSERT;
    change.previous_revision = "q1";
    change.revision = "q2";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    CHECK(!pump_until_idle(sl) && b->calls == 3 && b->aborts == 1 &&
          !strcmp(b->revision, "v2"));
  } else if (scenario == EVICT_AFTER_SYNC ||
             scenario == EVICT_BEFORE_SYNC_ACK || completes) {
    sl_queue_result_t stop = {0};
    CHECK(sl_set_idle_callback(sl, cancel_acquisition, NULL) == SL_OK);
    CHECK(!sl_readline(sl, "> ") && b->stops == 1);
    stop.request_id = b->stop_id;
    CHECK(sl_queue_backend_result(sl, &stop) == SL_OK);
    CHECK(sl_set_idle_callback(sl, target_idle, &input) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &acquired) == SL_OK);
    CHECK(!pump_until_idle(sl) && b->request.operation == SL_QUEUE_SYNCHRONIZE);
    sync.request_id = b->request.request_id;
    CHECK(snapshot(sl, "q2", &entry, 1) == SL_OK);
    if (scenario != EVICT_BEFORE_SYNC_ACK)
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
    /* A partial window loses the confirmed hold before the next pump. */
    change.kind = SL_QUEUE_REMOVE;
    change.previous_revision = "q2";
    change.revision = "q3";
    change.item_id = entry.id;
    change.entries = NULL;
    change.count = 0;
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    if (scenario == EVICT_BEFORE_SYNC_ACK) {
      CHECK(!pump_until_idle(sl) && b->calls == 3);
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
    }
    b->reject_sync = scenario == COMPLETE_AFTER_REFUSAL;
    CHECK(!pump_until_idle(sl) &&
          b->request.operation == SL_QUEUE_SYNCHRONIZE &&
          b->request.request_id != sync.request_id);
    sync.request_id = b->request.request_id;
    if (scenario == COMPLETE_AFTER_REJECTION)
      sync.status = SL_QUEUE_REJECTED;
    if (!b->reject_sync)
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
    if (completes) {
      sl_queue_change_t state = {0};
      CHECK(!pump_until_idle(sl));
      CHECK(sl_queue_backend_info(sl, &info) == SL_OK && info.synchronized &&
            info.pending_count == 1 && !info.visible_count &&
            info.total_count == 1);
      /* Only the count changes. The missing item is now definitively gone. */
      state.kind = SL_QUEUE_STATE;
      state.previous_revision = "q3";
      state.revision = "q4";
      CHECK(sl_queue_backend_update(sl, &state) == SL_OK);
      if (scenario == COMPLETE_AFTER_REJECTION) {
        /* A later update can widen the window gap before the next pump. */
        state.previous_revision = "q4";
        state.revision = "q5";
        state.total_count = 1;
        CHECK(sl_queue_backend_update(sl, &state) == SL_OK);
      }
      CHECK(!pump_until_idle(sl) && !b->aborts && b->calls == 4);
    } else {
      CHECK(snapshot(sl, "q4", &entry, 1) == SL_OK);
      CHECK(!pump_until_idle(sl) && b->aborts == 1 &&
            !strcmp(b->revision, "v2"));
    }
  } else {
    change.kind = SL_QUEUE_UPSERT;
    change.previous_revision = "q1";
    change.revision = "q2";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    entry.held = 0;
    entry.revision = "v3";
    change.previous_revision = "q2";
    change.revision = "q3";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &acquired) == SL_OK);
    if (scenario == RELEASE_OLDER_SNAPSHOT) {
      sl_queue_request_t request = {0};
      request.operation = SL_QUEUE_SYNCHRONIZE;
      CHECK(sl_queue_backend_request(sl, &request, &sync.request_id) == SL_OK);
    }
    CHECK(!pump_until_idle(sl) && b->aborts == 1 && !strcmp(b->revision, "v3"));
    abort_result.request_id = b->abort_id;
    if (scenario == SUPERSEDED_INPUT)
      goto acknowledge_abort;
    abort_result.status = SL_QUEUE_REJECTED;
    if (scenario == RELEASE_OLDER_SNAPSHOT) {
      sl_queue_change_t older = {0};
      sl_queue_request_t request = {0};
      CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
      /* The acknowledgement did not release the older snapshot slot. */
      request.operation = SL_QUEUE_SYNCHRONIZE;
      CHECK(sl_queue_backend_request(sl, &request, NULL) == SL_ERROR_NOT_READY);
      older.kind = SL_QUEUE_SNAPSHOT;
      older.revision = "q3";
      older.total_count = 1;
      CHECK(sl_queue_backend_update(sl, &older) == SL_OK);
      b->reject_sync = 1;
      CHECK(!pump_until_idle(sl) &&
            b->request.operation == SL_QUEUE_SYNCHRONIZE &&
            b->request.request_id != sync.request_id);
    }
    if (scenario == CLEANUP_BUDGET || scenario == WITHDRAW_RELEASE) {
      sl_queue_change_t window = {0};
      sl_queue_result_t withdrawn = {0};
      CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
      if (scenario == WITHDRAW_RELEASE) {
        sl_queue_request_t request = {0};
        request.operation = SL_QUEUE_WITHDRAW;
        request.item_id = entry.id;
        CHECK(sl_queue_backend_request(sl, &request, &withdrawn.request_id) ==
              SL_OK);
        window.request_id = withdrawn.request_id;
      }
      window.kind = SL_QUEUE_REMOVE;
      window.previous_revision = "q3";
      window.revision = "q4";
      window.item_id = entry.id;
      window.total_count = 2;
      CHECK(sl_queue_backend_update(sl, &window) == SL_OK);
      b->reject_sync = 1;
      if (scenario == WITHDRAW_RELEASE) {
        withdrawn.item_id = entry.id;
        withdrawn.item_revision = entry.revision;
        CHECK(sl_queue_backend_result(sl, &withdrawn) == SL_OK);
      } else
        CHECK(!pump_until_idle(sl));
      window.kind = SL_QUEUE_UPSERT;
      window.previous_revision = "q4";
      window.revision = "q5";
      entry.id = "second";
      entry.edit_held = 0;
      entry.edit_token = NULL;
      window.entries = &entry;
      window.count = 1;
      window.request_id = 0;
      CHECK(sl_queue_backend_update(sl, &window) == SL_OK);
      b->stage = 0;
      CHECK(!pump_until_idle(sl));
      if (scenario == WITHDRAW_RELEASE)
        CHECK(b->calls == 4 && b->request.operation == SL_QUEUE_BEGIN_EDIT &&
              !strcmp(b->id, "second"));
      else {
        CHECK(b->calls == 3);
        CHECK(sl_queue_backend_info(sl, &info) == SL_OK &&
              info.pending_count == 1);
        offer.operation = SL_QUEUE_OFFER;
        offer.text = "unrelated";
        CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
      }
      sl_destroy(sl);
      close(b->master);
      close(slave);
      return 0;
    }
    if (order == EVICT_AFTER_REJECTION)
      CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
    if (scenario == REJECT_BEFORE_DELTA || scenario == REJECT_SYNC) {
      CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
      CHECK(!pump_until_idle(sl) &&
            b->request.operation == SL_QUEUE_SYNCHRONIZE);
      sync.request_id = b->request.request_id;
      if (scenario == REJECT_SYNC)
        sync.status = SL_QUEUE_REJECTED;
      else
        CHECK(snapshot(sl, "q3", &entry, 1) == SL_OK);
      CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
      CHECK(!pump_until_idle(sl) && b->calls == 3);
      /* No blind retry or permanent reservation of the only mutation slot. */
      offer.operation = SL_QUEUE_OFFER;
      offer.text = "unrelated";
      CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
    }
    entry.revision = "v4";
    if (scenario == TOKEN_REPLACED)
      entry.edit_token = "other";
    if (scenario == HOLD_RELEASED) {
      entry.edit_held = 0;
      entry.edit_token = NULL;
    }
    change.previous_revision = "q3";
    change.revision = "q4";
    CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
    if (order != NO_EVICTION) {
      /* The editor never sees the intermediate row between pumps. */
      change.kind = SL_QUEUE_REMOVE;
      change.previous_revision = "q4";
      change.revision = "q5";
      change.item_id = entry.id;
      change.entries = NULL;
      change.count = 0;
      CHECK(sl_queue_backend_update(sl, &change) == SL_OK);
      b->reject_sync = scenario != REJECT_AFTER_DELTA;
    }
    if (scenario == REJECT_BEFORE_DELTA || scenario == REJECT_SYNC) {
      sl_queue_result_t other = {0};
      other.request_id = b->request.request_id;
      other.item_id = "unrelated";
      other.item_revision = "1";
      CHECK(!pump_until_idle(sl) && b->aborts == 1);
      CHECK(sl_queue_backend_result(sl, &other) == SL_OK);
    } else if (order != EVICT_AFTER_REJECTION)
      CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
    CHECK(!pump_until_idle(sl));
    if (order != NO_EVICTION) {
      if (scenario == REJECT_AFTER_DELTA) {
        /* Metadata changed, but the evicted token is still ours. */
        CHECK(b->calls == 3 && b->request.operation == SL_QUEUE_SYNCHRONIZE);
        sync.request_id = b->request.request_id;
        CHECK(sl_queue_backend_result(sl, &sync) == SL_OK);
        CHECK(snapshot(sl, "q6", &entry, 1) == SL_OK);
        CHECK(!pump_until_idle(sl));
      } else
        CHECK(b->calls == 2);
    }
    if (scenario == TOKEN_REPLACED || scenario == HOLD_RELEASED)
      CHECK(b->aborts == 1);
    else
      CHECK(b->aborts == 2 && b->abort_id != abort_result.request_id &&
            !strcmp(b->revision, "v4"));
  }
acknowledge_abort:
  if (!completes && scenario != TOKEN_REPLACED && scenario != HOLD_RELEASED) {
    CHECK(!strcmp(b->token, "owned") && !strcmp(b->id, "item"));
    abort_result.status = SL_QUEUE_ACCEPTED;
    abort_result.request_id = b->abort_id;
    abort_result.item_id = entry.id;
    abort_result.item_revision = "released";
    CHECK(sl_queue_backend_result(sl, &abort_result) == SL_OK);
  }
  if (scenario == SUPERSEDED_INPUT || late_hold) {
    CHECK(!pump_until_idle(sl) &&
          b->calls == (scenario == SUPERSEDED_INPUT ? 2 : 3));
    CHECK(sl_output_stream_end(sl) == SL_OK);
  }
  CHECK(sl_queue_backend_info(sl, &info) == SL_OK && !info.pending_count);
  offer.operation = SL_QUEUE_OFFER;
  offer.text = "next";
  CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
  sl_destroy(sl);
  close(b->master);
  close(slave);
  return 0;
}

static int stop_capacity(void) {
  struct bridge b;
  sl_queue_request_t req;
  sl_queue_request_id_t offer, stop;
  sl_queue_backend_info_t info;
  sl_queue_pending_info_t pending;
  sl_queue_change_t change;
  sl_queue_result_t result;
  int fds[2], calls;
  memset(&b, 0, sizeof(b));
  CHECK(!pipe(fds) && create(&b, fds[0], fds[1], 1));
  CHECK(snapshot(b.sl, "q0", NULL, 0) == SL_OK);
  memset(&req, 0, sizeof(req));
  req.operation = SL_QUEUE_OFFER;
  req.text = "uncertain";
  CHECK(sl_queue_backend_request(b.sl, &req, &offer) == SL_OK);
  memset(&change, 0, sizeof(change));
  change.kind = SL_QUEUE_DISCONNECTED;
  CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
  CHECK(snapshot(b.sl, "q0", NULL, 0) == SL_OK);
  memset(&req, 0, sizeof(req));
  req.operation = SL_QUEUE_RESOLVE;
  req.target_request_id = offer;
  CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_OK);
  req.operation = SL_QUEUE_SYNCHRONIZE;
  CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_OK);
  req.operation = SL_QUEUE_STOP;
  CHECK(sl_queue_backend_request(b.sl, &req, &stop) == SL_OK);
  CHECK(sl_queue_backend_info(b.sl, &info) == SL_OK && info.pending_count == 4);
  calls = b.calls;
  CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_ERROR_NOT_READY &&
        b.calls == calls);
  req.operation = SL_QUEUE_OFFER;
  req.text = "full";
  CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_ERROR_FULL);
  CHECK(sl_queue_backend_update(b.sl, &change) == SL_OK);
  CHECK(sl_queue_backend_info(b.sl, &info) == SL_OK && info.pending_count == 2);
  CHECK(sl_queue_backend_pending(b.sl, 1, &pending) == SL_OK &&
        pending.request.request_id == stop &&
        pending.status == SL_QUEUE_UNKNOWN);
  CHECK(snapshot(b.sl, "q0", NULL, 0) == SL_OK);
  memset(&req, 0, sizeof(req));
  req.operation = SL_QUEUE_STOP;
  CHECK(sl_queue_backend_request(b.sl, &req, NULL) == SL_ERROR_NOT_READY &&
        b.calls == calls);
  memset(&result, 0, sizeof(result));
  result.request_id = stop;
  CHECK(sl_queue_backend_result(b.sl, &result) == SL_OK);
  CHECK(sl_queue_backend_request(b.sl, &req, &stop) == SL_OK);
  result.request_id = stop;
  result.status = SL_QUEUE_REJECTED;
  CHECK(sl_queue_backend_result(b.sl, &result) == SL_OK);
  result.request_id = offer;
  CHECK(sl_queue_backend_result(b.sl, &result) == SL_OK);
  CHECK(sl_queue_backend_recover(b.sl, offer) == SL_OK);
  CHECK(sl_queue_backend_info(b.sl, &info) == SL_OK && !info.pending_count);
  sl_destroy(b.sl);
  close(fds[0]);
  close(fds[1]);
  return 0;
}

static int history_step(sl_t *sl, struct bridge *bridge) {
  char drain[2048];
  sl_queue_result_t result = {0};
  while (read(bridge->master, drain, sizeof(drain)) > 0) {
  }
  result.item_id = "history/accepted";
  result.item_revision = "v1";
  if (bridge->stage == 0) {
    CHECK(write(bridge->master, "\033[A\r", 4) == 4);
  } else if (bridge->stage == 1) {
    CHECK(bridge->calls == 1 && !strcmp(bridge->text, "latest"));
    result.request_id = bridge->request.request_id;
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(write(bridge->master, "\033[A", 3) == 3);
  } else if (bridge->stage == 2) {
    CHECK(!strcmp(sl_buffer(sl), "latest"));
    CHECK(write(bridge->master, "\033[Bdraft\033[A\033[B", 14) == 14);
  } else if (bridge->stage == 3) {
    sl_queue_request_t offer = {0};
    CHECK(!strcmp(sl_buffer(sl), "draft"));
    offer.operation = SL_QUEUE_OFFER;
    offer.text = "newly accepted";
    CHECK(sl_queue_backend_request(sl, &offer, &result.request_id) == SL_OK);
    CHECK(sl_queue_backend_result(sl, &result) == SL_OK);
    CHECK(write(bridge->master, "\033[A", 3) == 3);
  } else {
    CHECK(!strcmp(sl_buffer(sl), "newly accepted"));
    CHECK(sl_suspend(sl) == SL_OK);
  }
  ++bridge->stage;
  return 0;
}

static void history_idle(sl_t *sl, void *context) {
  struct bridge *bridge = context;
  if (history_step(sl, bridge)) {
    bridge->failed = 1;
    (void)sl_suspend(sl);
  }
}

static int native_history(void) {
  struct bridge bridge = {0};
  struct winsize size = {24, 80, 0, 0};
  int slave;
  CHECK(openpty(&bridge.master, &slave, NULL, NULL, &size) == 0);
  CHECK(fcntl(bridge.master, F_SETFL, O_NONBLOCK) == 0);
  CHECK(create(&bridge, slave, slave, 4));
  CHECK(snapshot(bridge.sl, "q0", NULL, 0) == SL_OK);
  CHECK(sl_history_add(bridge.sl, "earlier") == SL_OK &&
        sl_history_add(bridge.sl, "latest") == SL_OK &&
        sl_history_set_auto_add(bridge.sl, 1) == SL_OK);
  CHECK(sl_set_idle_callback(bridge.sl, history_idle, &bridge) == SL_OK);
  CHECK(!sl_readline(bridge.sl, "> ") && !bridge.failed && bridge.stage == 5);
  sl_destroy(bridge.sl);
  close(bridge.master);
  close(slave);
  return 0;
}

struct paste_enqueue {
  int master, phase, status, wake, f9;
  const char *before, *after;
};

static int enqueue_and_finish_paste(sl_t *sl, struct paste_enqueue *paste) {
  size_t len = strlen(paste->after);
  paste->status = sl_prompt_queue_enqueue_draft(sl);
  return write(paste->master, paste->after, len) == (ssize_t)len ? SL_OK
                                                                 : SL_ERROR_IO;
}

static int paste_watch(sl_t *sl, const sl_watch_event_t *event, void *context) {
  struct paste_enqueue *paste = context;
  char ch;
  CHECK(read(event->fd, &ch, 1) == 1);
  /* Supply one byte per poll, then enqueue inside the read of the next
   * byte. A timeout case already consumed the prefix before this watch. */
  if (ch != '!')
    return write(paste->master, &ch, 1) == 1 ? SL_OK : SL_ERROR_IO;
  return enqueue_and_finish_paste(sl, paste);
}

static int paste_f9(sl_t *sl, sl_key_t key, void *context,
                    sl_key_action_t *action) {
  struct paste_enqueue *paste = context;
  (void)sl;
  CHECK(key == SL_KEY_F9);
  ++paste->f9;
  *action = SL_KEY_ACTION_HANDLED;
  return SL_OK;
}

static void enqueue_during_paste(sl_t *sl, void *context) {
  struct paste_enqueue *paste = context;
  if (paste->phase++) {
    (void)sl_suspend(sl);
    return;
  }
  if (!paste->before) {
    if (enqueue_and_finish_paste(sl, paste) != SL_OK)
      paste->status = SL_ERROR_IO;
  } else if (write(paste->wake, paste->before, strlen(paste->before)) !=
             (ssize_t)strlen(paste->before))
    paste->status = SL_ERROR_IO;
}

enum paste_suffix { PASTE, RESUMED_PASTE, F9, RESUMED_F9 };
enum paste_draft { PREFIX, FULL_QUEUE, EMPTY_DRAFT, SPACES };

static int direct_paste_enqueue(int remote, enum paste_draft draft, int split,
                                enum paste_suffix suffix) {
  static const char payload[] = "\033[200~tail\033[201~!";
  int full = draft == FULL_QUEUE;
  int empty = draft == EMPTY_DRAFT || draft == SPACES;
  int timeout = suffix == RESUMED_PASTE || suffix == RESUMED_F9;
  int f9 = suffix == F9 || suffix == RESUMED_F9;
  struct bridge bridge = {0};
  struct paste_enqueue paste = {0};
  struct winsize size = {24, 80, 0, 0};
  char before[sizeof(payload)];
  int signal[2];
  sl_watch_id_t watch;
  sl_t *sl;
  int slave;
  CHECK(!openpty(&paste.master, &slave, NULL, NULL, &size));
  if (remote) {
    sl_queue_request_t offer = {0};
    sl = create(&bridge, slave, slave, 1);
    CHECK(sl && snapshot(sl, "q0", NULL, 0) == SL_OK);
    offer.operation = SL_QUEUE_OFFER;
    offer.text = "existing";
    if (full)
      CHECK(sl_queue_backend_request(sl, &offer, NULL) == SL_OK);
  } else {
    sl_config_t config;
    sl_config_init(&config);
    config.input_fd = config.output_fd = slave;
    config.prompt_queue = config.prompt_queue_max_entries = 1;
    sl = sl_create_with_config(&config);
    CHECK(sl);
    if (full)
      CHECK(sl_prompt_queue_append(sl, "existing", 0, NULL) == SL_OK);
  }
  CHECK(sl_output_stream_begin(sl) == SL_OK);
  CHECK(!pipe(signal));
  paste.wake = signal[1];
  paste.after = f9 ? "~!" : payload + (split ? split : 6);
  CHECK(sl_watch_add(sl, signal[0], SL_WATCH_READ, paste_watch, &paste,
                     &watch) == SL_OK);
  CHECK(sl_bind_key(sl, SL_KEY_F9, paste_f9, &paste) == SL_OK);
  CHECK(sl_set_idle_callback(sl, enqueue_during_paste, &paste) == SL_OK);
  if (empty) {
    /* Enqueue after the opener, before any non-whitespace arrives. */
    CHECK(write(paste.master, payload, 6) == 6);
    if (draft == SPACES)
      CHECK(write(paste.master, "  ", 2) == 2);
    paste.before = "!";
  } else if (!split) {
    CHECK(write(paste.master, "\033[200~prefix", 12) == 12);
  } else {
    CHECK(write(paste.master, "prefix", 6) == 6);
    if (timeout)
      CHECK(write(paste.master, payload, (size_t)split) == split);
    snprintf(before, sizeof(before), "%.*s!", timeout ? 0 : split, payload);
    paste.before = before;
  }
  CHECK(!sl_readline(sl, "> ") &&
        sl_last_readline_status(sl) == SL_READLINE_SUSPENDED);
  if (empty) {
    CHECK(paste.status == SL_ERROR_INVALID && !bridge.calls &&
          !sl_prompt_queue_count(sl));
    CHECK(!strcmp(sl_buffer(sl), draft == SPACES ? "  tail!" : "tail!"));
  } else {
    CHECK(paste.status == (full ? SL_ERROR_FULL : SL_OK));
    CHECK(paste.f9 == f9);
    CHECK(
        !strcmp(sl_buffer(sl), full ? (f9 ? "prefix!" : "prefixtail!") : "!"));
    if (remote) {
      CHECK(bridge.calls == 1 && bridge.request.operation == SL_QUEUE_OFFER &&
            !strcmp(bridge.text, full ? "existing" : "prefix"));
    } else {
      char *text;
      CHECK(sl_prompt_queue_count(sl) == 1 &&
            sl_prompt_queue_peek(sl, 0, &text) == SL_OK);
      CHECK(!strcmp(text, full ? "existing" : "prefix"));
      sl_free_string(sl, text);
    }
  }
  sl_destroy(sl);
  close(signal[0]);
  close(signal[1]);
  close(paste.master);
  close(slave);
  return 0;
}

static int delayed_edit(int kind) {
  return delayed_edit_case(kind, SYNC_SNAPSHOT);
}

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "review-revision"))
    return review_revision();
  if (argc == 2 && !strcmp(argv[1], "history"))
    return native_history();
  if (argc == 2 && !strcmp(argv[1], "stop-capacity")) {
    enum cleanup_case scenario;
    enum acquisition_withdrawal withdrawal;
    int failures = stop_capacity();
    for (withdrawal = WITHDRAW_REJECTS_EDIT;
         withdrawal <= WITHDRAW_FIFO_CHANGED; ++withdrawal)
      failures += withdraw_after_acquisition(withdrawal);
    for (scenario = EVICT_AFTER_SYNC; scenario <= HOLD_RELEASED; ++scenario) {
      failures += cleanup_capacity(scenario, NO_EVICTION);
      if (scenario == REJECT_AFTER_DELTA || scenario == TOKEN_REPLACED ||
          scenario == HOLD_RELEASED) {
        failures += cleanup_capacity(scenario, EVICT_BEFORE_REJECTION);
        failures += cleanup_capacity(scenario, EVICT_AFTER_REJECTION);
      }
    }
    return failures;
  }
  if (argc == 2 && !strcmp(argv[1], "stop-edit")) {
    int native, kind, failures = 0;
    failures += edit_without_abort(EDIT_QUEUED);
    failures += edit_without_abort(EDIT_INLINE);
    failures += edit_without_abort(EDIT_FOCUSED);
    for (kind = 0; kind <= 1; ++kind) {
      failures += rejected_edit_input(kind);
      failures += cycle_while_acquiring(EDIT_INLINE, kind);
      failures += cycle_while_acquiring(EDIT_FOCUSED, kind);
      failures += withdraw_paste_while_acquiring(EDIT_INLINE, kind);
      failures += withdraw_paste_while_acquiring(EDIT_FOCUSED, kind);
      failures += returning_offer(0, kind);
      failures += returning_offer(1, kind);
      failures += superseded_hold(kind, 0);
      failures += superseded_hold(kind, 1);
    }
    for (native = 0; native <= 1; ++native)
      for (kind = 0; kind <= 4; ++kind)
        CHECK(!stopped_edit(native, kind));
    return failures;
  }
  if (argc == 2 && !strcmp(argv[1], "headless-edit"))
    return headless_edit();
  if (argc == 2 && !strcmp(argv[1], "bound-edit"))
    return native_edit(EDIT_BOUND);
  if (argc == 3 && !strcmp(argv[1], "edit-reconnect"))
    return reconnect_edit(atoi(argv[2]));
  if (argc == 2 && !strcmp(argv[1], "concurrent-edits")) {
    enum edit_order order;
    int failures = rejected_edit_utf8(0) + rejected_edit_utf8(1);
    failures += refused_edit_paste();
    failures += failed_edit_behind_form(0);
    failures += failed_edit_behind_form(1);
    failures += evict_from_older_snapshot(0);
    failures += evict_from_older_snapshot(1);
    failures += withdrawn_inline_edit();
    failures += edit_after_offer_state(0);
    failures += edit_after_offer_state(1);
    failures += rejected_edit_input(2);
    failures += cleanup_capacity(LATE_HOLD_AFTER_GAP_REFUSAL, NO_EVICTION);
    failures += dismiss_review_before_alt_answer();
    failures += withdraw_before_offer_ack(0, 0);
    failures += withdraw_before_offer_ack(1, 0);
    failures += withdraw_before_offer_ack(1, 1);
    for (order = LATE_RESULT; order <= UNKNOWN_RESULT; ++order)
      failures += edit_during_recovery(order);
    return failures;
  }
  if (argc == 2 && !strcmp(argv[1], "large-edit"))
    return delayed_edit(5);
  if (argc == 2 && !strcmp(argv[1], "paste")) {
    int remote, split, failures = 0;
    enum paste_draft draft;
    for (remote = 0; remote <= 1; ++remote) {
      failures += direct_paste_enqueue(remote, EMPTY_DRAFT, 0, PASTE);
      failures += direct_paste_enqueue(remote, SPACES, 0, PASTE);
      for (draft = PREFIX; draft <= FULL_QUEUE; ++draft) {
        /* Zero enqueues inside the payload. The other positions split
         * ESC[200~ after each byte. ESC[20 can also resolve to F9. */
        for (split = 0; split <= 5; ++split)
          failures += direct_paste_enqueue(remote, draft, split, PASTE);
        failures += direct_paste_enqueue(remote, draft, 4, RESUMED_PASTE);
        failures += direct_paste_enqueue(remote, draft, 4, F9);
        failures += direct_paste_enqueue(remote, draft, 4, RESUMED_F9);
      }
    }
    return failures;
  }
  if (argc == 2 && !strcmp(argv[1], "controls")) {
    int failures = delayed_edit(6);
    /* Only the first two keys (three when cycling) reach the deferred
     * queue before acknowledgement. The rest are still in the PTY. */
    failures += deferred_review_keys("\033a\rz\r", REVIEW_NEXT);
    failures += deferred_review_keys("\033al", REVIEW_REVISED);
    failures += deferred_review_keys("\033a\r", REVIEW_INTERRUPTED);
    failures += deferred_review_keys("\033a\r", REVIEW_TAIL_CHANGE);
    failures += deferred_review_keys("\033a\033axz\r", 0);
    failures +=
        deferred_review_keys("\033a\033[200~lost\033[201~\r", REVIEW_NEXT);
    failures += deferred_review_keys("\033ax\r", REVIEW_LIVE_NEXT);
    failures += deferred_review_keys("\033az", REVIEW_LIVE_LATE);
    failures += deferred_review_keys("\033e", REVIEW_EDIT_REMOVED);
    failures += deferred_review_keys("\033e", REVIEW_EDIT_CHANGED);
    failures += deferred_review_keys("\033az\r", REVIEW_LATE);
    failures += deferred_review_keys("\033y\025\033a", REVIEW_LATE_CLEAR);
    failures += dialog_transition(1, "\033a\033a\033eZ");
    failures += deferred_review_keys("\033a\033e\r", 1);
    failures += dialog_transition(0, "xyz\r");
    failures += dialog_transition(0, "\033[200~xyz\r\033[201~\r");
    return failures;
  }
  if (argc == 2 && !strcmp(argv[1], "reconcile")) {
    int failures = recover_saved_edit(0, APPROVAL_WITHDRAWN, SYNC_REJECTED);
    failures +=
        recover_saved_edit(0, WITHDRAW_REJECTED_BEFORE_PUMP, SYNC_REJECTED);
    failures +=
        recover_saved_edit(0, WITHDRAW_REJECTED_AFTER_PUMP, SYNC_REJECTED);
    failures +=
        recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_WITHDRAW_OLD_REVISION);
    failures += recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_ITEM_BUSY);
    failures += recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_ITEM_BUSY);
    failures += recover_saved_edit(0, WITHDRAW_BEFORE_DELTA, SYNC_REJECTED);
    failures += recover_saved_edit(0, APPROVAL_EXPLICIT, SYNC_REJECTED);
    failures += recover_saved_edit(0, APPROVAL_BEFORE_DELTA, SYNC_REJECTED);
    failures +=
        recover_saved_edit(0, APPROVAL_REJECTED_BEFORE_DELTA, SYNC_REJECTED);
    failures +=
        recover_saved_edit(0, APPROVAL_EXPLICIT_REJECTED, SYNC_REJECTED);
    failures += native_edit(DISCARD_RESOLVED);
    failures += native_edit(DISCARD_EMPTY_REJECTED);
    failures += native(1);
    failures += native_edit(DISCARD_RESOLVED_REPLACED);
    failures += deferred_review_keys("\033ez\r", OFFER_EDIT_REMOVED);
    failures += deferred_review_keys("\033ez\r", OFFER_EDIT_CHANGED);
    failures += deferred_review_keys("\033a\033e", OFFER_EDIT_SAME);
    return failures || delayed_edit(7) || delayed_edit(8) || delayed_edit(9) ||
           delayed_edit(10);
  }
  return api() || failures() || fifo() || withdrawal_window(BEFORE_EVICTION) ||
         withdrawal_window(WHILE_EVICTED) || withdrawal_window(AFTER_RETURN) ||
         native(0) || keyboard_targets() || native_edit(DISCARD_HOLD_REFUSED) ||
         native_edit(DISCARD_ACK_FIRST) || native_edit(DISCARD_REJECTED) ||
         native_edit(DISCARD_REPLACED) || native_edit(EDIT_SAVE) ||
         native_edit(EDIT_STEER) || native_edit(EDIT_BOUND) ||
         native_edit(EDIT_SUPERSEDED) || delayed_edit(0) || delayed_edit(1) ||
         delayed_edit(2) || delayed_edit(3) || delayed_edit(4) ||
         delayed_edit_case(3, SYNC_REFUSED) ||
         delayed_edit_case(4, SYNC_REJECTED) ||
         delayed_edit_case(3, SYNC_RECONNECT) ||
         delayed_edit_case(3, SYNC_EARLY_DELTA) ||
         delayed_edit_case(3, SYNC_HOLD_BEFORE_ACK) ||
         delayed_edit_case(3, SYNC_REMOVE_BEFORE_ACK) ||
         delayed_edit_case(3, SYNC_EVICTED) ||
         delayed_edit_case(3, SYNC_EVICT_METADATA) ||
         delayed_edit_case(3, SYNC_EVICT_BEFORE_CANCEL) ||
         delayed_edit_case(3, SYNC_EVICT_BEFORE_ACK) ||
         delayed_edit_case(3, SYNC_PARTIAL_BEFORE_ACK) ||
         delayed_edit_case(3, SYNC_COMPLETE_BEFORE_ACK) ||
         delayed_edit_case(3, SYNC_EVICT_AFTER_ACK) ||
         recover_saved_edit(0, APPROVAL_AFTER_METADATA, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_AFTER_REPLACEMENT, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_SNAPSHOT) ||
         recover_saved_edit(1, APPROVAL_ACCEPTED, SYNC_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_REFUSED, SYNC_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_WITHDRAW_REJECTED, SYNC_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_REJECTED, SYNC_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_REPLACED, SYNC_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_REFUSED) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_REHELD, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_REHELD, SYNC_REFUSED) ||
         recover_saved_edit(0, APPROVAL_LIFTED, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_LIFTED, SYNC_REFUSED) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_REJECTED) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_GAP) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_GAP_SKIPPED_SAVE) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_GAP_BEFORE_ACK) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_EARLY_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_REHELD, SYNC_EARLY_DELTA) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_EARLY_SNAPSHOT) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_EARLY_DELTA) ||
         recover_saved_edit(0, APPROVAL_ACCEPTED, SYNC_RECONNECT) ||
         recover_saved_edit(0, APPROVAL_SUPERSEDED, SYNC_RECONNECT) ||
         deferred_review_keys("\033y\033[200~p", 0) ||
         deferred_review_keys("\033a\033[200~p", 0) ||
         deferred_review_keys("\033a\r", 1) ||
         deferred_review_keys("\033a\033[200~x\033[201~", 1) ||
         deferred_review_keys("x", 1) || deferred_review_keys("\033y", 1) ||
         deferred_review_keys("\033n", 1) || deferred_review_keys("\033a", 0) ||
         deferred_review_keys("\033y", 0) || deferred_review_keys("\033n", 0) ||
         deferred_review_keys("\033a\033y", 0) ||
         deferred_review_keys("\033a\033n", 0);
}
