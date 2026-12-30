#include "softline_internal.h"

#include <limits.h>
#include <softline/transcript.h>

enum { TOKEN_CAP = 128 };

typedef struct {
  sl_queue_request_id_t request_id;
  int failed;
  char waiting_revision[TOKEN_CAP];
} saved_approval_t;

typedef struct {
  sl_queue_entry_t value;
  sl_prompt_id_t local_id;
  int64_t display_started;
  int withdrawn;
  char waiting_withdrawal_revision[TOKEN_CAP];
  saved_approval_t approval;
} backend_entry_t;

typedef enum {
  BACKEND_EDIT_NONE,
  BACKEND_EDIT_WAIT,
  BACKEND_EDIT_RECOVER
} backend_edit_intent_t;

typedef struct {
  sl_queue_request_t value;
  sl_queue_request_lease_t *lease;
  int64_t display_started;
  backend_edit_intent_t edit_intent;
  int pending, seen, want_steer, want_approve, abandoned;
  int sync_requested, await_reconnect_snapshot;
  int deferred_approval;
  char observed_revision[TOKEN_CAP];
  union {
    char offer_id[TOKEN_CAP];
    char edit_token[TOKEN_CAP];
  } observed;
  sl_queue_result_status_t status;
  char *reason, *result_id, *result_revision, *result_token;
} backend_pending_t;
struct sl_queue_request_lease {
  size_t references;
};
typedef struct {
  int key;
  int binding_done;
  sl_review_target_t review;
  size_t len;
  char bytes[8];
} backend_key_t;

struct sl_backend {
  sl_queue_backend_t callbacks;
  void *context;
  backend_entry_t *entries;
  size_t count, total;
  backend_pending_t *pending;
  backend_pending_t *active_request;
  size_t pending_count, pending_limit, retained_limit;
  sl_queue_request_id_t serial;
  char *revision;
  int synchronized, callback_active, needs_sync;
  sl_queue_request_id_t snapshot_request;
  backend_key_t *keys;
  size_t key_count, key_capacity, key_head;
  size_t review_openers;
  int reading_paste;
};

static sl_impl_t *editor(const sl_t *self) {
  return self ? (sl_impl_t *)self->impl : NULL;
}

static int error(sl_t *self, int status, const char *text) {
  sl_impl_t *impl = editor(self);
  if (impl)
    (void)snprintf(impl->error, sizeof(impl->error), "%s", text);
  return status;
}

static char *copy(const char *text) {
  char *value;
  size_t length;
  if (!text)
    return NULL;
  length = strlen(text) + 1;
  value = malloc(length);
  if (value)
    memcpy(value, text, length);
  return value;
}

static int token(const char *text, int optional) {
  return (!text && optional) || (text && *text && strlen(text) < TOKEN_CAP);
}

static int reserved_operation(sl_queue_operation_t operation) {
  return operation == SL_QUEUE_SYNCHRONIZE || operation == SL_QUEUE_RESOLVE ||
         operation == SL_QUEUE_STOP;
}

static void entry_free(backend_entry_t *entry) {
  free((void *)entry->value.id);
  free((void *)entry->value.revision);
  free((void *)entry->value.text);
  free((void *)entry->value.edit_token);
  memset(entry, 0, sizeof(*entry));
}

static void entries_free(backend_entry_t *entries, size_t count) {
  size_t index;
  for (index = 0; index < count; ++index)
    entry_free(entries + index);
  free(entries);
}

static int entry_copy(backend_entry_t *out, const sl_queue_entry_t *in,
                      size_t limit) {
  if (!token(in->id, 0) || !token(in->revision, 0) || !in->text || !*in->text ||
      strlen(in->text) > limit || !token(in->edit_token, 1) || in->held < 0 ||
      in->held > 1 || in->edit_held < 0 || in->edit_held > 1 ||
      (in->edit_token && !in->edit_held) || in->ready < 0 || in->ready > 1 ||
      in->stopped < 0 || in->stopped > 1 || in->action < 0 || in->action > 1 ||
      (in->mode != SL_PROMPT_QUEUE_MODE_QUEUED &&
       in->mode != SL_PROMPT_QUEUE_MODE_STEER))
    return SL_ERROR_INVALID;
  out->value = *in;
  out->value.id = copy(in->id);
  out->value.revision = copy(in->revision);
  out->value.text = copy(in->text);
  out->value.edit_token = copy(in->edit_token);
  if (!out->value.id || !out->value.revision || !out->value.text ||
      (in->edit_token && !out->value.edit_token)) {
    entry_free(out);
    return SL_ERROR_NOMEM;
  }
  return SL_OK;
}

static backend_entry_t *find_entry(backend_entry_t *entries, size_t count,
                                   const char *id) {
  size_t index;
  if (id)
    for (index = 0; index < count; ++index)
      if (!strcmp(entries[index].value.id, id))
        return entries + index;
  return NULL;
}

static backend_entry_t *find(sl_backend_t *backend, const char *id) {
  return find_entry(backend->entries, backend->count, id);
}

static backend_entry_t *find_local(sl_backend_t *backend, sl_prompt_id_t id) {
  size_t index;
  for (index = 0; index < backend->count; ++index)
    if (backend->entries[index].local_id == id)
      return backend->entries + index;
  return NULL;
}

static void request_free(backend_pending_t *request) {
  sl_queue_backend_unpin_request(request->lease);
  free(request->reason);
  free(request->result_id);
  free(request->result_revision);
  free(request->result_token);
  memset(request, 0, sizeof(*request));
}

void sl_queue_backend_unpin_request(sl_queue_request_lease_t *lease) {
  if (lease && !--lease->references)
    free(lease);
}

int sl_queue_backend_pin_request(sl_t *self, const sl_queue_request_t *request,
                                 sl_queue_request_lease_t **lease) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  if (!lease)
    return SL_ERROR_INVALID;
  *lease = NULL;
  if (!backend || !backend->active_request ||
      request != &backend->active_request->value)
    return SL_ERROR_INVALID;
  *lease = backend->active_request->lease;
  if ((*lease)->references == (size_t)-1) {
    *lease = NULL;
    return SL_ERROR_FULL;
  }
  ++(*lease)->references;
  return SL_OK;
}

static int retain_request(backend_pending_t *pending) {
  const char **fields[5];
  size_t lengths[5], bytes = sizeof(*pending->lease), i;
  char *storage;
  fields[0] = &pending->value.item_id;
  fields[1] = &pending->value.item_revision;
  fields[2] = &pending->value.queue_revision;
  fields[3] = &pending->value.edit_token;
  fields[4] = &pending->value.text;
  for (i = 0; i < 5; ++i) {
    lengths[i] = *fields[i] ? strlen(*fields[i]) + 1 : 0;
    if (lengths[i] > (size_t)-1 - bytes)
      return -1;
    bytes += lengths[i];
  }
  pending->lease = malloc(bytes);
  if (!pending->lease)
    return -1;
  pending->lease->references = 1;
  storage = (char *)(pending->lease + 1);
  for (i = 0; i < 5; ++i)
    if (lengths[i]) {
      memcpy(storage, *fields[i], lengths[i]);
      *fields[i] = storage;
      storage += lengths[i];
    }
  return 0;
}

static int awaiting_approval(const backend_pending_t *pending) {
  return pending->want_approve && !pending->pending &&
         pending->status == SL_QUEUE_ACCEPTED;
}

static int awaiting_acquisition(const backend_pending_t *pending) {
  return pending->value.operation == SL_QUEUE_BEGIN_EDIT && !pending->pending &&
         pending->status == SL_QUEUE_ACCEPTED;
}

static int accepted_offer_action(const backend_pending_t *pending) {
  return !pending->pending && pending->status == SL_QUEUE_ACCEPTED &&
         (pending->value.operation == SL_QUEUE_OFFER ||
          pending->value.operation == SL_QUEUE_SET_INTENT);
}

static int automatic_release(const backend_pending_t *pending) {
  return pending->abandoned && pending->value.operation == SL_QUEUE_ABORT_EDIT;
}

static int rejected_release(const backend_pending_t *pending) {
  return automatic_release(pending) && pending->status == SL_QUEUE_REJECTED;
}

static void request_remove(sl_backend_t *backend, size_t index) {
  request_free(backend->pending + index);
  --backend->pending_count;
  memmove(backend->pending + index, backend->pending + index + 1,
          (backend->pending_count - index) * sizeof(*backend->pending));
  memset(backend->pending + backend->pending_count, 0,
         sizeof(*backend->pending));
}

int sl_backend_create(sl_t *self, const sl_config_t *config) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend;
  size_t limit;
  if (!config->queue_backend)
    return SL_OK;
  limit = config->queue_backend->max_pending_requests;
  if (!limit)
    limit = 16;
  if (!config->prompt_queue || config->prompt_queue_max_entries == INT_MAX ||
      !config->queue_backend->request ||
      !(config->queue_backend->capabilities & (1UL << SL_QUEUE_OFFER)) ||
      !(config->queue_backend->capabilities & (1UL << SL_QUEUE_SYNCHRONIZE)) ||
      limit > (size_t)INT_MAX / sizeof(backend_pending_t) - 3 ||
      (size_t)config->prompt_queue_max_entries >
          (size_t)-1 / sizeof(backend_pending_t) - limit - 3)
    return SL_ERROR_INVALID;
  backend = calloc(1, sizeof(*backend));
  if (!backend)
    return SL_ERROR_NOMEM;
  /* Waiting approvals and rejected cleanup attempts share the bounded
   * continuation space. Always reserve three independent control slots. */
  backend->retained_limit = limit + (size_t)config->prompt_queue_max_entries;
  backend->pending =
      calloc(backend->retained_limit + 3, sizeof(*backend->pending));
  if (!backend->pending) {
    free(backend);
    return SL_ERROR_NOMEM;
  }
  backend->callbacks = *config->queue_backend;
  backend->context = config->queue_backend_context;
  backend->pending_limit = limit;
  backend->needs_sync = 1;
  impl->backend = backend;
  impl->prompt_queue.remote = 1;
  return SL_OK;
}

void sl_backend_destroy(sl_t *self) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  size_t index;
  if (!backend)
    return;
  if (backend->callbacks.detach) {
    backend->callback_active = 1;
    backend->callbacks.detach(backend->context);
  }
  entries_free(backend->entries, backend->count);
  for (index = 0; index < backend->pending_count; ++index)
    request_free(backend->pending + index);
  free(backend->pending);
  free(backend->keys);
  free(backend->revision);
  free(backend);
  impl->backend = NULL;
}

int sl_backend_unsupported(sl_t *self) {
  return error(
      self, SL_ERROR_UNSUPPORTED,
      "backend queue operation requires an acknowledged backend request");
}

int sl_backend_callback_active(const sl_impl_t *impl) {
  return impl && impl->backend && impl->backend->callback_active;
}

/* An unresolved operation owns its item even while it is out of view. */
static int item_busy(const sl_backend_t *backend, const char *id) {
  size_t index;
  for (index = 0; id && index < backend->pending_count; ++index) {
    const backend_pending_t *pending = backend->pending + index;
    if (pending->value.item_id && !strcmp(pending->value.item_id, id) &&
        pending->value.operation != SL_QUEUE_OFFER &&
        (pending->pending || pending->status == SL_QUEUE_UNKNOWN))
      return 1;
  }
  return 0;
}

static int ordinary_slot_available(const sl_backend_t *backend, int replacing) {
  size_t index, ordinary = 0, retained = 0;
  for (index = 0; index < backend->pending_count; ++index) {
    const backend_pending_t *pending = backend->pending + index;
    if (reserved_operation(pending->value.operation))
      continue;
    ++retained;
    if (!pending->deferred_approval && !rejected_release(pending))
      ++ordinary;
  }
  return ordinary < backend->pending_limit &&
         (replacing || retained < backend->retained_limit);
}

/* Reserve space before a native edit can leave work outside the ordinary
 * mutation slots. The reservation follows the acquisition into its abort. */
static int edit_continuation_available(const sl_backend_t *backend) {
  size_t index, reserved = 0;
  for (index = 0; index < backend->pending_count; ++index) {
    const backend_pending_t *pending = backend->pending + index;
    if (automatic_release(pending) ||
        (pending->value.operation == SL_QUEUE_BEGIN_EDIT &&
         (pending->edit_intent || pending->abandoned)) ||
        (pending->want_approve && pending->status != SL_QUEUE_REJECTED))
      ++reserved;
  }
  return reserved < backend->retained_limit - backend->pending_limit;
}

/* Suppression belongs to the visible row. Only the pending request survives
 * eviction. The owner checks identity and revision on any later handoff. */
static void update_withdrawal(sl_impl_t *impl, backend_entry_t *entry,
                              const backend_pending_t *pending) {
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  const char *revision = pending->value.item_revision;
  if (!entry)
    return;
  if (!strcmp(entry->value.revision, revision)) {
    int withdrawn = pending->pending || pending->status == SL_QUEUE_ACCEPTED;
    if (withdrawn && !entry->withdrawn &&
        (entry->local_id == queue->approval_id ||
         entry->local_id == sl_prompt_queue_approval_head(queue)))
      sl_prompt_queue_approval_changed(queue);
    entry->withdrawn = withdrawn;
  } else if (!pending->pending && pending->status == SL_QUEUE_ACCEPTED)
    /* The owner can acknowledge a saved revision before its UPSERT. */
    memcpy(entry->waiting_withdrawal_revision, revision, strlen(revision) + 1);
}

static int edit_input_available(const sl_impl_t *impl) {
  return !impl->len && !impl->prompt_queue.editing.info.id &&
         !impl->history_search_active && !impl->bracketed_paste;
}

static void discard_edit_input(sl_t *self, backend_edit_intent_t intent) {
  sl_impl_t *impl = editor(self);
  if (intent != BACKEND_EDIT_WAIT)
    return;
  if (edit_input_available(impl) && !impl->form &&
      !sl_transcript_visible(self)) {
    sl_discard_review_input(impl);
  } else {
    /* A different view can own live input while the edit still owns the
     * keys already in the backend buffer. */
    if (sl_backend_reading_paste(impl))
      impl->form_paste = SL_FORM_PASTE_DISCARD;
    sl_backend_discard_keys(impl);
  }
}

static void abandon_edit(sl_t *self, backend_pending_t *pending) {
  discard_edit_input(self, pending->edit_intent);
  pending->abandoned = 1;
  pending->edit_intent = BACKEND_EDIT_NONE;
}

static void cancel_offer_action(sl_t *self, backend_pending_t *pending) {
  discard_edit_input(self, pending->edit_intent);
  pending->edit_intent = BACKEND_EDIT_NONE;
  pending->want_steer = 0;
}

/* Metadata can advance the revision without replacing the hold. Eviction
 * and cleanup follow the token even if cancellation comes after eviction. */
static int matches_hold_token(const backend_pending_t *pending,
                              const backend_entry_t *entry) {
  int accepted = !pending->pending && pending->status == SL_QUEUE_ACCEPTED;
  const char *edit_token =
      accepted ? pending->result_token : pending->observed.edit_token;
  if (pending->value.operation == SL_QUEUE_ABORT_EDIT)
    edit_token = pending->value.edit_token;
  return entry && entry->value.edit_token &&
         !strcmp(entry->value.edit_token, edit_token);
}

static void fail_snapshot(sl_t *self, int refused) {
  sl_backend_t *backend = editor(self)->backend;
  size_t i;
  backend->snapshot_request = 0;
  backend->needs_sync = 0;
  /* The subscription may deliver an item before the next editor pump.
   * Resolve the continuation now so it cannot change the failed outcome. */
  for (i = 0; i < backend->pending_count; ++i) {
    backend_pending_t *pending = backend->pending + i;
    if (!refused && !pending->sync_requested)
      continue;
    if (awaiting_acquisition(pending) && !pending->abandoned &&
        !matches_hold_token(pending, find(backend, pending->value.item_id))) {
      pending->sync_requested = 1;
      abandon_edit(self, pending);
    } else if (accepted_offer_action(pending) &&
               !find(backend, pending->result_id)) {
      cancel_offer_action(self, pending);
    }
  }
}

/* A confirmed withdrawal ends the matching shortcut or edit hold even
 * when the row has left the mirror. Keep unresolved offer results. */
static size_t retire_withdrawn_actions(sl_t *self, size_t index) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl->backend;
  const sl_queue_request_t withdrawal = backend->pending[index].value;
  size_t edit;
  for (edit = backend->pending_count; edit-- > 0;) {
    backend_pending_t *pending = backend->pending + edit;
    int release = rejected_release(pending);
    const char *revision, *token;
    if (pending->value.operation == SL_QUEUE_OFFER) {
      const char *id = pending->observed.offer_id[0]
                           ? pending->observed.offer_id
                           : pending->result_id;
      revision = pending->observed_revision[0] ? pending->observed_revision
                                               : pending->result_revision;
      if (id && revision && !strcmp(id, withdrawal.item_id) &&
          !strcmp(revision, withdrawal.item_revision))
        cancel_offer_action(self, pending);
      continue;
    }
    if (!release && !awaiting_acquisition(pending))
      continue;
    if (strcmp(pending->value.item_id, withdrawal.item_id))
      continue;
    revision =
        release ? pending->value.item_revision : pending->result_revision;
    token = release ? pending->value.edit_token : pending->result_token;
    if (strcmp(revision, withdrawal.item_revision) &&
        (!withdrawal.edit_token || strcmp(token, withdrawal.edit_token)))
      continue;
    discard_edit_input(self, pending->edit_intent);
    request_remove(backend, edit);
    index -= edit < index;
  }
  return index;
}

static void track_approval(backend_entry_t *entry,
                           sl_queue_request_id_t request_id,
                           const char *waiting_revision) {
  saved_approval_t *approval = &entry->approval;
  memset(approval, 0, sizeof(*approval));
  approval->request_id = request_id;
  approval->failed = !request_id;
  if (waiting_revision && strcmp(entry->value.revision, waiting_revision))
    memcpy(approval->waiting_revision, waiting_revision,
           strlen(waiting_revision) + 1);
}

int sl_queue_backend_request_impl(sl_t *self, const sl_queue_request_t *input,
                                  sl_queue_request_id_t *out) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  backend_pending_t pending;
  backend_entry_t *entry;
  int status;
  if (out)
    *out = 0;
  if (!backend || !input || backend->callback_active || impl->history_busy ||
      input->operation < SL_QUEUE_OFFER ||
      input->operation > SL_QUEUE_RESOLVE || !token(input->item_id, 1) ||
      !token(input->item_revision, 1) || !token(input->queue_revision, 1) ||
      !token(input->edit_token, 1) ||
      (input->mode != SL_PROMPT_QUEUE_MODE_QUEUED &&
       input->mode != SL_PROMPT_QUEUE_MODE_STEER) ||
      input->enabled < 0 || input->enabled > 1 ||
      (input->text && strlen(input->text) > impl->line_max_len))
    return error(self, SL_ERROR_INVALID,
                 "invalid or reentrant backend request");
  if (!(backend->callbacks.capabilities & (1UL << input->operation)))
    return sl_backend_unsupported(self);
  if (!backend->synchronized && input->operation != SL_QUEUE_SYNCHRONIZE &&
      input->operation != SL_QUEUE_RESOLVE)
    return error(self, SL_ERROR_NOT_READY,
                 "queue backend needs synchronization");
  if (input->operation == SL_QUEUE_RESOLVE) {
    size_t index;
    for (index = 0; index < backend->pending_count; ++index)
      if (backend->pending[index].value.request_id ==
              input->target_request_id &&
          !backend->pending[index].pending &&
          backend->pending[index].status == SL_QUEUE_UNKNOWN)
        break;
    if (index == backend->pending_count)
      return error(self, SL_ERROR_INVALID,
                   "RESOLVE needs an original unknown request identity");
  }
  entry = find(backend, input->item_id);
  if (item_busy(backend, input->item_id))
    return error(self, SL_ERROR_NOT_READY,
                 "an item operation is awaiting its outcome");
  if (input->operation == SL_QUEUE_WITHDRAW && entry) {
    const char *target =
        input->item_revision ? input->item_revision : entry->value.revision;
    if ((entry->withdrawn && !strcmp(target, entry->value.revision)) ||
        !strcmp(target, entry->waiting_withdrawal_revision))
      return error(self, SL_ERROR_NOT_READY,
                   "backend withdrawal already requested for this revision");
  }
  if (reserved_operation(input->operation)) {
    size_t index;
    /* Acknowledgement can arrive before the ordered snapshot. */
    if (input->operation == SL_QUEUE_SYNCHRONIZE && backend->snapshot_request)
      return error(self, SL_ERROR_NOT_READY,
                   "backend synchronization snapshot still outstanding");
    for (index = 0; index < backend->pending_count; ++index)
      if (backend->pending[index].value.operation == input->operation)
        return error(self, SL_ERROR_NOT_READY,
                     "backend control request already outstanding");
  } else if (!ordinary_slot_available(backend, 0))
    return error(self, SL_ERROR_FULL, "backend request retention is full");
  if (backend->serial == ULONG_MAX)
    return error(self, SL_ERROR_FULL, "backend request identities exhausted");
  if (input->operation >= SL_QUEUE_BEGIN_EDIT &&
      input->operation <= SL_QUEUE_SET_INTENT && !entry)
    return error(self, SL_ERROR_CONFLICT,
                 "backend queue item is not in the view");
  if (entry && entry->value.held &&
      (input->operation == SL_QUEUE_BEGIN_EDIT ||
       input->operation == SL_QUEUE_APPROVE ||
       input->operation == SL_QUEUE_WITHDRAW)) {
    size_t index;
    for (index = 0; backend->entries + index != entry; ++index)
      if (backend->entries[index].value.held)
        return error(self, SL_ERROR_CONFLICT,
                     "approval actions must follow backend FIFO order");
  }
  if ((input->operation == SL_QUEUE_END_EDIT ||
       input->operation == SL_QUEUE_ABORT_EDIT) &&
      (!entry->value.edit_held || !entry->value.edit_token))
    return error(self, SL_ERROR_CONFLICT,
                 "backend edit hold is not owned by this attachment");
  if ((input->operation == SL_QUEUE_OFFER ||
       input->operation == SL_QUEUE_END_EDIT) &&
      (!input->text || !*input->text))
    return error(self, SL_ERROR_INVALID,
                 "backend offer/replacement needs text");
  memset(&pending, 0, sizeof(pending));
  pending.value = *input;
  pending.value.request_id = ++backend->serial;
  pending.value.item_revision = input->item_revision ? input->item_revision
                                : entry              ? entry->value.revision
                                                     : NULL;
  pending.value.queue_revision =
      input->queue_revision ? input->queue_revision : backend->revision;
  pending.value.edit_token = input->edit_token ? input->edit_token
                             : entry           ? entry->value.edit_token
                                               : NULL;
  if (retain_request(&pending))
    return error(self, SL_ERROR_NOMEM, "cannot retain backend request");
  pending.pending = 1;
  /* A hold or withdrawal changes an existing row. Only announce it if
   * the round trip outlasts the configured delay, even on a visible queue. */
  if (input->operation == SL_QUEUE_BEGIN_EDIT ||
      input->operation == SL_QUEUE_WITHDRAW)
    pending.display_started = sl_queue_display_now();
  else
    pending.display_started = sl_queue_display_start(impl);
  backend->callback_active = 1;
  backend->active_request = &pending;
  status = backend->callbacks.request(backend->context, &pending.value);
  backend->active_request = NULL;
  backend->callback_active = 0;
  if (status != SL_OK) {
    request_free(&pending);
    return error(self, status, "queue bridge did not accept the request");
  }
  if (out)
    *out = pending.value.request_id;
  if (pending.value.operation == SL_QUEUE_APPROVE ||
      pending.value.operation == SL_QUEUE_WITHDRAW) {
    /* Either explicit action supersedes Alt-Enter at handoff. A rejected
     * withdrawal can restore the row before the next editor pump, but
     * must never restore permission to approve it. */
    size_t index;
    for (index = 0; index < backend->pending_count; ++index) {
      backend_pending_t *save = backend->pending + index;
      if (awaiting_approval(save) &&
          !strcmp(save->result_id, pending.value.item_id) &&
          !strcmp(save->result_revision, pending.value.item_revision)) {
        /* Once the subscription has shown the save, follow its text
         * through metadata changes. Never wait for an old revision again. */
        if (pending.value.operation == SL_QUEUE_APPROVE &&
            (!save->seen || !strcmp(entry->value.text, save->value.text)))
          track_approval(entry, pending.value.request_id,
                         save->seen ? NULL : save->result_revision);
        request_remove(backend, index);
        break;
      }
    }
  }
  backend->pending[backend->pending_count++] = pending;
  if (input->operation == SL_QUEUE_WITHDRAW)
    update_withdrawal(impl, entry, &pending);
  if (input->operation == SL_QUEUE_SYNCHRONIZE) {
    size_t index;
    backend->snapshot_request = pending.value.request_id;
    /* A gap recovery also covers mutations accepted before this handoff.
     * Acknowledgements arriving afterwards may postdate its snapshot. */
    for (index = 0; index < backend->pending_count; ++index)
      if (awaiting_approval(&backend->pending[index]) ||
          awaiting_acquisition(&backend->pending[index]) ||
          accepted_offer_action(&backend->pending[index]) ||
          rejected_release(&backend->pending[index]))
        backend->pending[index].sync_requested = 1;
  }
  return SL_OK;
}

int sl_queue_backend_result_impl(sl_t *self, const sl_queue_result_t *result) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  backend_pending_t *pending;
  size_t index;
  char *reason, *id, *revision, *edit_token;
  if (!backend || backend->callback_active || impl->history_busy || !result ||
      !result->request_id || result->request_id > backend->serial ||
      result->status < SL_QUEUE_ACCEPTED || result->status > SL_QUEUE_UNKNOWN ||
      !token(result->item_id, 1) || !token(result->item_revision, 1) ||
      !token(result->edit_token, 1) ||
      (result->reason && strlen(result->reason) > impl->line_max_len))
    return error(self, SL_ERROR_INVALID,
                 "invalid or reentrant backend response");
  for (index = 0; index < backend->pending_count; ++index)
    if (backend->pending[index].value.request_id == result->request_id)
      break;
  if (index == backend->pending_count)
    return SL_OK;
  pending = backend->pending + index;
  if (!pending->pending && pending->status != SL_QUEUE_UNKNOWN)
    return SL_OK;
  if (result->status == SL_QUEUE_ACCEPTED &&
      pending->value.operation <= SL_QUEUE_SET_INTENT &&
      (!result->item_id || !result->item_revision ||
       (pending->value.item_id &&
        strcmp(pending->value.item_id, result->item_id))))
    return error(
        self, SL_ERROR_INVALID,
        "backend acknowledgement needs the requested item identity/revision");
  if (result->status == SL_QUEUE_ACCEPTED &&
      pending->value.operation == SL_QUEUE_BEGIN_EDIT &&
      (!result->item_id || !result->item_revision || !result->edit_token))
    return error(self, SL_ERROR_INVALID,
                 "edit response needs identity, revision and token");
  reason = copy(result->reason);
  id = copy(result->item_id);
  revision = copy(result->item_revision);
  edit_token = copy(result->edit_token);
  if ((result->reason && !reason) || (result->item_id && !id) ||
      (result->item_revision && !revision) ||
      (result->edit_token && !edit_token)) {
    free(reason);
    free(id);
    free(revision);
    free(edit_token);
    return error(self, SL_ERROR_NOMEM, "cannot retain backend response");
  }
  free(pending->reason);
  free(pending->result_id);
  free(pending->result_revision);
  free(pending->result_token);
  pending->reason = reason;
  pending->result_id = id;
  pending->result_revision = revision;
  pending->result_token = edit_token;
  pending->pending = 0;
  pending->status = result->status;
  if (result->status == SL_QUEUE_UNKNOWN &&
      pending->edit_intent == BACKEND_EDIT_WAIT)
    pending->edit_intent = BACKEND_EDIT_RECOVER;
  /* A result never recreates an evicted row or leaves a record outside
   * the bounded view. Duplicate effects are prevented by the backend. */
  if (pending->value.operation == SL_QUEUE_WITHDRAW) {
    update_withdrawal(impl, find(backend, pending->value.item_id), pending);
    if (result->status == SL_QUEUE_ACCEPTED) {
      index = retire_withdrawn_actions(self, index);
      pending = backend->pending + index;
    }
  }
  if (awaiting_approval(pending) &&
      !strcmp(pending->observed_revision, pending->result_revision))
    pending->seen = 1;
  if (result->status == SL_QUEUE_ACCEPTED &&
      pending->value.operation == SL_QUEUE_BEGIN_EDIT &&
      (pending->abandoned || !strcmp(pending->observed_revision, revision)) &&
      !strcmp(pending->observed.edit_token, edit_token))
    pending->seen = 1;
  if (pending->value.operation == SL_QUEUE_SYNCHRONIZE &&
      result->status != SL_QUEUE_ACCEPTED &&
      backend->snapshot_request == result->request_id)
    fail_snapshot(self, 0);
  if (result->reason)
    (void)error(self, SL_OK, result->reason);
  if (result->status == SL_QUEUE_REJECTED) {
    /* A rejected edit cannot leave input queued for chat. The original
     * text of a rejected proposal remains available for recovery. */
    discard_edit_input(self, pending->edit_intent);
    pending->edit_intent = BACKEND_EDIT_NONE;
    if (pending->value.operation == SL_QUEUE_APPROVE) {
      backend_entry_t *entry = find(backend, pending->value.item_id);
      if (entry && entry->value.held &&
          entry->approval.request_id == result->request_id)
        entry->approval.failed = 1;
    }
  }
  if (result->status == SL_QUEUE_ACCEPTED) {
    int history_status = SL_OK;
    if (impl->history_auto_add && pending->value.operation == SL_QUEUE_OFFER)
      history_status = sl_history_add(self, pending->value.text);
    /* Retain an acknowledgement while a native action depends on it. */
    if (pending->value.operation == SL_QUEUE_ABORT_EDIT ||
        (!pending->edit_intent && !pending->want_steer &&
         !pending->want_approve && !pending->abandoned))
      request_remove(backend, index);
    return history_status;
  }
  if ((result->status == SL_QUEUE_REJECTED ||
       result->status == SL_QUEUE_UNKNOWN) &&
      (pending->value.operation == SL_QUEUE_SYNCHRONIZE ||
       pending->value.operation == SL_QUEUE_RESOLVE))
    request_remove(backend, index);
  else if (result->status == SL_QUEUE_REJECTED && !pending->value.text &&
           !rejected_release(pending))
    request_remove(backend, index);
  return SL_OK;
}

/* Prepare a complete replacement before changing the current editor/cache. */
static int mirror_commit(sl_t *self, backend_entry_t *entries, size_t count,
                         char *revision, const sl_queue_change_t *change) {
  sl_impl_t *impl = editor(self);
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  sl_backend_t *backend = impl->backend;
  sl_prompt_queue_entry_t *items, edited;
  const char *changed_item = NULL;
  int snapshot = change->kind == SL_QUEUE_SNAPSHOT;
  int complete = count == change->total_count;
  int became_complete = complete && backend->count < backend->total;
  sl_prompt_id_t serial = queue->serial;
  /* The next Alt-A target may be hidden behind a form or draft. */
  sl_prompt_id_t head = sl_prompt_queue_approval_head(queue);
  size_t index, other, used = 0;
  int editing_index = -1;
  int preview_changed = 0;
  int approval_changed = 0;
  memset(&edited, 0, sizeof(edited));
  items = calloc(count + 1, sizeof(*items));
  if (!items)
    return SL_ERROR_NOMEM;
  for (index = 0; index < count; ++index) {
    backend_entry_t *before = find(backend, entries[index].value.id);
    sl_prompt_queue_entry_t *out;
    for (other = 0; other < index; ++other)
      if (!strcmp(entries[other].value.id, entries[index].value.id))
        goto invalid;
    if (before) {
      entries[index].local_id = before->local_id;
      entries[index].display_started = before->display_started;
      if (!strcmp(before->value.revision, entries[index].value.revision))
        entries[index].withdrawn = before->withdrawn;
      if (!strcmp(before->waiting_withdrawal_revision,
                  entries[index].value.revision))
        entries[index].withdrawn = 1;
      else if (*before->waiting_withdrawal_revision)
        memcpy(entries[index].waiting_withdrawal_revision,
               before->waiting_withdrawal_revision, TOKEN_CAP);
      /* An explicit approval and its rejection can both precede the
       * saved text. Only attach the notice to the acknowledged revision.
       * After that, metadata-only changes keep it with the same text. */
      if (entries[index].value.held &&
          (*before->approval.waiting_revision ||
           !strcmp(before->value.text, entries[index].value.text))) {
        entries[index].approval = before->approval;
        if (!strcmp(before->approval.waiting_revision,
                    entries[index].value.revision))
          entries[index].approval.waiting_revision[0] = '\0';
      }
      if (before->local_id == head || before->local_id == queue->approval_id ||
          before->local_id == queue->approval_preview_id) {
        int changed = strcmp(before->value.text, entries[index].value.text) ||
                      before->value.mode != entries[index].value.mode;
        if (before->local_id == queue->approval_preview_id && changed)
          preview_changed = 1;
        if ((before->local_id == head ||
             before->local_id == queue->approval_id) &&
            (changed ||
             strcmp(before->value.revision, entries[index].value.revision)))
          approval_changed = 1;
      }
    } else {
      if (serial == ULONG_MAX)
        goto invalid;
      entries[index].local_id = ++serial;
      entries[index].display_started = sl_queue_display_start(impl);
    }
    if (entries[index].local_id == queue->editing.info.id &&
        entries[index].value.edit_held && entries[index].value.edit_token &&
        before && before->value.edit_token &&
        !strcmp(entries[index].value.edit_token, before->value.edit_token)) {
      out = &edited;
      editing_index = (int)used;
    } else
      out = items + used++;
    out->text = copy(entries[index].value.text);
    out->display_started = entries[index].display_started;
    if (!out->text)
      goto nomem;
    out->info.id = entries[index].local_id;
    out->info.mode = entries[index].value.mode;
    out->info.held = entries[index].value.held;
    out->info.policy.executable = entries[index].value.ready;
    out->info.policy.enqueue = entries[index].value.action;
    out->info.stopped = entries[index].value.stopped;
  }
  for (index = 0; index < (size_t)queue->len; ++index)
    free(queue->items[index].text);
  free(queue->items);
  free(queue->editing.text);
  queue->items = items;
  queue->len = (int)used;
  queue->cap = (int)count + 1;
  queue->serial = serial;
  if (preview_changed)
    queue->approval_preview_id = 0;
  if (queue->editing.info.id && editing_index < 0)
    (void)error(self, SL_ERROR_CONFLICT,
                "backend edit ended; unsent text remains in the draft");
  queue->editing = edited;
  queue->editing_index = editing_index < 0 ? 0 : editing_index;
  /* Observe each transition, even if a later delta in this callback
   * restores the same head before the editor next handles input. */
  if (approval_changed || head != sl_prompt_queue_approval_head(queue))
    sl_prompt_queue_approval_changed(queue);
  queue->stopped = change->stopped;
  queue->auto_approval = change->auto_approval;
  /* Match borrowed IDs before releasing mirror or request storage. */
  if (change->kind == SL_QUEUE_UPSERT)
    changed_item = entries[change->index].value.id;
  else if (change->kind == SL_QUEUE_REMOVE)
    changed_item = change->item_id;
  for (index = 0; index < backend->pending_count; ++index) {
    backend_pending_t *pending = backend->pending + index;
    int acquisition = pending->value.operation == SL_QUEUE_BEGIN_EDIT;
    int offer = pending->value.operation == SL_QUEUE_OFFER;
    int needs_item = acquisition || pending->want_approve ||
                     pending->value.operation == SL_QUEUE_SET_INTENT;
    int release = automatic_release(pending);
    int same_item = changed_item && (needs_item || release) &&
                    !strcmp(changed_item, pending->value.item_id);
    int query_predates_edit =
        backend->snapshot_request &&
        backend->snapshot_request < pending->value.request_id;
    /* A snapshot can hide an observed hold even if its query was too old
     * to establish that the hold is gone. */
    int missing = acquisition && snapshot &&
                  (pending->pending || pending->status == SL_QUEUE_UNKNOWN ||
                   (backend->snapshot_request && !pending->sync_requested)) &&
                  !find_entry(entries, count, pending->value.item_id);
    /* Even a count-only delta can prove an evicted item is gone. Record
     * that proof before another update can make the window partial again. */
    if (became_complete && !snapshot && acquisition &&
        pending->status != SL_QUEUE_UNKNOWN &&
        !find_entry(entries, count, pending->value.item_id)) {
      pending->seen = 1;
      continue;
    }
    if (release) {
      /* The hold can end before or after the abort result. Eviction
       * alone cannot prove release or undo an observed token change. */
      if (same_item || became_complete || change->kind == SL_QUEUE_SNAPSHOT) {
        const backend_entry_t *item =
            find_entry(entries, count, pending->value.item_id);
        /* A snapshot from before the rejection can still arrive now. Only
         * a query sent after rejection can settle absence in a partial view. */
        int fresh =
            change->kind == SL_QUEUE_SNAPSHOT && pending->sync_requested;
        if (item)
          pending->seen = !matches_hold_token(pending, item);
        else if (complete || fresh)
          pending->seen = 1;
        else
          pending->sync_requested = 0;
      }
      continue;
    }
    if (missing ||
        (acquisition && same_item && change->kind == SL_QUEUE_REMOVE)) {
      /* A complete view from the original subscription can prove removal
       * before acceptance. A reconnect snapshot can predate the result of
       * an UNKNOWN request. A partial or older view only hides the hold. */
      if (complete && (!snapshot || (pending->pending && !query_predates_edit)))
        pending->seen = 1;
      else if (matches_hold_token(pending,
                                  find(backend, pending->value.item_id))) {
        /* Any earlier snapshot described the hold before this eviction. */
        pending->sync_requested = 0;
        pending->seen = 0;
        pending->observed_revision[0] = 0;
        pending->observed.edit_token[0] = 0;
      }
      continue;
    }
    if (pending->value.request_id == change->request_id) {
      if (offer) {
        /* A queue-wide change can precede the offer's insertion.
         * Keep the backend ID of the row even if it is later evicted. */
        if (change->kind == SL_QUEUE_UPSERT && count > backend->count &&
            !pending->observed.offer_id[0]) {
          const char *revision = entries[change->index].value.revision;
          memcpy(pending->observed.offer_id, changed_item,
                 strlen(changed_item) + 1);
          memcpy(pending->observed_revision, revision, strlen(revision) + 1);
          pending->seen = 1;
        }
      } else if (!needs_item || same_item) {
        pending->seen = 1;
      }
    }
    if (pending->pending || pending->status != SL_QUEUE_ACCEPTED)
      continue;
    /* Untagged subscription updates can expose and then supersede the
     * acquired revision before the next pump. Record it while visible. */
    if (acquisition && same_item &&
        (!strcmp(change->entries[0].revision, pending->result_revision) ||
         (pending->abandoned &&
          matches_hold_token(pending, entries + change->index))))
      pending->seen = 1;
    /* A snapshot can confirm a hold by showing its token. Absence can
     * settle an accepted acquisition only on reconnect or from a query
     * handed off after acceptance. */
    if (snapshot &&
        (pending->sync_requested || pending->await_reconnect_snapshot ||
         (acquisition &&
          (!backend->snapshot_request ||
           matches_hold_token(
               pending, find_entry(entries, count, pending->value.item_id))))))
      pending->seen = 1;
  }
  entries_free(backend->entries, backend->count);
  backend->entries = entries;
  backend->count = count;
  backend->total = change->total_count;
  free(backend->revision);
  backend->revision = revision;
  backend->synchronized = 1;
  if (change->kind == SL_QUEUE_SNAPSHOT) {
    backend->needs_sync = 0;
    backend->snapshot_request = 0;
  }
  /* Ordered item updates can precede their independent edit results.
   * Keep the first owned hold or unlocked save until the result identifies
   * it, even if a later update supersedes it before the next pump. */
  if (change->kind != SL_QUEUE_STATE) {
    for (index = 0; index < backend->pending_count; ++index) {
      backend_pending_t *pending = backend->pending + index;
      const backend_entry_t *item;
      /* Until acceptance the request itself tracks a future withdrawal.
       * It must not replace an earlier confirmed one on another revision. */
      if (pending->pending && pending->value.operation == SL_QUEUE_WITHDRAW)
        update_withdrawal(impl, find(backend, pending->value.item_id), pending);
      if (pending->value.operation == SL_QUEUE_BEGIN_EDIT &&
          (pending->pending || pending->status == SL_QUEUE_UNKNOWN) &&
          !pending->observed_revision[0] && change->kind != SL_QUEUE_REMOVE) {
        item = change->kind == SL_QUEUE_UPSERT
                   ? entries + change->index
                   : find(backend, pending->value.item_id);
        if (item && item->value.edit_token &&
            !strcmp(item->value.id, pending->value.item_id)) {
          memcpy(pending->observed_revision, item->value.revision,
                 strlen(item->value.revision) + 1);
          memcpy(pending->observed.edit_token, item->value.edit_token,
                 strlen(item->value.edit_token) + 1);
        }
      }
      if (!pending->want_approve)
        continue;
      item = find(backend, pending->value.item_id);
      if (!item || !item->value.held) {
        /* A new hold always needs a new decision. Keep unacknowledged
         * requests until their result arrives, even after losing the hold. */
        if (awaiting_approval(pending))
          request_remove(backend, index--);
        else
          pending->want_approve = 0;
      } else if (awaiting_approval(pending)) {
        if (!strcmp(item->value.revision, pending->result_revision))
          pending->seen = 1;
      } else if (!pending->observed_revision[0] && !item->value.edit_held &&
                 !strcmp(item->value.text, pending->value.text)) {
        memcpy(pending->observed_revision, item->value.revision,
               strlen(item->value.revision) + 1);
      }
    }
  }
  return SL_OK;
invalid:
  for (index = 0; index < used; ++index)
    free(items[index].text);
  free(items);
  free(edited.text);
  return SL_ERROR_INVALID;
nomem:
  for (index = 0; index < used; ++index)
    free(items[index].text);
  free(items);
  free(edited.text);
  return SL_ERROR_NOMEM;
}

int sl_queue_backend_update_impl(sl_t *self, const sl_queue_change_t *change) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  backend_entry_t *entries, *existing;
  size_t count, index, source = 0, at = 0;
  char *revision;
  int status;
  if (!backend || backend->callback_active || impl->history_busy || !change ||
      change->kind < SL_QUEUE_SNAPSHOT || change->kind > SL_QUEUE_DISCONNECTED)
    return error(self, SL_ERROR_INVALID, "invalid or reentrant backend update");
  if (change->kind == SL_QUEUE_DISCONNECTED) {
    backend->synchronized = 0;
    backend->needs_sync = 0;
    backend->snapshot_request = 0;
    for (index = 0; index < backend->pending_count; ++index) {
      backend_pending_t *pending = backend->pending + index;
      pending->sync_requested = 0;
      pending->seen = 0;
      /* Chat can accept a draft now, including already deferred typing.
       * A recovered hold no longer owns input in the editor. */
      if (pending->edit_intent == BACKEND_EDIT_WAIT)
        pending->edit_intent = BACKEND_EDIT_RECOVER;
      /* Edit ownership is attachment-specific. An earlier subscription's
       * observation cannot settle a hold after reconnect. */
      if (pending->value.operation == SL_QUEUE_BEGIN_EDIT) {
        pending->observed_revision[0] = 0;
        pending->observed.edit_token[0] = 0;
      }
      if (pending->value.operation == SL_QUEUE_SYNCHRONIZE ||
          pending->value.operation == SL_QUEUE_RESOLVE) {
        request_remove(backend, index--);
        continue;
      }
      /* Accepted saves and cancelled acquisitions have known outcomes.
       * The reconnect snapshot settles the remaining approval or release. */
      pending->await_reconnect_snapshot = awaiting_approval(pending);
      if (pending->await_reconnect_snapshot ||
          (pending->abandoned && !pending->pending &&
           pending->status == SL_QUEUE_ACCEPTED))
        continue;
      if (pending->pending || pending->status == SL_QUEUE_ACCEPTED) {
        pending->pending = 0;
        pending->status = SL_QUEUE_UNKNOWN;
        if (pending->value.operation == SL_QUEUE_WITHDRAW)
          update_withdrawal(impl, find(backend, pending->value.item_id),
                            pending);
      }
    }
    return error(self, SL_OK,
                 "queue disconnected; request outcomes are unknown");
  }
  if (!token(change->revision, 0) || change->stopped < 0 ||
      change->stopped > 1 || change->auto_approval < 0 ||
      change->auto_approval > 1 ||
      ((change->kind == SL_QUEUE_REMOVE || change->kind == SL_QUEUE_STATE) &&
       change->count) ||
      (change->kind == SL_QUEUE_REMOVE && !token(change->item_id, 0)))
    return error(self, SL_ERROR_INVALID, "invalid backend queue state");
  if (backend->revision && !strcmp(change->revision, backend->revision) &&
      (change->kind != SL_QUEUE_SNAPSHOT ||
       (backend->synchronized && !backend->snapshot_request)))
    return SL_OK;
  if (change->kind == SL_QUEUE_SNAPSHOT && backend->revision &&
      backend->synchronized && !backend->snapshot_request)
    return error(
        self, SL_ERROR_CONFLICT,
        "unsolicited replacement snapshot would regress the subscription");
  if (change->kind != SL_QUEUE_SNAPSHOT &&
      (!backend->synchronized || !change->previous_revision ||
       strcmp(change->previous_revision, backend->revision))) {
    backend->synchronized = 0;
    backend->needs_sync = 1;
    return error(self, SL_ERROR_CONFLICT,
                 "backend revision gap; snapshot required");
  }
  existing = find(backend, change->item_id);
  count = change->kind == SL_QUEUE_SNAPSHOT ? change->count : backend->count;
  if (change->kind == SL_QUEUE_UPSERT) {
    if (change->count != 1 || !change->entries)
      return error(self, SL_ERROR_INVALID, "UPSERT needs one backend entry");
    existing = find(backend, change->entries[0].id);
    if (!existing)
      ++count;
    at = existing ? (size_t)(existing - backend->entries) : change->index;
    if (at >= count || (existing && change->index != at))
      return error(self, SL_ERROR_INVALID,
                   "backend UPSERT cannot reorder entries");
  } else if (change->kind == SL_QUEUE_REMOVE) {
    if (!existing) {
      backend->synchronized = 0;
      backend->needs_sync = 1;
      return error(self, SL_ERROR_CONFLICT,
                   "removed backend item is outside the view");
    }
    at = (size_t)(existing - backend->entries);
    --count;
  }
  if (count > (size_t)impl->prompt_queue.max_entries ||
      change->total_count < count ||
      (change->kind == SL_QUEUE_SNAPSHOT && count && !change->entries))
    return error(self, SL_ERROR_FULL,
                 "backend update exceeds the bounded mirror");
  entries = calloc(count + 1, sizeof(*entries));
  revision = copy(change->revision);
  if (!entries || !revision) {
    free(entries);
    free(revision);
    return SL_ERROR_NOMEM;
  }
  for (index = 0; index < count; ++index) {
    const sl_queue_entry_t *value;
    if (change->kind == SL_QUEUE_SNAPSHOT)
      value = change->entries + index;
    else if (change->kind == SL_QUEUE_UPSERT && index == at) {
      value = change->entries;
      if (existing)
        ++source;
    } else {
      if (change->kind == SL_QUEUE_REMOVE && source == at)
        ++source;
      value = &backend->entries[source++].value;
    }
    status = entry_copy(entries + index, value, impl->line_max_len);
    if (status != SL_OK) {
      entries_free(entries, count);
      free(revision);
      return error(self, status, "cannot copy bounded backend update");
    }
  }
  status = mirror_commit(self, entries, count, revision, change);
  if (status != SL_OK) {
    entries_free(entries, count);
    free(revision);
    return error(self, status, "cannot commit backend update");
  }
  return SL_OK;
}

int sl_queue_backend_info_impl(const sl_t *self, sl_queue_backend_info_t *out) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  if (!impl || !out)
    return SL_ERROR_INVALID;
  memset(out, 0, sizeof(*out));
  if (backend) {
    out->enabled = 1;
    out->synchronized = backend->synchronized;
    out->revision = backend->revision;
    out->visible_count = backend->count;
    out->total_count = backend->total;
    out->pending_count = backend->pending_count;
  }
  return SL_OK;
}

int sl_queue_backend_pending_impl(const sl_t *self, size_t index,
                                  sl_queue_pending_info_t *out) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  backend_pending_t *pending;
  if (!backend || !out || index >= backend->pending_count)
    return SL_ERROR_INVALID;
  pending = backend->pending + index;
  out->request = pending->value;
  out->pending = pending->pending;
  out->status = pending->status;
  out->reason = pending->reason;
  return SL_OK;
}

int sl_queue_backend_entry_impl(const sl_t *self, size_t index,
                                sl_queue_entry_t *out) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  if (!backend || !out || index >= backend->count)
    return SL_ERROR_INVALID;
  *out = backend->entries[index].value;
  return SL_OK;
}

int sl_queue_backend_recover_impl(sl_t *self, sl_queue_request_id_t id) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  size_t index;
  if (!backend || backend->callback_active || impl->history_busy || impl->len ||
      impl->prompt_queue.editing.info.id)
    return SL_ERROR_INVALID;
  for (index = 0; index < backend->pending_count; ++index) {
    backend_pending_t *pending = backend->pending + index;
    if (pending->value.request_id != id)
      continue;
    if (pending->pending || pending->status != SL_QUEUE_REJECTED ||
        !pending->value.text)
      return error(self, SL_ERROR_NOT_READY,
                   "request outcome must be resolved before recovery");
    if (sl_set_buffer(self, pending->value.text) != SL_OK)
      return SL_ERROR_NOMEM;
    request_remove(backend, index);
    return SL_OK;
  }
  return SL_ERROR_INVALID;
}

static sl_queue_request_id_t newest_rejected(const sl_backend_t *backend) {
  size_t index = backend->pending_count;
  while (index) {
    const backend_pending_t *pending = backend->pending + --index;
    if (!pending->pending && pending->status == SL_QUEUE_REJECTED &&
        pending->value.text)
      return pending->value.request_id;
  }
  return 0;
}

/* A rejected draft can occupy the last slot needed to acquire an edit.
 * Keep recovery reachable without retargeting a focused approval. */
sl_queue_request_id_t sl_backend_required_recovery(const sl_impl_t *impl) {
  const sl_backend_t *backend = impl->backend;
  if (!backend || impl->prompt_queue.approval_focused ||
      backend->pending_count < backend->pending_limit ||
      ordinary_slot_available(backend, 0))
    return 0;
  return newest_rejected(backend);
}

/* A native acquisition can need cleanup before the editor even opens.
 * Typed requests leave that lifecycle to the host. */
static int can_acquire_edit(const sl_backend_t *backend) {
  const unsigned long required =
      (1UL << SL_QUEUE_BEGIN_EDIT) | (1UL << SL_QUEUE_ABORT_EDIT);
  return (backend->callbacks.capabilities & required) == required;
}

int sl_backend_action(sl_t *self, sl_prompt_id_t id, sl_queue_operation_t op) {
  sl_impl_t *impl = editor(self);
  backend_entry_t *entry = find_local(impl->backend, id);
  sl_queue_request_t request;
  int status;
  if (!entry)
    return SL_ERROR_CONFLICT;
  if (op == SL_QUEUE_BEGIN_EDIT && !can_acquire_edit(impl->backend))
    return sl_backend_unsupported(self);
  if (op == SL_QUEUE_BEGIN_EDIT && !edit_continuation_available(impl->backend))
    return error(self, SL_ERROR_FULL,
                 "backend edit continuation limit reached");
  memset(&request, 0, sizeof(request));
  request.operation = op;
  request.item_id = entry->value.id;
  request.mode = entry->value.mode;
  if (op == SL_QUEUE_SET_INTENT)
    request.mode = SL_PROMPT_QUEUE_MODE_STEER;
  status = sl_queue_backend_request_impl(self, &request, NULL);
  if (status == SL_OK && op == SL_QUEUE_BEGIN_EDIT)
    impl->backend->pending[impl->backend->pending_count - 1].edit_intent =
        BACKEND_EDIT_WAIT;
  return status;
}

/* The subscription can still contain a withdrawn revision until REMOVE.
 * Select from the same rows the editor can display. */
static sl_prompt_id_t newest_visible(const sl_impl_t *impl) {
  int index = impl->prompt_queue.len;
  while (index) {
    --index;
    if (!sl_backend_withdrawing(impl, index))
      return impl->prompt_queue.items[index].info.id;
  }
  return 0;
}

/* Before acknowledgement a tagged UPSERT can already identify an offer.
 * A shortcut must skip it if that row has since been withdrawn. */
static backend_pending_t *newest_pending_target(sl_backend_t *backend,
                                                int edit) {
  size_t index = backend->pending_count;
  while (index) {
    backend_pending_t *pending = backend->pending + --index;
    if (!pending->pending)
      continue;
    if (pending->value.operation == SL_QUEUE_OFFER) {
      if (pending->observed.offer_id[0]) {
        backend_entry_t *entry = find(backend, pending->observed.offer_id);
        if (!entry || entry->withdrawn)
          continue;
        memcpy(pending->observed_revision, entry->value.revision,
               strlen(entry->value.revision) + 1);
      }
      return pending;
    }
    if (edit && pending->value.operation == SL_QUEUE_SET_INTENT)
      return pending;
  }
  return NULL;
}

int sl_backend_edit_newest(sl_t *self) {
  sl_impl_t *impl = editor(self);
  sl_prompt_id_t id;
  sl_queue_request_id_t rejected;
  backend_pending_t *pending;
  int status;
  if (impl->len || impl->prompt_queue.editing.info.id)
    return SL_ERROR_NOT_READY;
  rejected = newest_rejected(impl->backend);
  if (rejected)
    return sl_queue_backend_recover_impl(self, rejected);
  pending = newest_pending_target(impl->backend, 1);
  if (pending) {
    if (can_acquire_edit(impl->backend)) {
      pending->edit_intent = BACKEND_EDIT_WAIT;
      return SL_OK;
    }
    status = sl_backend_unsupported(self);
  } else {
    id = newest_visible(impl);
    if (!id)
      return SL_ERROR_INVALID;
    status = sl_backend_action(self, id, SL_QUEUE_BEGIN_EDIT);
  }
  /* The shortcut had an edit target. Its input cannot become a chat draft
   * if the bridge refuses or cannot support the edit. */
  if (status != SL_OK)
    discard_edit_input(self, BACKEND_EDIT_WAIT);
  return status;
}

int sl_backend_promote_newest(sl_t *self) {
  sl_impl_t *impl = editor(self);
  sl_prompt_id_t id;
  backend_pending_t *pending;
  if (!(impl->backend->callbacks.capabilities & (1UL << SL_QUEUE_SET_INTENT)))
    return sl_backend_unsupported(self);
  pending = newest_pending_target(impl->backend, 0);
  if (pending) {
    pending->want_steer = 1;
    return SL_OK;
  }
  id = newest_visible(impl);
  return id ? sl_backend_action(self, id, SL_QUEUE_SET_INTENT) : SL_OK;
}

int sl_backend_withdrawing(const sl_impl_t *impl, int index) {
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  if (!impl->backend)
    return 0;
  /* The editor takes its row out of the ordered mirror projection. */
  if (queue->editing.info.id && index >= queue->editing_index)
    ++index;
  return impl->backend->entries[index].withdrawn;
}

int sl_backend_wait_edit(const sl_impl_t *impl) {
  size_t i;
  if (!impl->backend || !edit_input_available(impl))
    return 0;
  for (i = 0; i < impl->backend->pending_count; ++i) {
    backend_pending_t *p = impl->backend->pending + i;
    if ((p->pending || p->status == SL_QUEUE_ACCEPTED) && !p->abandoned &&
        p->edit_intent == BACKEND_EDIT_WAIT)
      return 1;
  }
  return 0;
}
int sl_backend_reading_paste(const sl_impl_t *impl) {
  return impl->backend && impl->backend->reading_paste;
}
int sl_backend_item_pending(const sl_impl_t *impl) {
  size_t i;
  if (!impl->backend)
    return 0;
  for (i = 0; i < impl->backend->pending_count; ++i) {
    backend_pending_t *p = impl->backend->pending + i;
    if (p->pending && p->value.operation >= SL_QUEUE_BEGIN_EDIT &&
        p->value.operation <= SL_QUEUE_SET_INTENT)
      return 1;
  }
  return 0;
}
int sl_backend_has_keys(const sl_impl_t *impl) {
  return impl->backend && impl->backend->key_count;
}
int sl_backend_review_pending(const sl_impl_t *impl) {
  return impl->backend && impl->backend->review_openers;
}
int sl_backend_wait_keys(const sl_impl_t *impl) {
  return sl_backend_wait_edit(impl) ||
         (sl_backend_has_keys(impl) && sl_backend_item_pending(impl));
}
static int review_opener(int key, const sl_review_target_t *review) {
  return key == SL_KEY_ALT_A && (review->id || review->inline_id);
}
int sl_backend_push_key(sl_t *self, int key, const char *bytes, size_t len,
                        int binding_done, sl_review_target_t review) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *b = impl->backend;
  backend_key_t *keys;
  size_t index;
  /* Leave room for bracketed-paste framing and ordinary edit controls around
   * a full-size draft while keeping deferred keyboard input bounded. */
  size_t limit = impl->line_max_len + SL_PENDING_INPUT_MAX;
  /* A malformed UTF-8 key has no decoded bytes. Discard it here so replay
   * cannot take continuation bytes from unrelated live terminal input. */
  if (key >= 128 && key < 256 && !len)
    return SL_OK;
  if (len > sizeof(b->keys[0].bytes) || b->key_count >= limit)
    return error(
        self, SL_ERROR_FULL,
        "input waiting for the edit hold exceeds the configured limit");
  if (b->key_count == b->key_capacity) {
    size_t capacity = b->key_capacity ? b->key_capacity * 2 : 32;
    if (capacity > limit)
      capacity = limit;
    if (capacity > (size_t)-1 / sizeof(*keys))
      return SL_ERROR_NOMEM;
    keys = malloc(capacity * sizeof(*keys));
    if (!keys)
      return SL_ERROR_NOMEM;
    for (index = 0; index < b->key_count; ++index)
      keys[index] = b->keys[(b->key_head + index) % b->key_capacity];
    free(b->keys);
    b->keys = keys;
    b->key_capacity = capacity;
    b->key_head = 0;
  }
  index = (b->key_head + b->key_count) % b->key_capacity;
  b->keys[index].key = key;
  b->keys[index].binding_done = binding_done;
  b->keys[index].review = review;
  b->keys[index].len = len;
  if (len)
    memcpy(b->keys[index].bytes, bytes, len);
  ++b->key_count;
  if (review_opener(key, &review))
    ++b->review_openers;
  if (key == SL_KEY_PASTE_BEGIN)
    b->reading_paste = 1;
  if (key == SL_KEY_PASTE_END)
    b->reading_paste = 0;
  return SL_OK;
}
int sl_backend_pop_key(sl_impl_t *impl, int *key, char *bytes, size_t *len,
                       int *binding_done, sl_review_target_t *review) {
  sl_backend_t *b = impl->backend;
  if (!b || !b->key_count)
    return 0;
  *key = b->keys[b->key_head].key;
  *binding_done = b->keys[b->key_head].binding_done;
  *review = b->keys[b->key_head].review;
  *len = b->keys[b->key_head].len;
  if (*len)
    memcpy(bytes, b->keys[b->key_head].bytes, *len);
  --b->key_count;
  if (review_opener(*key, review))
    --b->review_openers;
  /* Once replay catches up, the editor owns any unfinished paste and
   * consumes its terminator directly from the terminal. */
  if (!b->key_count)
    b->reading_paste = 0;
  b->key_head = b->key_count ? (b->key_head + 1) % b->key_capacity : 0;
  return 1;
}

int sl_backend_submit(sl_t *self, sl_prompt_queue_mode_t mode) {
  sl_impl_t *impl = editor(self);
  sl_queue_request_t request;
  char *text;
  int status, empty, approve = 0;
  if (sl_image_pending(impl))
    return SL_ERROR_NOT_READY;
  empty = sl_prompt_is_empty(impl);
  if (empty && !impl->prompt_queue.editing.info.id)
    return impl->len ? sl_set_buffer(self, "") : SL_OK;
  memset(&request, 0, sizeof(request));
  request.operation = SL_QUEUE_OFFER;
  request.mode = mode;
  if (impl->prompt_queue.editing.info.id) {
    backend_entry_t *entry =
        find_local(impl->backend, impl->prompt_queue.editing.info.id);
    if (!entry)
      return SL_ERROR_CONFLICT;
    request.operation = empty ? SL_QUEUE_WITHDRAW : SL_QUEUE_END_EDIT;
    request.item_id = entry->value.id;
    request.mode =
        mode == SL_PROMPT_QUEUE_MODE_STEER ? mode : entry->value.mode;
    request.enabled = !empty && mode == SL_PROMPT_QUEUE_MODE_STEER;
    request.edit_token = entry->value.edit_token;
    approve = request.enabled && entry->value.held;
    if (approve &&
        !(impl->backend->callbacks.capabilities & (1UL << SL_QUEUE_APPROVE)))
      return sl_backend_unsupported(self);
    if (approve && !edit_continuation_available(impl->backend))
      return error(self, SL_ERROR_FULL,
                   "backend edit continuation limit reached");
  }
  /* A withdrawal has no replacement draft to recover on rejection. */
  text = empty ? NULL : sl_prepare_prompt(self, impl->buf);
  if (!empty && !text)
    return SL_ERROR_NOMEM;
  request.text = text;
  status = sl_queue_backend_request_impl(self, &request, NULL);
  sl_free_string(self, text);
  if (status != SL_OK)
    return status;
  if (approve)
    impl->backend->pending[impl->backend->pending_count - 1].want_approve = 1;
  if (impl->prompt_queue.editing.info.id)
    sl_queue_cached_edit_restore(self);
  else {
    /* The proposal is already retained and handed off. Clearing must not
     * allocate a throwaway undo entry and fail after that commitment. */
    impl->buf[0] = '\0';
    impl->len = impl->cursor = 0;
    impl->edit.changed = 1;
    impl->preferred_column_valid = 0;
  }
  sl_history_nav_reset(impl);
  sl_edit_clear_undo(&impl->edit);
  return SL_OK;
}

int sl_backend_cancel_edit(sl_t *self) {
  sl_impl_t *impl = editor(self);
  backend_entry_t *entry =
      find_local(impl->backend, impl->prompt_queue.editing.info.id);
  sl_queue_request_t request;
  int status;
  if (!entry)
    return SL_ERROR_CONFLICT;
  memset(&request, 0, sizeof(request));
  request.operation = SL_QUEUE_ABORT_EDIT;
  request.item_id = entry->value.id;
  request.text = impl->buf;
  request.mode = entry->value.mode;
  status = sl_queue_backend_request_impl(self, &request, NULL);
  /* On failure/detach the backend edit hold remains authoritative. Preserve
   * the unsubmitted edit locally rather than releasing it on a timeout. */
  if (status == SL_OK)
    sl_queue_cached_edit_restore(self);
  return status;
}

/* A modal opener owns everything after it. Inline focus leaves ordinary
 * typing with chat, so remove only the focus shortcuts in that case. */
int sl_backend_dismiss_review(sl_impl_t *impl) {
  sl_backend_t *b = impl->backend;
  size_t i, kept = 0;
  if (!sl_backend_review_pending(impl) || b->reading_paste)
    return 0;
  for (i = 0; i < b->key_count; ++i) {
    const backend_key_t *queued = &b->keys[(b->key_head + i) % b->key_capacity];
    if (review_opener(queued->key, &queued->review)) {
      if (queued->review.id)
        break;
      continue;
    }
    if (kept != i)
      b->keys[(b->key_head + kept) % b->key_capacity] = *queued;
    ++kept;
  }
  b->key_count = kept;
  b->review_openers = 0;
  return 1;
}

void sl_backend_discard_keys(sl_impl_t *impl) {
  impl->backend->key_count = 0;
  impl->backend->review_openers = 0;
  impl->backend->key_head = 0;
  impl->backend->reading_paste = 0;
}

void sl_backend_cancel_waiting(sl_impl_t *impl) {
  sl_backend_t *backend = impl->backend;
  size_t i;
  if (!backend)
    return;
  sl_backend_discard_keys(impl);
  for (i = 0; i < backend->pending_count; ++i) {
    backend_pending_t *p = backend->pending + i;
    if (p->value.operation == SL_QUEUE_BEGIN_EDIT && p->edit_intent)
      p->abandoned = 1;
    p->edit_intent = BACKEND_EDIT_NONE;
    p->want_steer = p->want_approve = 0;
    if (!p->abandoned && !p->pending && p->status == SL_QUEUE_ACCEPTED)
      request_remove(backend, i--);
  }
}

static void request_synchronization(sl_t *self) {
  sl_backend_t *backend = editor(self)->backend;
  sl_queue_request_t request = {0};
  size_t index;
  if (!backend->needs_sync || backend->snapshot_request)
    return;
  /* The previous snapshot can arrive before its acknowledgement. Wait for
   * that reserved request slot to become available. */
  for (index = 0; index < backend->pending_count; ++index)
    if (backend->pending[index].value.operation == SL_QUEUE_SYNCHRONIZE)
      return;
  request.operation = SL_QUEUE_SYNCHRONIZE;
  if (sl_queue_backend_request_impl(self, &request, NULL) != SL_OK)
    fail_snapshot(self, 1);
}

/* Results can precede ordered state. Query once after acceptance rather than
 * trusting a pre-acceptance reconnect snapshot or waiting for a lost delta. */
static int wait_for_snapshot(sl_t *self, backend_pending_t *pending) {
  sl_backend_t *backend = editor(self)->backend;
  if (!backend->snapshot_request && !pending->sync_requested) {
    pending->sync_requested = 1;
    backend->needs_sync = 1;
    request_synchronization(self);
  }
  if (pending->sync_requested && !backend->snapshot_request &&
      !backend->needs_sync) {
    (void)error(self, SL_ERROR_NOT_READY,
                "accepted item is unavailable; queue synchronization failed");
    return 0;
  }
  return 1;
}

static size_t defer_approval(sl_backend_t *backend, size_t index) {
  backend_pending_t *pending = backend->pending + index;
  size_t other;
  pending->deferred_approval = 1;
  for (other = 0; other < backend->pending_count; ++other) {
    const backend_pending_t *other_save = backend->pending + other;
    if (other != index && other_save->deferred_approval &&
        !strcmp(other_save->result_id, pending->result_id)) {
      /* Only the newest accepted save for the item can still need approval. */
      request_remove(backend, other < index ? other : index);
      return index - 1;
    }
  }
  return index;
}

int sl_backend_pump(sl_t *self) {
  sl_impl_t *impl = editor(self);
  sl_backend_t *backend = impl ? impl->backend : NULL;
  sl_queue_request_t request;
  size_t index;
  int redraw = 0, capacity_wait = 0, deferred_only = 0;
  if (!backend || backend->callback_active)
    return 0;
  request_synchronization(self);
  if (!backend->synchronized)
    return 0;
pump:
  for (index = 0; index < backend->pending_count; ++index) {
    backend_pending_t *pending = backend->pending + index;
    backend_entry_t *entry;
    int queue_index;
    int retry = rejected_release(pending);
    if (deferred_only && !pending->deferred_approval && !retry)
      continue;
    if (awaiting_approval(pending)) {
      sl_prompt_id_t approve = 0;
      entry = find(backend, pending->result_id);
      if (!entry || strcmp(entry->value.revision, pending->result_revision) ||
          entry->value.edit_held ||
          strcmp(entry->value.text, pending->value.text)) {
        if (!pending->seen) {
          /* A failed snapshot leaves the live subscription able to deliver
           * the saved revision. Waiting for it does not reserve a mutation. */
          if (!pending->deferred_approval &&
              !wait_for_snapshot(self, pending)) {
            if (entry && entry->value.held)
              index = defer_approval(backend, index);
            else {
              request_remove(backend, index--);
              redraw = 1;
            }
          }
          continue;
        }
        (void)error(self, SL_ERROR_CONFLICT,
                    "saved draft changed before it could be approved");
      } else if (entry->value.held && !entry->withdrawn) {
        /* An operation on the previous revision only delays Alt-Enter
         * until we can recheck the saved revision. */
        if (item_busy(backend, entry->value.id))
          continue;
        if (pending->deferred_approval &&
            !ordinary_slot_available(backend, 1)) {
          pending->seen = 1;
          capacity_wait = 1;
          continue;
        }
        approve = entry->local_id;
      }
      request_remove(backend, index--);
      if (approve &&
          sl_backend_action(self, approve, SL_QUEUE_APPROVE) == SL_OK) {
        track_approval(
            entry,
            backend->pending[backend->pending_count - 1].value.request_id,
            NULL);
        continue;
      }
      if (approve)
        track_approval(entry, 0, NULL);
      redraw = 1;
      continue;
    }
    if (accepted_offer_action(pending)) {
      sl_prompt_id_t local_id;
      backend_edit_intent_t edit;
      int steer;
      if (!pending->edit_intent && !pending->want_steer) {
        request_remove(backend, index--);
        redraw = 1;
        continue;
      }
      entry = find(backend, pending->result_id);
      if (!entry && !pending->seen && wait_for_snapshot(self, pending))
        continue;
      edit = pending->edit_intent;
      /* An offer may be visible and then withdrawn before its result.
       * Retire the action with its target, never redirect it to another row. */
      if (!entry || entry->withdrawn) {
        discard_edit_input(self, edit);
        request_remove(backend, index--);
        redraw = 1;
        continue;
      }
      local_id = entry->local_id;
      steer = pending->want_steer &&
              entry->value.mode != SL_PROMPT_QUEUE_MODE_STEER;
      request_remove(backend, index--);
      if (steer || edit) {
        if (sl_backend_action(self, local_id,
                              steer ? SL_QUEUE_SET_INTENT
                                    : SL_QUEUE_BEGIN_EDIT) == SL_OK)
          backend->pending[backend->pending_count - 1].edit_intent = edit;
        else {
          discard_edit_input(self, edit);
          redraw = 1;
        }
      }
      continue;
    }
    if (!retry && !awaiting_acquisition(pending))
      continue;
    entry = find(backend, pending->value.item_id);
    /* A withdrawal can arrive between acquisition and editor entry. Wait
     * for the outcome before opening or releasing the hold. */
    if (item_busy(backend, pending->value.item_id))
      continue;
    if (entry && entry->withdrawn) {
      discard_edit_input(self, pending->edit_intent);
      request_remove(backend, index--);
      redraw = 1;
      continue;
    }
    if (!matches_hold_token(pending, entry)) {
      if (pending->seen) {
        if (!pending->abandoned)
          (void)error(self, SL_ERROR_CONFLICT,
                      "backend item changed before editing could open");
        discard_edit_input(self, pending->edit_intent);
        request_remove(backend, index--);
        redraw = 1;
      } else if (pending->abandoned) {
        /* Cancellation owes the owner an ABORT_EDIT. A failed query
         * cannot disprove a hold still in flight on the subscription. */
        if (!pending->sync_requested)
          (void)wait_for_snapshot(self, pending);
      } else if (!wait_for_snapshot(self, pending)) {
        /* Stop waiting for the editor, but retain the acknowledged hold
         * until the subscription proves removal or lets us release it. */
        abandon_edit(self, pending);
        redraw = 1;
      }
      continue;
    }
    if (retry) {
      /* Rejection can precede the ordered update. Query once, then only
       * retry a different revision of the same owned hold. */
      if (!strcmp(entry->value.revision, pending->value.item_revision)) {
        if (!pending->sync_requested)
          (void)wait_for_snapshot(self, pending);
        continue;
      }
      if (!ordinary_slot_available(backend, 1)) {
        capacity_wait = 1;
        continue;
      }
    }
    /* A metadata update can supersede the acquired revision without
     * releasing our hold. Confirm an unseen acquisition first, then use
     * the current revision for cleanup, never for opening the editor. */
    if (!pending->abandoned &&
        strcmp(entry->value.revision, pending->result_revision)) {
      if (!pending->seen && wait_for_snapshot(self, pending))
        continue;
      (void)error(self, SL_ERROR_CONFLICT,
                  "backend item changed before editing could open");
      abandon_edit(self, pending);
      redraw = 1;
    }
    if (!pending->abandoned) {
      /* Queue shortcuts must run before a recovered hold can open. They
       * may start a new acquisition that owns the following input. */
      if (!edit_input_available(impl) || impl->paste_begin_prefix ||
          (pending->edit_intent == BACKEND_EDIT_RECOVER &&
           (sl_backend_has_keys(impl) || sl_backend_wait_edit(impl))))
        continue;
      for (queue_index = 0; queue_index < impl->prompt_queue.len; ++queue_index)
        if (impl->prompt_queue.items[queue_index].info.id == entry->local_id)
          break;
      if (queue_index < impl->prompt_queue.len &&
          sl_queue_cached_edit_begin(self, queue_index) == SL_OK &&
          impl->prompt_queue.editing.info.id == entry->local_id) {
        request_remove(backend, index--);
        /* A deferred edit key will paint its own result on this iteration. */
        if (!sl_backend_has_keys(impl) || sl_backend_wait_keys(impl))
          redraw = 1;
        continue;
      }
      /* FIFO may have changed after the owner granted the hold. Release
       * it if the editor cannot take it. */
      abandon_edit(self, pending);
      redraw = 1;
    }
    {
      backend_pending_t completed = *pending;
      int status;
      memset(&request, 0, sizeof(request));
      request.operation = SL_QUEUE_ABORT_EDIT;
      request.item_id = entry->value.id;
      /* Reuse this completed request's retention slot, including when the
       * configured ordinary budget is one. Restore it if handoff fails. */
      --backend->pending_count;
      memmove(pending, pending + 1,
              (backend->pending_count - index) * sizeof(*pending));
      status = sl_queue_backend_request_impl(self, &request, NULL);
      if (status == SL_OK) {
        /* The abort now owns cleanup until the backend acknowledges it. */
        backend->pending[backend->pending_count - 1].abandoned = 1;
        request_free(&completed);
        --index;
      } else {
        memmove(pending + 1, pending,
                (backend->pending_count - index) * sizeof(*pending));
        *pending = completed;
        ++backend->pending_count;
      }
    }
  }
  /* Later entries can release the last ordinary slot. Revisit waiting
   * approvals and releases once before blocking for input. */
  if (!deferred_only && capacity_wait && ordinary_slot_available(backend, 1)) {
    deferred_only = 1;
    goto pump;
  }
  return redraw;
}

const char *sl_backend_approval_notice(const sl_impl_t *impl) {
  const sl_backend_t *backend = impl->backend;
  size_t index;
  if (backend)
    for (index = 0; index < backend->count; ++index)
      if (backend->entries[index].approval.failed &&
          !*backend->entries[index].approval.waiting_revision &&
          !backend->entries[index].withdrawn)
        return "Edit saved. Approval failed. Alt+A to review.";
  return NULL;
}

int sl_backend_notice(const sl_impl_t *impl, int64_t now, int64_t *deadline,
                      int *visible, char *text, size_t size) {
  const sl_backend_t *backend = impl->backend;
  size_t index, pending = 0, rejected = 0, unknown = 0;
  if (!backend)
    return 0;
  for (index = 0; index < backend->pending_count; ++index) {
    if (backend->pending[index].pending ||
        rejected_release(backend->pending + index) ||
        backend->pending[index].status == SL_QUEUE_ACCEPTED) {
      if (sl_queue_display_ready(impl, backend->pending[index].display_started,
                                 now, deadline))
        ++pending;
    } else if (backend->pending[index].status == SL_QUEUE_REJECTED)
      ++rejected;
    else if (backend->pending[index].status == SL_QUEUE_UNKNOWN)
      ++unknown;
  }
  *visible = pending != 0;
  if (!backend->synchronized || pending || rejected || unknown ||
      backend->total > backend->count) {
    (void)snprintf(text, size, "P %lu pending / %lu rejected%s / %lu unknown%s",
                   (unsigned long)pending, (unsigned long)rejected,
                   rejected && (!impl->prompt_queue.approval_id ||
                                sl_backend_required_recovery(impl))
                       ? " (Alt-E recover)"
                       : "",
                   (unsigned long)unknown,
                   backend->synchronized ? ""
                                         : " / disconnected or synchronizing");
    if (backend->total > backend->count) {
      size_t used = strlen(text);
      (void)snprintf(text + used, size > used ? size - used : 0,
                     " / showing %lu of %lu", (unsigned long)backend->count,
                     (unsigned long)backend->total);
    }
    return 1;
  }
  return 0;
}

int sl_queue_backend_request(sl_t *s, const sl_queue_request_t *r,
                             sl_queue_request_id_t *id) {
  if (id)
    *id = 0;
  return s && s->queue_backend_request ? s->queue_backend_request(s, r, id)
                                       : SL_ERROR_INVALID;
}
int sl_queue_backend_result(sl_t *s, const sl_queue_result_t *r) {
  return s && s->queue_backend_result ? s->queue_backend_result(s, r)
                                      : SL_ERROR_INVALID;
}
int sl_queue_backend_update(sl_t *s, const sl_queue_change_t *c) {
  return s && s->queue_backend_update ? s->queue_backend_update(s, c)
                                      : SL_ERROR_INVALID;
}
int sl_queue_backend_info(const sl_t *s, sl_queue_backend_info_t *o) {
  return s && s->queue_backend_info ? s->queue_backend_info(s, o)
                                    : SL_ERROR_INVALID;
}
int sl_queue_backend_pending(const sl_t *s, size_t i,
                             sl_queue_pending_info_t *o) {
  return s && s->queue_backend_pending ? s->queue_backend_pending(s, i, o)
                                       : SL_ERROR_INVALID;
}
int sl_queue_backend_entry(const sl_t *s, size_t i, sl_queue_entry_t *o) {
  return s && s->queue_backend_entry ? s->queue_backend_entry(s, i, o)
                                     : SL_ERROR_INVALID;
}
int sl_queue_backend_recover(sl_t *s, sl_queue_request_id_t id) {
  return s && s->queue_backend_recover ? s->queue_backend_recover(s, id)
                                       : SL_ERROR_INVALID;
}
