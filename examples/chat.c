#define _POSIX_C_SOURCE 200809L

#include "softline/softline.h"
#include "softline/transcript.h"

#include <libmdf/mdf.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "chat_charts.h"
#include "chat_commands.h"
#include "chat_demo_data.h"
#include "chat_forms.h"
#include "completion.h"
#include "queue_demo_client.h"
#include "queue_demo_timer.h"
#include "queue_demo_wire.h"
#include "transcript_demo.h"
#include "web_chat.h"

struct chat_state {
  sl_t *sl;
  mdf *note_renderer;
  mdf *response_renderer;
  int note_documents;
  int response_documents;
  int response_open;
  int interactive;
  int columns;
  int watch_fd;
  sl_watch_id_t watch_id;
  pid_t worker_pid;
  int busy;
  char generation[DEMO_GENERATION_CAPACITY];
  int exit_requested;
  unsigned int stream_initial_delay;
  enum demo_stream_mode stream_mode;
  int prompt_demo;
  unsigned int prompt_demo_turn;
  double next_demo_attempt;
  unsigned int turn_index;
  demo_charts_t charts;
  size_t response_bytes;
  char previous_response_char;
  int approval_demo;
  unsigned int approval_interval_ms;
  unsigned int injected;
  double next_injection;
  int demo_failed;
  demo_client_t *remote;
  unsigned int approval_seed;
  int remote_shell, shell_requested;
  int remote_state, reconnect_fd;
  int image_active, image_storing;
  sl_watch_id_t reconnect_watch;
  unsigned int reconnect_ms;
  double connecting_since;
  demo_web_chat_t *web;
  demo_forms_t *forms;
  size_t terminal_upstream;
  int web_only, null_fd;
  char web_bytes[64];
  size_t web_length;
  sl_transcript_id_t transcripts[2];
  unsigned long transcript_step;
  double next_transcript_step;
};

static void destroy_remote(struct chat_state *state) {
#ifdef SOFTLINE_CBOR_TCP
  demo_client_destroy(state->remote);
#else
  (void)state;
#endif
}

struct queued_turn {
  size_t index;
  sl_prompt_id_t id;
  int promote;
};
static int start_operation(struct chat_state *state, const char *prompt,
                           const struct queued_turn *queued);
static int dispatch_next_turn(struct chat_state *state);
static void schedule_injection(struct chat_state *state, double now);
static int sync_geometry(struct chat_state *state);
static int handle_command(struct chat_state *state, const char *line,
                          int *handled);
static int web_submit(void *context, const char *text, int steer,
                      sl_queue_request_id_t *request_id);
static void web_flush(struct chat_state *state) {
  demo_web_response(state->web, state->web_bytes, state->web_length);
  state->web_length = 0;
}
static void web_byte(struct chat_state *state, char byte) {
  if (!state->web)
    return;
  state->web_bytes[state->web_length++] = byte;
  if (state->web_length == sizeof(state->web_bytes))
    web_flush(state);
}

/* Keep the reasoning row separate from queue/approval rows while idle.
 * Actual messages retain the normal status prefix. */
static int set_chat_message(sl_t *sl, const char *message) {
  int rc = sl_set_status_message_prefix(sl, message ? NULL : "");
  return rc == SL_OK ? sl_set_status_message(sl, message ? message : " ") : rc;
}

static int chat_local_command(const char *line) {
  return is_local_command(line) || command_named(line, "/form");
}

static int response_prompt(const char *line) {
  return !chat_local_command(line) && !command_named(line, "/steer") &&
         strcmp(line, "/quit");
}

static int command_ready(const struct chat_state *state, const char *line,
                         sl_prompt_queue_mode_t mode, int at_seam) {
  return chat_local_command(line) || !state->busy ||
         (at_seam && mode == SL_PROMPT_QUEUE_MODE_STEER &&
          !is_shell_command(line));
}

static int classify_prompt(sl_t *sl, const char *text,
                           sl_prompt_queue_mode_t mode,
                           sl_prompt_queue_policy_t *policy, void *userdata) {
  struct chat_state *state = userdata;
  (void)sl;
  policy->enqueue = text[0] == '/' || text[0] == '!';
  policy->independent = chat_local_command(text);
  policy->executable = command_ready(state, text, mode, 0);
  return SL_OK;
}

/* Readiness follows real operation events. Inspection does not consume an
 * entry, clear cancellation, approve it, or change its destination. */
static int sync_queue_readiness(struct chat_state *state, int at_seam,
                                sl_prompt_id_t starting) {
  size_t index;
  sl_prompt_queue_entry_info_t draft;
  if (state->remote)
    return 0;
  if (sl_prompt_queue_draft_info(state->sl, &draft) != SL_OK)
    return -1;
  if (draft.id && sl_prompt_queue_set_executable(
                      state->sl, draft.id,
                      !state->busy || draft.policy.independent) != SL_OK)
    return -1;
  for (index = 0; index < sl_prompt_queue_count(state->sl); index++) {
    sl_prompt_queue_entry_info_t info;
    char *text = NULL;
    int ready;
    if (sl_prompt_queue_info(state->sl, index, &info) != SL_OK)
      return -1;
    if (info.id == starting)
      continue;
    if (sl_prompt_queue_peek(state->sl, index, &text) != SL_OK)
      return -1;
    ready = command_ready(state, text, info.mode, at_seam);
    sl_free_string(state->sl, text);
    if (sl_prompt_queue_set_executable(state->sl, info.id, ready) != SL_OK)
      return -1;
  }
  return 0;
}

/* Both local and remote sessions use the same Softline PTY relay. */
static int run_shell(struct chat_state *state, int preserve_draft) {
  int status, exit_status = -1;
  char message[128] = {0};
  demo_www_t *web = demo_web_listener(state->web);
  demo_www_set_terminal_handoffs(web, state->terminal_upstream + 1);
  if (web)
    (void)demo_www_poll(web, 0);
#ifdef SOFTLINE_CBOR_TCP
  if (state->remote)
    status = demo_client_terminal(state->remote, state->sl, &exit_status);
  else
#endif
    status = sl_terminal_local(state->sl, NULL, &exit_status);
  demo_www_set_terminal_handoffs(web, state->terminal_upstream);
  if (web)
    (void)demo_www_poll(web, 0);
  if (exit_status > 0 && status != SL_TERMINAL_ESCAPED)
    (void)snprintf(message, sizeof(message),
                   "shell exited unsuccessfully (exit %d)\n", exit_status);
  else if (status < 0)
    (void)snprintf(message, sizeof(message), "shell handoff failed (%d)\n",
                   status);
  if (*message &&
      sl_output_stream_write(state->sl, message, strlen(message)) != SL_OK)
    return -1;
  return sync_geometry(state) == 0 &&
                 (preserve_draft || set_chat_message(state->sl, NULL) == SL_OK)
             ? 0
             : -1;
}

static int sink_to_softline(void *userdata, const char *bytes, size_t length) {
  struct chat_state *state;
  state = (struct chat_state *)userdata;
  if (!state || (!bytes && length > 0))
    return -1;
  return sl_output_stream_write(state->sl, bytes, length) == SL_OK ? 0 : -1;
}

static int write_transcripts(struct chat_state *state, const char *log,
                             int initial) {
  char worker[DEMO_TRANSCRIPT_LINE];
  if (!state->transcripts[0])
    return 0;
  demo_transcript_worker(state->transcript_step,
                         (unsigned long)state->response_documents, initial,
                         worker, sizeof(worker));
  return sl_transcript_write(state->sl, state->transcripts[0],
                             SL_TRANSCRIPT_TEXT, log, strlen(log)) == SL_OK &&
                 sl_transcript_write(state->sl, state->transcripts[1],
                                     SL_TRANSCRIPT_VT, worker,
                                     strlen(worker)) == SL_OK
             ? 0
             : -1;
}

static int shell_editor_key(sl_t *sl, sl_key_t key, void *userdata,
                            sl_key_action_t *action) {
  struct chat_state *state = (struct chat_state *)userdata;
  (void)key;
#ifdef SOFTLINE_CBOR_TCP
  if (state->remote) {
    int result;
    *action = SL_KEY_ACTION_HANDLED;
    if (state->shell_requested)
      return SL_OK;
    result = demo_client_shell_begin(state->remote);
    if (result == SL_OK)
      state->shell_requested = 1;
    else if (result == SL_ERROR_NOT_READY)
      return set_chat_message(
          sl,
          "Shell is unavailable while disconnected; retrying automatically.");
    return result;
  }
#endif
  *action = state->busy ? SL_KEY_ACTION_HANDLED : SL_KEY_ACTION_SUSPEND;
  return state->busy
             ? set_chat_message(sl, "Shell is available only between turns.")
             : SL_OK;
}

static int chat_margin_left(int columns) { return columns >= 5 ? 2 : 0; }

static int new_renderer(struct chat_state *state, mdf **out) {
  mdf_options options;
  mdf_sink sink;
  sl_osc8_info_t links;
  if (sl_get_osc8_info(state->sl, &links) != SL_OK)
    return -1;
  mdf_options_init(&options);
  options.output_fd = STDOUT_FILENO;
  options.width = state->columns;
  options.margin_left = chat_margin_left(state->columns);
  options.boring = !state->interactive;
  options.osc8 = links.enabled;
  if (mdf_create(MDF_FORMAT_ANSI, &options, out) != MDF_OK)
    return -1;
  sink.userdata = state;
  sink.write = sink_to_softline;
  if ((*out)->set_sink(*out, &sink) != MDF_OK) {
    (*out)->destroy(*out);
    *out = NULL;
    return -1;
  }
  return 0;
}

static int sync_geometry(struct chat_state *state) {
  int columns;
  columns = mdf_terminal_width(STDOUT_FILENO, 80);
  if (columns == state->columns)
    return 0;
  /* The composer updates both handles in one owner-thread callback. A very
   * narrow terminal drops the margin so libmdf retains three content columns.
   */
  if (state->note_renderer->set_geometry(state->note_renderer, columns,
                                         chat_margin_left(columns),
                                         0) != MDF_OK ||
      state->response_renderer->set_geometry(state->response_renderer, columns,
                                             chat_margin_left(columns),
                                             0) != MDF_OK)
    return -1;
  state->columns = columns;
  return 0;
}

static int begin_note_document(struct chat_state *state) {
  if (sync_geometry(state) != 0)
    return -1;
  if (state->note_documents > 0 &&
      state->note_renderer->begin_document(state->note_renderer) != MDF_OK)
    return -1;
  return 0;
}

static int finish_note_document(struct chat_state *state) {
  if (state->note_renderer->finish_document(state->note_renderer) != MDF_OK)
    return -1;
  state->note_documents++;
  return 0;
}

static int render_terminal_note(struct chat_state *state, const char *note) {
  if (begin_note_document(state) != 0 ||
      state->note_renderer->feed(state->note_renderer, "\n", 1) != MDF_OK ||
      state->note_renderer->feed(state->note_renderer, note, strlen(note)) !=
          MDF_OK ||
      state->note_renderer->feed(state->note_renderer, "\n\n", 2) != MDF_OK)
    return -1;
  return finish_note_document(state);
}

static int render_note(struct chat_state *state, const char *note) {
  web_flush(state);
  demo_web_message(state->web, "note", note);
  return render_terminal_note(state, note);
}

static int render_question(void *context, const char *markdown, int width,
                           sl_form_question_sink_t write, void *sink_context) {
  mdf_options options;
  mdf_sink sink;
  mdf *renderer;
  int result;
  (void)context;
  mdf_options_init(&options);
  options.width = width < 3 ? 3 : width;
  options.ansi_mode = MDF_ANSI_OFF;
  sink.userdata = sink_context;
  sink.write = write;
  if (mdf_create(MDF_FORMAT_ANSI, &options, &renderer) != MDF_OK)
    return SL_ERROR_IO;
  result = mdf_feed(renderer, markdown, strlen(markdown), &sink) == MDF_OK &&
                   mdf_finish_document(renderer, &sink) == MDF_OK
               ? SL_OK
               : SL_ERROR_IO;
  renderer->destroy(renderer);
  return result;
}

static void publish_user_prompt(struct chat_state *state, const char *line) {
  web_flush(state);
  demo_web_message(state->web, "user", line);
}

static int render_user_prompt(struct chat_state *state, const char *line) {
  publish_user_prompt(state, line);
  return sl_output_stream_write_quoted_prompt(state->sl, line) == SL_OK ? 0
                                                                        : -1;
}

/* The host presents transfers in its existing reasoning row. Transport and
 * acquisition never set status text or allocate a separate upload row. */
static const char *chat_activity_message(const struct chat_state *state) {
  if (state->image_active)
    return state->image_storing ? "Saving image..." : "Uploading image...";
  if (state->busy)
    return state->response_bytes >= 15 ? "Reasoning..." : "Thinking...";
  return NULL;
}

static int render_chat_activity(struct chat_state *state, const char *message) {
  int active = state->busy || state->image_active;
  return sl_set_status_busy(state->sl, active) == SL_OK &&
                 sl_set_status_spinner(state->sl, active) == SL_OK &&
                 set_chat_message(state->sl, message) == SL_OK
             ? 0
             : -1;
}

static void publish_chat_activity(struct chat_state *state,
                                  const char *message) {
  demo_web_status(state->web, message, state->busy || state->image_active,
                  state->busy ? state->generation : NULL);
}

static int refresh_chat_activity(struct chat_state *state) {
  const char *message = chat_activity_message(state);
  if (render_chat_activity(state, message))
    return -1;
  publish_chat_activity(state, message);
  return 0;
}
static int set_busy(struct chat_state *state, int busy) {
  state->busy = busy;
  if (refresh_chat_activity(state))
    return -1;
  return sync_queue_readiness(state, 0, 0);
}

static int show_goodbye(struct chat_state *state) {
  if (!state->interactive)
    return 0;
  if (sl_set_status_spinner(state->sl, 0) != SL_OK ||
      sl_set_status_busy(state->sl, 0) != SL_OK ||
      set_chat_message(state->sl, "Goodbye.") != SL_OK)
    return -1;
  return sl_output_stream_reconcile(state->sl) == SL_OK ? 0 : -1;
}

static int finish_response_document(struct chat_state *state) {
  char line[64];
  web_flush(state);
  demo_web_response_end(state->web);
  if (!state->response_open)
    return 0;
  if (state->response_renderer->finish_document(state->response_renderer) !=
      MDF_OK)
    return -1;
  state->response_open = 0;
  state->response_documents++;
  (void)snprintf(line, sizeof(line), "Responses received: %lu\n",
                 (unsigned long)state->response_documents);
  return write_transcripts(state, line, 0);
}

static int command_message(void *context, const char *message) {
  struct chat_state *state = context;
  demo_web_status(state->web, message, state->busy || state->image_active,
                  state->busy ? state->generation : NULL);
  return set_chat_message(state->sl, message) == SL_OK &&
                 sl_output_stream_reconcile(state->sl) == SL_OK
             ? 0
             : -1;
}

static int pause_queued_delivery(struct chat_state *state) {
  if (sl_prompt_queue_stop(state->sl) != SL_OK)
    return SL_ERROR_IO;
  (void)command_message(state,
                        "Could not deliver the queued prompt. Queue paused.");
  demo_web_queue(state->web);
  return SL_OK;
}

static int form_reply(void *context, const char *answer, const char *choice) {
  struct chat_state *state = context;
  char feedback[96];
  if (answer) {
    sl_queue_request_id_t ignored = 0;
    if (state->remote || state->busy)
      return web_submit(state, answer, 0, &ignored);
    return start_operation(state, answer, NULL);
  }
  (void)snprintf(feedback, sizeof(feedback), "Demo form decision: %s.", choice);
  return command_message(state, feedback) == 0 ? SL_OK : SL_ERROR_IO;
}

static int handle_command(struct chat_state *state, const char *line,
                          int *handled) {
  int enabled, stopped;
  *handled = 1;
  if (!state->remote && command_named(line, "/form"))
    return demo_forms_command(state->forms, line, command_message);
  if (command_named(line, "/stream")) {
    enum demo_stream_mode mode = demo_stream_setting(
        line,
        demo_stream_delay(state->stream_mode, state->stream_initial_delay));
    if (mode != DEMO_STREAM_INVALID)
      state->stream_mode = mode;
    return command_message(state, demo_stream_message(mode));
  }
  if (command_named(line, "/terminal-lock")) {
    demo_www_t *web = demo_web_listener(state->web);
    size_t active;
    if (!web)
      return command_message(state, "No web chat is served here.");
    demo_www_terminal_status(web, &active, &enabled);
    enabled = terminal_lock_setting(line, enabled);
    if (enabled < 0)
      return command_message(state, "Usage: /terminal-lock [on|off]");
    demo_www_set_terminal_prompt_lock(web, enabled);
    return command_message(state, enabled ? "Terminal prompt lock on."
                                          : "Terminal prompt lock off.");
  }
  if (!strcmp(line, "/status")) {
    char text[256];
    if (sl_get_prompt_queue_stopped(state->sl, &stopped) != SL_OK ||
        sl_get_auto_approval(state->sl, &enabled) != SL_OK)
      return -1;
    (void)snprintf(text, sizeof(text),
                   "Status: %s / backlog %s / %lu queued / auto-approval %s",
                   state->busy ? "busy" : "idle",
                   stopped ? "paused" : "running",
                   (unsigned long)sl_prompt_queue_count(state->sl),
                   enabled ? "on" : "off");
    return command_message(state, text);
  }
  if (!strcmp(line, "/resume"))
    return sl_prompt_queue_resume(state->sl) == SL_OK
               ? command_message(state, "Backlog resumed.")
               : -1;
  if (command_named(line, "/approve")) {
    if (sl_get_auto_approval(state->sl, &enabled) != SL_OK)
      return -1;
    if (!strcmp(line, "/approve"))
      enabled = !enabled;
    else if (!strcmp(line, "/approve on"))
      enabled = 1;
    else if (!strcmp(line, "/approve off"))
      enabled = 0;
    else
      return command_message(state, "Usage: /approve [on|off]");
    return sl_set_auto_approval(state->sl, enabled) == SL_OK
               ? command_message(
                     state,
                     enabled
                         ? "Auto-approval ON (all waiting requests approved)."
                         : "Auto-approval OFF (new requests need approval).")
               : -1;
  }
  if (command_named(line, "/steer"))
    return render_user_prompt(state, line) == 0
               ? render_note(state, "Steering applied.")
               : -1;
  *handled = 0;
  return 0;
}

static int deliver_steers(struct chat_state *state, int at_seam) {
  size_t index;
  sl_prompt_queue_entry_info_t info;
  char *line;
  if (sync_queue_readiness(state, at_seam, 0) != 0)
    return -1;
  for (index = 0; index < sl_prompt_queue_count(state->sl);) {
    int prompt;
    if (sl_prompt_queue_info(state->sl, index, &info) != SL_OK)
      return -1;
    if (info.mode != SL_PROMPT_QUEUE_MODE_STEER || !info.eligible) {
      index++;
      continue;
    }
    /* libmdf retains a block separator until the next block arrives. Close
     * this response segment before inserting a separately rendered prompt. */
    if (at_seam && finish_response_document(state) != 0)
      return -1;
    at_seam = 0;
    if (sl_prompt_queue_peek(state->sl, index, &line) != SL_OK)
      return pause_queued_delivery(state);
    prompt = response_prompt(line);
    if (prompt &&
        sl_output_stream_write_quoted_prompt(state->sl, line) != SL_OK) {
      sl_free_string(state->sl, line);
      return pause_queued_delivery(state);
    }
    sl_free_string(state->sl, line);
    if (sl_prompt_queue_take(state->sl, index, &line) != SL_OK)
      return -1;
    if (strcmp(line, "/quit") == 0) {
      sl_free_string(state->sl, line);
      state->exit_requested = 1;
      return show_goodbye(state) == 0 && sl_cancel(state->sl) == SL_OK ? 0 : -1;
    }
    {
      int handled;
      int rc = handle_command(state, line, &handled);
      if (rc != 0 || handled) {
        sl_free_string(state->sl, line);
        if (rc != 0)
          return -1;
        continue;
      }
    }
    publish_user_prompt(state, line);
    sl_free_string(state->sl, line);
  }
  return sync_queue_readiness(state, 0, 0);
}

static void wait_delta(unsigned int microseconds) {
  struct timespec delay;
  delay.tv_sec = (time_t)(microseconds / 1000000u);
  delay.tv_nsec = (long)(microseconds % 1000000u) * 1000L;
  while (nanosleep(&delay, &delay) != 0 && errno == EINTR)
    ;
}

static int finish_operation(struct chat_state *state) {
  if (state->watch_id != 0 &&
      sl_watch_remove(state->sl, state->watch_id) != SL_OK)
    return -1;
  state->watch_id = 0;
  if (state->watch_fd >= 0) {
    close(state->watch_fd);
    state->watch_fd = -1;
  }
  if (state->worker_pid > 0) {
    if (waitpid(state->worker_pid, NULL, 0) != state->worker_pid)
      return -1;
    state->worker_pid = -1;
  }
  if (finish_response_document(state) != 0 || set_busy(state, 0) != 0)
    return -1;
  if (state->web) {
    double now = demo_monotonic_seconds();
    demo_forms_start(state->forms, now);
    if (state->approval_demo && !state->next_injection)
      schedule_injection(state, now);
  }
  /* A steer that misses the final response seam is still a user turn. Give
   * the oldest pending entry its own response instead of quoting it alone. */
  return dispatch_next_turn(state);
}

static int stop_worker(struct chat_state *state) {
  if (state->watch_id != 0 &&
      sl_watch_remove(state->sl, state->watch_id) != SL_OK)
    return -1;
  state->watch_id = 0;
  if (state->watch_fd >= 0) {
    close(state->watch_fd);
    state->watch_fd = -1;
  }
  if (state->worker_pid > 0) {
    /* A web-only worker inherits the host's SIGTERM shutdown handler. */
    int termination_signal = state->web_only ? SIGKILL : SIGTERM;
    if (kill(state->worker_pid, termination_signal) != 0 && errno != ESRCH)
      return -1;
    while (waitpid(state->worker_pid, NULL, 0) < 0) {
      if (errno != EINTR)
        return -1;
    }
    state->worker_pid = -1;
  }
  return 0;
}

static int cancel_operation(struct chat_state *state) {
  if (stop_worker(state) || finish_response_document(state))
    return -1;
  return set_busy(state, 0);
}

static int cancel_response(struct chat_state *state) {
  if (cancel_operation(state))
    return -1;
  demo_web_status(state->web, "Operation cancelled.", state->image_active,
                  NULL);
  return 0;
}

static int operation_watch(sl_t *sl, const sl_watch_event_t *event,
                           void *userdata) {
  struct chat_state *state;
  char bytes[64];
  ssize_t amount;
  ssize_t i;
  (void)sl;
  state = (struct chat_state *)userdata;
  if (!state || !event ||
      (event->events & (SL_WATCH_READ | SL_WATCH_HANGUP | SL_WATCH_ERROR)) == 0)
    return SL_ERROR_INVALID;
  if (sync_geometry(state) != 0)
    return SL_ERROR;
  amount = read(state->watch_fd, bytes, sizeof(bytes));
  if (amount > 0) {
    for (i = 0; i < amount; i++) {
      if (!state->response_open) {
        if (state->response_renderer->begin_document(
                state->response_renderer) != MDF_OK)
          return SL_ERROR_IO;
        state->response_open = 1;
      }
      if (state->response_renderer->feed(state->response_renderer, bytes + i,
                                         1) != MDF_OK)
        return SL_ERROR_IO;
      web_byte(state, bytes[i]);
      if (bytes[i] == '\n' && state->previous_response_char == '\n') {
        if (deliver_steers(state, 1) != 0)
          return SL_ERROR_IO;
        if (state->exit_requested)
          return SL_OK;
      }
      state->previous_response_char = bytes[i];
      state->response_bytes++;
      if (state->response_bytes == 15 && refresh_chat_activity(state) != 0)
        return SL_ERROR_IO;
    }
    web_flush(state);
    return SL_OK;
  }
  if (amount == 0)
    return finish_operation(state) == 0 ? SL_OK : SL_ERROR_IO;
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
    return SL_OK;
  return SL_ERROR_IO;
}

static int start_operation(struct chat_state *state, const char *prompt,
                           const struct queued_turn *queued) {
  const char *answer, *message;
  const char *segments[2];
  char chart[DEMO_CHART_CAPACITY];
  char *taken = NULL;
  demo_charts_t charts = state->charts;
  int pipe_fds[2];
  int flags, result = SL_ERROR_IO;
  pid_t pid;
  unsigned int delay;
  int gate_fd = -1;
  const char *gate = getenv("SOFTLINE_CHAT_GATE_FD");
  size_t segment;
  if (gate) {
    char *end;
    long value;
    errno = 0;
    value = strtol(gate, &end, 10);
    if (errno || end == gate || *end || value < 3 || value > 9) {
      fprintf(stderr, "SOFTLINE_CHAT_GATE_FD must be an inherited FD 3..9\n");
      return SL_ERROR_IO;
    }
    gate_fd = (int)value;
  }
  if (state->busy || sync_geometry(state) != 0)
    return SL_ERROR_IO;
  answer =
      response_templates[state->turn_index % (sizeof(response_templates) /
                                              sizeof(response_templates[0]))];
  if (demo_chart_next(&charts, chart, sizeof(chart)) < 0)
    return SL_ERROR_IO;
  segments[0] = answer;
  segments[1] = chart;
  delay = demo_stream_delay(state->stream_mode, state->stream_initial_delay);
  if (pipe(pipe_fds) != 0)
    return SL_ERROR_IO;
  flags = fcntl(pipe_fds[0], F_GETFL);
  if (flags < 0 || fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK) != 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    return SL_ERROR_IO;
  }
  pid = fork();
  if (pid < 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    return SL_ERROR_IO;
  }
  if (pid == 0) {
    close(pipe_fds[0]);
    (void)signal(SIGINT, SIG_IGN);
    /* The producer only needs the response text. Release its inherited
     * renderers before waiting or writing to the response pipe. */
    state->note_renderer->destroy(state->note_renderer);
    state->response_renderer->destroy(state->response_renderer);
    if (gate_fd >= 0) {
      char token;
      ssize_t amount;
      do {
        do {
          amount = read(gate_fd, &token, 1);
        } while (amount < 0 && errno == EINTR);
        if (amount != 1)
          _exit(1);
      } while (token != '\n');
    }
    for (segment = 0; segment < 2; ++segment) {
      size_t length = strlen(segments[segment]), offset = 0;
      size_t limit = delay ? DEMO_STREAM_LLM_BYTES : DEMO_STREAM_DIRECT_BYTES;
      while (offset < length) {
        size_t count = length - offset;
        ssize_t written;
        if (count > limit)
          count = limit;
        do {
          written = write(pipe_fds[1], segments[segment] + offset, count);
        } while (written < 0 && errno == EINTR);
        if (written <= 0)
          _exit(0);
        offset += (size_t)written;
        if (delay && (offset < length || (segment == 0 && chart[0])))
          wait_delta(delay * (unsigned int)written);
      }
    }
    close(pipe_fds[1]);
    _exit(0);
  }
  close(pipe_fds[1]);
  state->watch_fd = pipe_fds[0];
  state->worker_pid = pid;
  state->watch_id = 0;
  if ((!state->web_only &&
       sl_watch_add(state->sl, state->watch_fd,
                    SL_WATCH_READ | SL_WATCH_HANGUP | SL_WATCH_ERROR,
                    operation_watch, state, &state->watch_id) != SL_OK) ||
      (state->response_documents > 0 &&
       state->response_renderer->begin_document(state->response_renderer) !=
           MDF_OK)) {
    (void)stop_worker(state);
    return SL_ERROR_IO;
  }
  /* Keep the selected row eligible until the worker, renderer and terminal
   * are ready. The owner thread cannot change the queue between these steps. */
  state->busy = 1;
  state->response_bytes = 0;
  message = chat_activity_message(state);
  if (render_chat_activity(state, message) ||
      sync_queue_readiness(state, 0, queued ? queued->id : 0) ||
      sl_output_stream_write_quoted_prompt(state->sl, prompt) != SL_OK)
    goto failed;
  if (queued &&
      (queued->promote
           ? sl_prompt_queue_take_promoted(state->sl, queued->index, &taken)
           : sl_prompt_queue_take(state->sl, queued->index, &taken)) != SL_OK) {
    result = SL_ERROR_CONFLICT;
    goto failed;
  }
  state->response_open = 1;
  state->previous_response_char = '\0';
  state->turn_index++;
  state->charts = charts;
  demo_generation(state->generation, state->turn_index);
  publish_user_prompt(state, taken ? taken : prompt);
  publish_chat_activity(state, message);
  sl_free_string(state->sl, taken);
  return SL_OK;

failed:
  (void)stop_worker(state);
  if (state->response_documents > 0)
    (void)state->response_renderer->finish_document(state->response_renderer);
  (void)set_busy(state, 0);
  return result;
}

static int dispatch_local_entry(struct chat_state *state,
                                const struct queued_turn *queued,
                                const char *text) {
  char *line;
  int result, handled;
  if (response_prompt(text))
    return start_operation(state, text, queued);
  result = queued->promote
               ? sl_prompt_queue_take_promoted(state->sl, queued->index, &line)
               : sl_prompt_queue_take(state->sl, queued->index, &line);
  if (result != SL_OK)
    return SL_ERROR_CONFLICT;
  if (!strcmp(line, "/quit")) {
    state->exit_requested = 1;
    result = show_goodbye(state) == 0 && sl_cancel(state->sl) == SL_OK
                 ? SL_OK
                 : SL_ERROR_IO;
  } else
    result = handle_command(state, line, &handled) ? SL_ERROR_IO : SL_OK;
  sl_free_string(state->sl, line);
  return result;
}

static int dispatch_next_turn(struct chat_state *state) {
  size_t index;
  for (index = 0; index < sl_prompt_queue_count(state->sl);) {
    char *text;
    int result;
    struct queued_turn queued;
    sl_prompt_queue_entry_info_t info;
    if (sl_prompt_queue_info(state->sl, index, &info) != SL_OK)
      return -1;
    if (!info.eligible || (info.policy.enqueue && !state->web)) {
      index++;
      continue;
    }
    if (sl_prompt_queue_peek(state->sl, index, &text) != SL_OK)
      return pause_queued_delivery(state);
    if (is_shell_command(text)) {
      sl_free_string(state->sl, text);
      ++index;
      continue;
    }
    queued.index = index;
    queued.id = info.id;
    queued.promote = 0;
    result = dispatch_local_entry(state, &queued, text);
    sl_free_string(state->sl, text);
    if (result != SL_OK &&
        sl_prompt_queue_info(state->sl, index, &info) == SL_OK &&
        info.id == queued.id)
      return pause_queued_delivery(state);
    if (result || state->busy || state->exit_requested)
      return result;
  }
  return 0;
}

static void schedule_injection(struct chat_state *state, double now) {
  unsigned int interval = state->approval_interval_ms;
  if (!interval)
    interval = 10000u + (unsigned int)rand() % 10001u;
  state->next_injection = now + (double)interval / 1000.0;
}

/* The demo uses the editor's owner-thread idle hook. No timer worker or
 * competing input loop is needed; typing and stream watches keep priority. */
static void chat_idle(sl_t *sl, void *userdata) {
  static const char *const demo_prompts[] = {
      "Summarize the next steps.", "Show the current progress as a chart.",
      "Which details should we verify before continuing?"};
  struct chat_state *state = userdata;
  sl_prompt_queue_delivery_t delivery;
  sl_prompt_queue_entry_info_t draft;
  double now = demo_monotonic_seconds();
  int result = SL_OK, stopped;
  if (demo_web_tick(state->web))
    state->demo_failed = 1;
  if (demo_forms_tick(state->forms, now) != SL_OK)
    state->demo_failed = 1;
  if (state->transcripts[0] &&
      demo_transcript_due(now, &state->next_transcript_step)) {
    char line[DEMO_TRANSCRIPT_LINE];
    (void)demo_transcript_line(++state->transcript_step, line, sizeof(line));
    if (write_transcripts(state, line, 0)) {
      state->demo_failed = 1;
      (void)sl_cancel(sl);
      return;
    }
  }
  if (state->prompt_demo && !state->busy && !sl_buffer(sl)[0] &&
      now >= state->next_demo_attempt) {
    sl_prompt_simulation_options_t options = {0};
    options.start_delay_ms = 1000 + (unsigned long)(rand() % 2001);
    options.character_delay_ms = (unsigned long)(rand() % 51);
    options.submit_delay_ms = 1000 + (unsigned long)(rand() % 2001);
    state->next_demo_attempt = now + 0.25;
    if (sl->simulate_prompt(
            sl,
            demo_prompts[state->prompt_demo_turn %
                         (sizeof(demo_prompts) / sizeof(demo_prompts[0]))],
            &options) == SL_OK)
      ++state->prompt_demo_turn;
  }
#ifdef SOFTLINE_CBOR_TCP
  if (state->remote) {
    if (demo_client_idle(state->remote) != SL_OK)
      state->demo_failed = 1;
    demo_web_queue(state->web);
    return;
  }
#endif
  if (now < 0)
    result = SL_ERROR_IO;
  else if (state->approval_demo && state->next_injection &&
           now >= state->next_injection) {
    schedule_injection(state, now);
    if (sl_prompt_queue_count(sl) < 4) {
      char message[2048];
      sl_prompt_id_t id;
      int steering = (state->injected % 2u) != 0;
      unsigned int shape = state->injected ? (unsigned int)rand() % 4u : 0u;
      const char *details = shape ? approval_details[shape]
                            : steering
                                ? "Focus the next answer on verification."
                                : "Summarize the next steps before continuing.";
      (void)snprintf(message, sizeof(message), "Demo %s request #%u: %s",
                     steering ? "steering" : "queued", state->injected + 1u,
                     details);
      result = steering ? sl_inject_steer_prompt(sl, message, &id)
                        : sl_inject_queued_prompt(sl, message, &id);
      if (result == SL_OK)
        state->injected++;
    }
  }
  /* An approved steer arriving between turns gets its own response. Respect
   * the queue's stopped state after cancellation and an unfinished draft. */
  if (result == SL_OK && !state->busy && (state->web || !sl_buffer(sl)[0]) &&
      (state->web || !sl->history_search_active(sl))) {
    result = sl_prompt_queue_draft_info(sl, &draft);
    if (result == SL_OK && !draft.id) {
      result = sl_get_prompt_queue_delivery(sl, &delivery);
      if (result == SL_OK)
        result = sl_get_prompt_queue_stopped(sl, &stopped);
      if (result == SL_OK &&
          (delivery == SL_PROMPT_QUEUE_DELIVERY_AUTO || stopped) &&
          dispatch_next_turn(state) != 0)
        result = SL_ERROR_IO;
    }
  }
  if (result != SL_OK) {
    state->demo_failed = 1;
    (void)sl_cancel(sl);
  }
  demo_web_queue(state->web);
}

static int setup_approval_demo(struct chat_state *state) {
  const char *enabled = getenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  const char *interval = getenv("SOFTLINE_CHAT_APPROVAL_MS");
  const char *seed_text = getenv("SOFTLINE_CHAT_APPROVAL_SEED");
  unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)getpid();
  double now;
  if (!state->interactive || !enabled || strcmp(enabled, "1"))
    return 0;
  state->approval_demo = 1;
  if (interval && interval[0]) {
    char *end;
    long value;
    errno = 0;
    value = strtol(interval, &end, 10);
    if (errno || *end || value < 1 || value > 60000) {
      fprintf(stderr, "SOFTLINE_CHAT_APPROVAL_MS must be 1..60000\n");
      return -1;
    }
    state->approval_interval_ms = (unsigned int)value;
  }
  now = demo_monotonic_seconds();
  if (now < 0)
    return -1;
  if (seed_text && seed_text[0]) {
    char *end;
    unsigned long value;
    errno = 0;
    value = strtoul(seed_text, &end, 10);
    if (seed_text[0] < '0' || seed_text[0] > '9' || errno || *end ||
        value > UINT_MAX) {
      fprintf(stderr, "SOFTLINE_CHAT_APPROVAL_SEED must be 0..%u\n", UINT_MAX);
      return -1;
    }
    seed = (unsigned int)value;
  }
  srand(seed);
  state->approval_seed = seed;
  if (!state->web)
    schedule_injection(state, now);
  if (state->remote)
    return 0;
  return sl_set_prompt_queue_delivery(state->sl,
                                      SL_PROMPT_QUEUE_DELIVERY_AUTO) == SL_OK
             ? 0
             : -1;
}

static void keep_chat_on_interrupt(int signo) { (void)signo; }

static int cancel_editor_key(sl_t *sl, sl_key_t key, void *userdata,
                             sl_key_action_t *action) {
  (void)sl;
  (void)key;
  (void)userdata;
  if (!action)
    return SL_ERROR_INVALID;
  *action = SL_KEY_ACTION_CANCEL;
  return SL_OK;
}

/* Frontend exit controls never depend on remote queue admission. A queued
 * entry being edited keeps its normal submission/approval semantics. */
static int exit_editor_key(sl_t *sl, sl_key_t key, void *userdata,
                           sl_key_action_t *action) {
  struct chat_state *state = (struct chat_state *)userdata;
  const char *text = sl_buffer(sl);
  sl_prompt_queue_entry_info_t draft;
  char *prompt;
  int demo, quit;
  int immediate = key == SL_KEY_ALT_BASE + 'q';
  int leaving = key == SL_KEY_CTRL_D && text[0] == '\0';
  *action = SL_KEY_ACTION_PASS;
  if (immediate) {
    state->exit_requested = 1;
    *action = SL_KEY_ACTION_SUSPEND;
    return show_goodbye(state) == 0 ? SL_OK : SL_ERROR_IO;
  }
  if (sl->history_search_active(sl))
    return SL_OK;
  if (leaving) {
    state->exit_requested = 1;
    *action = SL_KEY_ACTION_SUSPEND;
    return show_goodbye(state) == 0 ? SL_OK : SL_ERROR_IO;
  }
  if (key != SL_KEY_ENTER && key != SL_KEY_ALT_ENTER &&
      key != SL_KEY_CTRL_ENTER)
    return SL_OK;
  prompt = sl_prepare_prompt(sl, text);
  if (!prompt)
    return SL_ERROR_NOMEM;
  demo = !strcmp(prompt, "/demo");
  quit = state->remote && !strcmp(prompt, "/quit");
  sl_free_string(sl, prompt);
  if (demo) {
    if (sl_prompt_queue_draft_info(sl, &draft) != SL_OK)
      return SL_ERROR_IO;
    if (!draft.id) {
      *action = SL_KEY_ACTION_HANDLED;
      state->prompt_demo = !state->prompt_demo;
      state->next_demo_attempt = 0;
      if (sl->cancel_prompt_simulation(sl) != SL_OK ||
          sl->set_buffer(sl, "") != SL_OK)
        return SL_ERROR_IO;
      return set_chat_message(sl, state->prompt_demo ? "Prompt demo on."
                                                     : "Prompt demo off.");
    }
  }
  if (quit) {
    if (sl_prompt_queue_draft_info(sl, &draft) != SL_OK)
      return SL_ERROR_IO;
    if (!draft.id) {
      state->exit_requested = 1;
      *action = SL_KEY_ACTION_SUSPEND;
      return show_goodbye(state) == 0 ? SL_OK : SL_ERROR_IO;
    }
  }
  return SL_OK;
}

static int set_prompt_theme_from_environment(sl_t *sl) {
  const char *name;
  sl_prompt_theme_t theme;
  name = getenv("SOFTLINE_PROMPT_THEME");
  theme = SL_PROMPT_THEME_DEFAULT;
  if (name && name[0] != '\0') {
    if (strcmp(name, "plain") == 0)
      theme = SL_PROMPT_THEME_PLAIN;
    else if (strcmp(name, "accent") == 0)
      theme = SL_PROMPT_THEME_ACCENT;
    else if (strcmp(name, "dracula") == 0)
      theme = SL_PROMPT_THEME_DRACULA;
    else if (strcmp(name, "gruvbox") == 0)
      theme = SL_PROMPT_THEME_GRUVBOX;
    else if (strcmp(name, "monochrome") == 0)
      theme = SL_PROMPT_THEME_MONOCHROME;
    else if (strcmp(name, "monogreen") == 0)
      theme = SL_PROMPT_THEME_MONOGREEN;
    else if (strcmp(name, "outrun") == 0)
      theme = SL_PROMPT_THEME_OUTRUN;
    else if (strcmp(name, "riced") == 0)
      theme = SL_PROMPT_THEME_RICED;
    else if (strcmp(name, "synthwave") == 0)
      theme = SL_PROMPT_THEME_SYNTHWAVE;
    else if (strcmp(name, "default") != 0) {
      fprintf(stderr, "invalid SOFTLINE_PROMPT_THEME: %s\n", name);
      return -1;
    }
  }
  return sl_set_prompt_theme(sl, theme) == SL_OK ? 0 : -1;
}

static void report_failure(struct chat_state *state, const char *operation) {
  const char *softline_error;
  const char *mdf_error;
  int flags = -1;
  softline_error = state->sl ? sl_last_error(state->sl) : NULL;
  mdf_error = state->response_renderer
                  ? state->response_renderer->error(state->response_renderer)
                  : NULL;
  /* A fatal diagnostic must not turn bounded terminal failure into another
   * blocking write to the same saturated terminal. */
  if (isatty(STDERR_FILENO)) {
    flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags < 0 || fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK))
      return;
  }
  fprintf(stderr, "chat %s failed: %s%s%s\n", operation,
          softline_error ? softline_error : "unknown error",
          mdf_error ? "; libmdf: " : "", mdf_error ? mdf_error : "");
  if (flags >= 0)
    (void)fcntl(STDERR_FILENO, F_SETFL, flags);
}

#ifdef SOFTLINE_CBOR_TCP
static int remote_form_reply(void *context, const sl_form_result_t *result) {
  struct chat_state *state = context;
  return demo_client_form_result(state->remote, result);
}

static int remote_form_event(void *context, int kind, demo_packet_t *packet) {
  struct chat_state *state = context;
  if (kind == DEMO_FORM_ERROR) {
    const char *id = demo_string(packet);
    if (!id || !demo_packet_done(packet))
      return SL_ERROR_INVALID;
    demo_forms_retry(state->forms, id,
                     "The queue owner did not accept this response.");
    return SL_OK;
  }
  {
    demo_form_ref_t forms[DEMO_FORM_COUNT];
    const char *scope = demo_string(packet);
    unsigned long count = demo_number(packet);
    size_t i;
    if (!scope || count > DEMO_FORM_COUNT)
      return SL_ERROR_INVALID;
    for (i = 0; i < count; ++i) {
      forms[i].serial = demo_number(packet);
      forms[i].sample = (size_t)demo_number(packet);
    }
    return demo_packet_done(packet)
               ? demo_forms_sync(state->forms, scope, forms, (size_t)count)
               : SL_ERROR_INVALID;
  }
}

static int remote_event(void *context, int kind, const char *text) {
  struct chat_state *state = context;
  size_t i;
  int unavailable;
  switch (kind) {
  case DEMO_TERMINAL_STATE: {
    unsigned long active;
    int enabled;
    char *end;
    if (!text || *text < '0' || *text > '9')
      return SL_ERROR_INVALID;
    errno = 0;
    active = strtoul(text, &end, 10);
    if (errno || active > (size_t)-1 - DEMO_WWW_FDS || *end != ' ' ||
        (end[1] != '0' && end[1] != '1') || end[2])
      return SL_ERROR_INVALID;
    enabled = end[1] == '1';
    state->terminal_upstream = (size_t)active;
    demo_www_set_terminal_state(demo_web_listener(state->web), (size_t)active,
                                enabled);
    return SL_OK;
  }
  case DEMO_IMAGE_STARTED:
  case DEMO_IMAGE_STORING:
    state->image_active = 1;
    state->image_storing = kind == DEMO_IMAGE_STORING;
    return refresh_chat_activity(state) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_IMAGE_FINISHED:
  case DEMO_IMAGE_FAILED:
    state->image_active = state->image_storing = 0;
    if (state->remote_state != DEMO_READY)
      return SL_OK;
    if (refresh_chat_activity(state))
      return SL_ERROR_IO;
    if (kind == DEMO_IMAGE_FAILED && !state->busy && text)
      return set_chat_message(state->sl, text);
    return SL_OK;
  case DEMO_DISCONNECTED:
  case DEMO_CONNECTING:
  case DEMO_SYNCHRONIZING:
    unavailable = state->remote_state == DEMO_DISCONNECTED ||
                  state->remote_state == DEMO_CONNECTING ||
                  state->remote_state == DEMO_SYNCHRONIZING;
    state->remote_state = kind;
    if (kind != DEMO_SYNCHRONIZING)
      (void)demo_forms_sync(state->forms, NULL, NULL, 0);
    if (kind == DEMO_DISCONNECTED)
      demo_web_cancel_disconnected(state->web);
    if (kind == DEMO_CONNECTING)
      state->connecting_since = demo_monotonic_seconds();
    else if (kind == DEMO_DISCONNECTED)
      state->shell_requested = 0;
    /* Transport retries are observable to the host, but availability has
     * not changed until a synchronized snapshot arrives. Keep its frame. */
    if (unavailable)
      return SL_OK;
    /* Keep the previous availability message visible while changing activity
     * indicators; a connection attempt must not briefly look ready. */
    if (finish_response_document(state) ||
        sl_set_status_spinner(state->sl, 0) != SL_OK ||
        sl_set_status_busy(state->sl, 0) != SL_OK)
      return SL_ERROR_IO;
    state->busy = 0;
    demo_web_status(state->web,
                    "Disconnected; retrying automatically. Alt-R reconnects.",
                    0, NULL);
    return set_chat_message(
        state->sl, "Disconnected; retrying automatically. Alt-R reconnects.");
  case DEMO_READY:
    state->remote_state = kind;
    return set_busy(state, 0) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_PAUSED:
    state->remote_state = kind;
    demo_web_cancel_disconnected(state->web);
    (void)demo_forms_sync(state->forms, NULL, NULL, 0);
    return SL_OK;
  case DEMO_PROMPT:
    return render_user_prompt(state, text) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_RESPONSE_BEGIN:
    (void)snprintf(state->generation, sizeof(state->generation), "%s",
                   text ? text : "");
    if (finish_response_document(state))
      return SL_ERROR_IO;
    if (state->response_documents && state->response_renderer->begin_document(
                                         state->response_renderer) != MDF_OK)
      return SL_ERROR_IO;
    state->response_open = 1;
    state->response_bytes = 0;
    state->previous_response_char = 0;
    return set_busy(state, 1) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_OUTPUT:
    if (sync_geometry(state))
      return SL_ERROR_IO;
    for (i = 0; text[i]; ++i) {
      if (!state->response_open) {
        if (state->response_renderer->begin_document(
                state->response_renderer) != MDF_OK)
          return SL_ERROR_IO;
        state->response_open = 1;
      }
      if (state->response_renderer->feed(state->response_renderer, text + i,
                                         1) != MDF_OK)
        return SL_ERROR_IO;
      web_byte(state, text[i]);
      if (++state->response_bytes == 15 && refresh_chat_activity(state) != 0)
        return SL_ERROR_IO;
    }
    web_flush(state);
    return SL_OK;
  case DEMO_SEGMENT_END:
    return finish_response_document(state) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_OUTPUT_END:
    if (finish_response_document(state) || set_busy(state, 0))
      return SL_ERROR_IO;
    if (text && *text)
      demo_web_status(state->web, text, state->image_active, NULL);
    return SL_OK;
  case DEMO_MESSAGE:
    return command_message(state, text) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_NOTE:
    return render_note(state, text) == 0 ? SL_OK : SL_ERROR_IO;
  case DEMO_SHELL:
    if (finish_response_document(state))
      return SL_ERROR_IO;
    state->shell_requested = 0;
    state->remote_shell = 1;
    if (text && render_user_prompt(state, text))
      return SL_ERROR_IO;
    return sl_last_readline_status(state->sl) == SL_READLINE_SUSPENDED
               ? SL_OK
               : sl_suspend(state->sl);
  case DEMO_QUIT:
    state->exit_requested = 1;
    return show_goodbye(state) == 0 ? sl_suspend(state->sl) : SL_ERROR_IO;
  default:
    return SL_ERROR_INVALID;
  }
}

/* Reconnect policy belongs to this chat host. The adapter owns the transport
 * and reports state through remote_event; Softline owns neither policy. A
 * watched timer continues dispatching while the user is actively typing. */
static int reconnect_tick(sl_t *sl, const sl_watch_event_t *event,
                          void *context) {
  struct chat_state *state = context;
  (void)sl;
  if (demo_timer_drain(event->fd))
    return SL_ERROR_IO;
  if (state->remote_state == DEMO_DISCONNECTED ||
      ((state->remote_state == DEMO_CONNECTING ||
        state->remote_state == DEMO_SYNCHRONIZING) &&
       demo_monotonic_seconds() - state->connecting_since >= 3))
    return demo_client_reconnect(state->remote);
  return SL_OK;
}

static int setup_reconnect(struct chat_state *state) {
  const char *value = getenv("SOFTLINE_CHAT_RECONNECT_MS");
  char *end;
  unsigned long interval = 2000;
  if (value) {
    errno = 0;
    interval = strtoul(value, &end, 10);
    if (!*value || *end || errno || interval < 10 || interval > 60000) {
      fprintf(stderr, "SOFTLINE_CHAT_RECONNECT_MS must be 10..60000\n");
      return -1;
    }
  }
  state->reconnect_ms = (unsigned int)interval;
  state->reconnect_fd = demo_timer_create(state->reconnect_ms);
  if (state->reconnect_fd < 0) {
    perror("reconnect timer");
    return -1;
  }
  return sl_watch_add(state->sl, state->reconnect_fd, SL_WATCH_READ,
                      reconnect_tick, state, &state->reconnect_watch) == SL_OK
             ? 0
             : -1;
}

static int reconnect_editor(sl_t *sl, sl_key_t key, void *context,
                            sl_key_action_t *action) {
  struct chat_state *state = context;
  (void)sl;
  (void)key;
  *action = SL_KEY_ACTION_HANDLED;
  state->shell_requested = 0;
  return demo_client_reconnect(state->remote);
}

#endif
static int web_submit(void *context, const char *text, int steer,
                      sl_queue_request_id_t *request_id) {
  struct chat_state *state = context;
  int result, stopped, resume;
  size_t index;
  if (is_terminal_only_command(text))
    return SL_ERROR_UNSUPPORTED;
  if (state->remote) {
    sl_queue_request_t request;
    memset(&request, 0, sizeof(request));
    request.operation = SL_QUEUE_OFFER;
    request.text = text;
    request.mode =
        steer ? SL_PROMPT_QUEUE_MODE_STEER : SL_PROMPT_QUEUE_MODE_QUEUED;
    return sl_queue_backend_request(state->sl, &request, request_id);
  }
  if (chat_local_command(text)) {
    int handled;
    return handle_command(state, text, &handled) == 0 ? SL_OK : SL_ERROR;
  }
  result = sl_get_prompt_queue_stopped(state->sl, &stopped);
  if (result != SL_OK)
    return result;
  resume = stopped && !state->busy && text[0] != '/' && text[0] != '!';
  index = resume ? 0 : sl_prompt_queue_count(state->sl);
  result = sl_prompt_queue_insert(state->sl, index, text, 0, NULL);
  if (result == SL_OK && resume)
    result = sl_prompt_queue_resume(state->sl);
  if (result == SL_OK && (steer || (stopped && state->busy))) {
    /* Release the new entry from the stop and preserve its delivery mode. */
    result = sl_prompt_queue_promote(state->sl, index);
    if (result == SL_OK && !steer)
      result = sl_prompt_queue_set_mode(state->sl, index,
                                        SL_PROMPT_QUEUE_MODE_QUEUED);
  }
  if (result == SL_OK && sync_queue_readiness(state, 0, 0))
    result = SL_ERROR_IO;
  /* The queue accepts immediately; only its visual projection is delayed. */
  return result;
}

static int web_send_local_entry(struct chat_state *state, size_t index) {
  char *text;
  struct queued_turn queued;
  sl_prompt_queue_entry_info_t info;
  int result, ready;
  if (sl_prompt_queue_promotion_ready(state->sl, index, &ready) != SL_OK ||
      !ready || sl_prompt_queue_info(state->sl, index, &info) != SL_OK)
    return SL_ERROR_CONFLICT;
  if (sl_prompt_queue_peek(state->sl, index, &text) != SL_OK)
    return SL_ERROR_IO;
  queued.index = index;
  queued.id = info.id;
  queued.promote = 1;
  result = dispatch_local_entry(state, &queued, text);
  sl_free_string(state->sl, text);
  return result;
}

static int web_cancel(void *context, const char *generation,
                      unsigned long token) {
  struct chat_state *state = context;
  if (*generation && (!state->busy || strcmp(generation, state->generation)))
    return SL_ERROR_CONFLICT;
#ifdef SOFTLINE_CBOR_TCP
  if (state->remote) {
    int status = demo_client_cancel(state->remote, generation, token);
    return status == SL_OK ? DEMO_WEB_CANCEL_PENDING : status;
  }
#endif
  if (sl_prompt_queue_stop(state->sl) != SL_OK ||
      (state->busy && cancel_response(state)))
    return SL_ERROR;
  return SL_OK;
}

static int web_control(void *context, const char *action, const char *id,
                       const char *revision, sl_queue_request_id_t *out) {
  struct chat_state *state = context;
  int promote = !strcmp(action, "promote");
  if (!promote && strcmp(action, "approve") && strcmp(action, "reject"))
    return SL_ERROR_INVALID;
  if (state->remote) {
    sl_queue_request_t request;
    memset(&request, 0, sizeof(request));
    request.operation = promote                      ? SL_QUEUE_SET_INTENT
                        : !strcmp(action, "approve") ? SL_QUEUE_APPROVE
                                                     : SL_QUEUE_WITHDRAW;
    if (promote) {
      request.mode = SL_PROMPT_QUEUE_MODE_STEER;
      request.enabled = DEMO_SET_INTENT_IF_PAUSED;
    }
    request.item_id = id;
    request.item_revision = revision;
    return sl_queue_backend_request(state->sl, &request, out);
  } else {
    char *end;
    unsigned long value;
    errno = 0;
    value = strtoul(id, &end, 10);
    if (errno || !*id || *end || !value)
      return SL_ERROR_INVALID;
    if (promote) {
      size_t index;
      for (index = 0; index < sl_prompt_queue_count(state->sl); ++index) {
        sl_prompt_queue_entry_info_t info;
        if (sl_prompt_queue_info(state->sl, index, &info) != SL_OK)
          return SL_ERROR;
        if (info.id == value)
          return web_send_local_entry(state, index);
      }
      return SL_ERROR_CONFLICT;
    }
    return !strcmp(action, "approve")
               ? sl_prompt_queue_approve(state->sl, value)
               : sl_prompt_queue_reject(state->sl, value);
  }
}
#ifdef SOFTLINE_CBOR_TCP
static int web_image(void *context, sl_t *source,
                     const sl_image_paste_event_t *event) {
  struct chat_state *state = context;
  return demo_client_image_event(state->remote, source, event);
}
#endif
static int web_edit(void *context, const char *id, const char *revision,
                    const char *text, const char *token,
                    sl_prompt_queue_mode_t mode, int promote,
                    sl_queue_request_id_t *out) {
  struct chat_state *state = context;
  size_t i;
  if (text && is_terminal_only_command(text))
    return SL_ERROR_UNSUPPORTED;
  if (state->remote) {
    sl_queue_request_t request;
    int status;
    if (!token) {
      sl_queue_backend_info_t info;
      sl_queue_entry_t entry;
      if (sl_queue_backend_info(state->sl, &info) != SL_OK)
        return SL_ERROR;
      for (i = 0; i < info.visible_count; ++i)
        if (sl_queue_backend_entry(state->sl, i, &entry) == SL_OK &&
            !strcmp(entry.id, id) && entry.edit_held)
          return SL_ERROR_CONFLICT;
    }
    memset(&request, 0, sizeof(request));
    request.operation = token ? text ? SL_QUEUE_END_EDIT : SL_QUEUE_ABORT_EDIT
                              : SL_QUEUE_BEGIN_EDIT;
    request.item_id = id;
    request.item_revision = revision;
    request.edit_token = token;
    request.text = token ? text : NULL;
    request.mode = mode;
    request.enabled = token && text && promote;
    status = sl_queue_backend_request(state->sl, &request, out);
    if (status != SL_OK && token && text) {
      request.operation = SL_QUEUE_ABORT_EDIT;
      request.text = NULL;
      request.enabled = 0;
      (void)sl_queue_backend_request(state->sl, &request, NULL);
    }
    return status;
  }
  for (i = 0; i < sl_prompt_queue_count(state->sl); ++i) {
    sl_prompt_queue_entry_info_t info;
    char current[32];
    if (sl_prompt_queue_info(state->sl, i, &info) != SL_OK)
      return SL_ERROR;
    (void)snprintf(current, sizeof(current), "%lu", info.id);
    if (!strcmp(current, id)) {
      sl_prompt_id_t item = info.id;
      sl_prompt_queue_mode_t saved_mode = info.mode;
      int status = sl_prompt_queue_replace(state->sl, i, text);
      if (status != SL_OK || !promote)
        return status;
      status =
          sl_prompt_queue_set_mode(state->sl, i, SL_PROMPT_QUEUE_MODE_STEER);
      if (status != SL_OK)
        return status;
      status = sl_prompt_queue_info(state->sl, i, &info);
      if (status != SL_OK)
        return status;
      if ((!state->busy || info.policy.independent) &&
          (info.eligible ||
           (info.stopped && !info.held && info.policy.executable))) {
        status = web_send_local_entry(state, i);
        if (status == SL_OK)
          return status;
        if (status != SL_ERROR_CONFLICT) {
          if (sl_prompt_queue_info(state->sl, i, &info) == SL_OK &&
              info.id == item &&
              sl_prompt_queue_set_mode(state->sl, i, saved_mode) == SL_OK)
            return DEMO_WEB_EDIT_SAVED;
          return status;
        }
      }
      return sl_prompt_queue_promote(state->sl, i);
    }
  }
  return SL_ERROR_CONFLICT;
}
#ifdef SOFTLINE_CBOR_TCP
static void web_result(void *context, const sl_queue_result_t *result) {
  struct chat_state *state = context;
  demo_web_result(state->web, result);
}
static void web_cancel_result(void *context, unsigned long token,
                              int accepted) {
  struct chat_state *state = context;
  demo_web_cancel_result(state->web, token,
                         accepted ? NULL : "That response has already ended.");
}
#endif
static volatile sig_atomic_t web_quit;
static void stop_web(int signum) {
  (void)signum;
  web_quit = 1;
}
static int run_web_only(struct chat_state *state) {
  (void)signal(SIGINT, stop_web);
  (void)signal(SIGTERM, stop_web);
  while (!web_quit && !state->exit_requested && !state->demo_failed) {
    struct pollfd fds[DEMO_WWW_FDS + 1];
    int count, timeout, result;
    chat_idle(state->sl, state);
    if (state->demo_failed)
      break;
    count =
        demo_www_descriptors(demo_web_listener(state->web), fds, DEMO_WWW_FDS);
    if (count < 0)
      return -1;
    fds[count].fd = state->watch_fd;
    fds[count].events = POLLIN;
    fds[count].revents = 0;
    /* The bounded tick also drives optional host approval-demo injection. */
    timeout = demo_web_timeout(state->web, 100);
    result = poll(fds, (nfds_t)(count + 1), timeout);
    if (result < 0 && errno != EINTR)
      return -1;
    if (result > 0 && fds[count].revents) {
      sl_watch_event_t event;
      memset(&event, 0, sizeof(event));
      event.fd = state->watch_fd;
      event.events = SL_WATCH_READ;
      if (operation_watch(state->sl, &event, state) != SL_OK)
        return -1;
    }
  }
  return state->demo_failed ? -1 : 0;
}

int main(int argc, char **argv) {
  static const char *const status_elements[] = {"streaming demo", "ctx 36%",
                                                "demo/project", "queue demo"};
  struct chat_state state;
  sl_prompt_source_t source;
  sl_readline_status_t status;
  char *line;
  int interactive;
  int exit_code;
  int cancelled_busy;

  memset(&state, 0, sizeof(state));
  state.stream_initial_delay =
      demo_stream_initial_delay(getenv("SOFTLINE_CHAT_CHAR_MS"));
  demo_charts_init(&state.charts,
                   (unsigned long)time(NULL) ^ (unsigned long)getpid());
  state.reconnect_fd = -1;
  state.watch_fd = -1;
  state.worker_pid = -1;
  state.null_fd = -1;
  state.web_only = argc == 2 && !strcmp(argv[1], "--web-only");
  interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
  if (state.web_only)
    interactive = 1;
  state.interactive = interactive;
  exit_code = 0;
#ifdef SOFTLINE_CBOR_TCP
  if (argc == 3) {
    sl_config_t config;
    char *end;
    long port = strtol(argv[2], &end, 10);
    if (!*argv[2] || *end || port < 1 || port > 65535 || !interactive) {
      fprintf(stderr,
              "Remote chat requires an interactive terminal and HOST PORT.\n");
      return 1;
    }
    state.remote = demo_client_create(argv[1], (unsigned short)port);
    if (!state.remote)
      return 1;
    sl_config_init(&config);
    config.prompt_queue = 1;
    config.prompt_queue_max_entries = 64;
    config.queue_backend = demo_client_backend(state.remote);
    config.queue_backend_context = state.remote;
    if (demo_client_image_config(state.remote, &config) != SL_OK) {
      destroy_remote(&state);
      return 1;
    }
    state.sl = sl_create_with_config(&config);
  } else
#endif
      if (state.web_only) {
    sl_config_t config;
    state.null_fd = open("/dev/null", O_RDWR);
    if (state.null_fd < 0)
      return 1;
    sl_config_init(&config);
    config.input_fd = config.output_fd = state.null_fd;
    state.sl = sl_create_with_config(&config);
  } else if (argc == 1)
    state.sl = sl_create();
  else {
#ifdef SOFTLINE_CBOR_TCP
    fprintf(stderr, "usage: %s [127.0.0.1 PORT | --web-only]\n", argv[0]);
#else
    fprintf(stderr,
            "usage: %s [--web-only]. TCP chat requires SL_ENABLE_CBOR_TCP.\n",
            argv[0]);
#endif
    return 1;
  }
  if (!state.sl) {
    fprintf(stderr, "failed to create softline\n");
    destroy_remote(&state);
    return 1;
  }
  {
    const char *delay = getenv("SOFTLINE_QUEUE_DISPLAY_DELAY_MS");
    if (delay) {
      char *end;
      long value;
      errno = 0;
      value = strtol(delay, &end, 10);
      if (*delay < '0' || *delay > '9' || *end || errno || value < 0 ||
          value > INT_MAX ||
          sl_set_prompt_queue_display_delay(state.sl, (int)value) != SL_OK) {
        fprintf(
            stderr,
            "SOFTLINE_QUEUE_DISPLAY_DELAY_MS must be an integer from 0 to %d\n",
            INT_MAX);
        sl_destroy(state.sl);
        destroy_remote(&state);
        return 1;
      }
    }
  }
  {
    const char *links = getenv("SOFTLINE_OSC8");
    sl_osc8_mode_t mode = SL_OSC8_AUTO;
    if (links && *links) {
      if (!strcmp(links, "on"))
        mode = SL_OSC8_ON;
      else if (!strcmp(links, "off"))
        mode = SL_OSC8_OFF;
      else if (strcmp(links, "auto")) {
        fprintf(stderr, "SOFTLINE_OSC8 must be off, on or auto\n");
        sl_destroy(state.sl);
        destroy_remote(&state);
        return 1;
      }
    }
    if (sl_set_osc8_mode(state.sl, mode) != SL_OK) {
      sl_destroy(state.sl);
      destroy_remote(&state);
      return 1;
    }
  }
  if (demo_completion_setup(state.sl, 1) != SL_OK) {
    report_failure(&state, "completion setup");
    sl_destroy(state.sl);
    destroy_remote(&state);
    return 1;
  }
  if (sl_history_open(state.sl, "softline.examples.chat",
                      getenv("SOFTLINE_HISTORY_DIR")) != SL_OK ||
      sl_history_set_auto_add(state.sl, 1) != SL_OK) {
    report_failure(&state, "history setup");
    sl_destroy(state.sl);
    destroy_remote(&state);
    return 1;
  }
  state.columns = mdf_terminal_width(STDOUT_FILENO, 80);
  {
    demo_web_ops_t ops;
    int enabled;
    memset(&ops, 0, sizeof(ops));
    ops.submit = web_submit;
    ops.control = web_control;
    ops.cancel = web_cancel;
    ops.edit = web_edit;
    ops.terminal_unlock_command = "/terminal-lock off";
#ifdef SOFTLINE_CBOR_TCP
    if (state.remote)
      ops.image = web_image;
#endif
    state.web = demo_web_open(state.sl, &ops, &state, 8080, &enabled);
    if ((enabled && !state.web) || (state.web_only && !enabled)) {
      fprintf(stderr, "web listener: %s\n",
              enabled ? strerror(errno) : "--web-only requires SOFTLINE_WEB=1");
      exit_code = 1;
      goto cleanup;
    }
    if (state.web && !state.web_only &&
        demo_www_attach(demo_web_listener(state.web), state.sl) != SL_OK) {
      report_failure(&state, "web watches");
      exit_code = 1;
      goto cleanup;
    }
    if (state.web)
      fprintf(stderr, "WEB http://127.0.0.1:%u\n",
              (unsigned int)demo_web_port(state.web));
#ifdef SOFTLINE_CBOR_TCP
    if (state.web && state.remote)
      demo_client_results(state.remote, web_result, web_cancel_result, &state);
#endif
  }
  if (interactive)
    (void)signal(SIGINT, keep_chat_on_interrupt);
  if (interactive && !state.web_only) {
    char history[DEMO_TRANSCRIPT_HISTORY];
    int i;
    for (i = 0; i < 2; ++i)
      if (sl_transcript_add(state.sl, demo_transcript_titles[i],
                            DEMO_TRANSCRIPT_ROWS, DEMO_TRANSCRIPT_COLUMNS,
                            &state.transcripts[i]) != SL_OK) {
        report_failure(&state, "transcript setup");
        exit_code = 1;
        goto cleanup;
      }
    state.transcript_step = DEMO_TRANSCRIPT_SEED;
    state.next_transcript_step =
        demo_monotonic_seconds() + DEMO_TRANSCRIPT_INTERVAL;
    demo_transcript_history(state.transcript_step, 0, history);
    if (write_transcripts(&state, history, 1)) {
      report_failure(&state, "transcript content");
      exit_code = 1;
      goto cleanup;
    }
  }
  if ((interactive &&
       ((!state.remote && sl_set_prompt_queue(state.sl, 1, 64, 3) != SL_OK) ||
        sl_set_prompt_queue_profile(
            state.sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) != SL_OK ||
        (!state.remote &&
         sl_set_prompt_queue_delivery(
             state.sl, SL_PROMPT_QUEUE_DELIVERY_AUTO) != SL_OK) ||
        (!state.remote && sl_set_prompt_queue_policy(state.sl, classify_prompt,
                                                     &state) != SL_OK) ||
        sl_set_statusline(state.sl, 1, 0) != SL_OK ||
        sl_set_status_elements(state.sl, status_elements,
                               sizeof(status_elements) /
                                   sizeof(status_elements[0])) != SL_OK ||
        set_prompt_theme_from_environment(state.sl) != 0 ||
        sl_bind_key(state.sl, SL_KEY_ESCAPE, cancel_editor_key, NULL) !=
            SL_OK ||
        sl_bind_key(state.sl, SL_KEY_ALT_BASE + 's', shell_editor_key,
                    &state) != SL_OK ||
        sl_bind_key(state.sl, SL_KEY_CTRL_D, exit_editor_key, &state) !=
            SL_OK ||
        sl_bind_key(state.sl, SL_KEY_ENTER, exit_editor_key, &state) != SL_OK ||
        sl_bind_key(state.sl, SL_KEY_ALT_ENTER, exit_editor_key, &state) !=
            SL_OK ||
        sl_bind_key(state.sl, SL_KEY_ALT_BASE + 'q', exit_editor_key, &state) !=
            SL_OK)) ||
      state.sl->output_stream_begin(state.sl) != SL_OK ||
      new_renderer(&state, &state.note_renderer) != 0 ||
      new_renderer(&state, &state.response_renderer) != 0) {
    report_failure(&state, "setup");
    exit_code = 1;
    goto cleanup;
  }
  if (interactive) {
    if (set_busy(&state, 0) != 0 || setup_approval_demo(&state) != 0) {
      exit_code = 1;
      goto cleanup;
    }
    state.forms = demo_forms_open(state.sl, state.web, demo_monotonic_seconds(),
                                  state.web_only ? NULL : render_question,
                                  form_reply, &state);
    if (!state.forms) {
      exit_code = 1;
      goto cleanup;
    }
    if (sl_set_idle_callback(state.sl, chat_idle, &state) != SL_OK) {
      exit_code = 1;
      goto cleanup;
    }
#ifdef SOFTLINE_CBOR_TCP
    if (state.remote) {
      demo_forms_remote(state.forms, remote_form_reply);
      demo_client_form_events(state.remote, remote_form_event);
      demo_client_events(state.remote, remote_event, &state);
      demo_client_options(state.remote, state.stream_initial_delay,
                          state.approval_demo, state.approval_interval_ms,
                          state.approval_seed);
      if (demo_client_attach(state.remote, state.sl) != SL_OK ||
          setup_reconnect(&state) != 0 ||
          sl_bind_key(state.sl, SL_KEY_ALT_BASE + 'r', reconnect_editor,
                      &state) != SL_OK ||
          sl_bind_key(state.sl, SL_KEY_CTRL_ENTER, exit_editor_key, &state) !=
              SL_OK) {
        exit_code = 1;
        goto cleanup;
      }
    }
#endif
  }
  if (interactive && !state.web_only) {
    if (render_terminal_note(
            &state,
            "Enter sends or queues; Alt-Enter steers or promotes; "
            "Alt-E edits queue. Esc/Ctrl-C cancels; `/quit` or Alt-Q leaves. "
            "`!sh` or `/shell` opens your shell between turns; "
            "Policy demo: `/status` / `/approve` / `/steer` / `/resume`. "
            "Alt-S opens it while preserving your draft.") != 0) {
      report_failure(&state, "initial output");
      exit_code = 1;
      goto cleanup;
    }
    if (render_terminal_note(
            &state,
            "Completion demo: type `h` for a dim suggestion; Tab accepts, "
            "more Tabs cycle. Backspace restarts matching. "
            "Try `say ver` + Tab on any line; Ctrl-J adds a line; "
            "`/q` + Tab completes `/quit`. "
            "`/` resolves commands; `@` lists one directory at a time (except "
            ".git). "
            "Tab cycles; Right/Ctrl-F commits and previews the next list. "
            "Enter or a separating space removes `@` from a completed "
            "filename. "
            "[Hyperlink demo](https://pkt.systems).") != 0) {
      report_failure(&state, "completion demo output");
      exit_code = 1;
      goto cleanup;
    }
    if (state.approval_demo &&
        render_terminal_note(
            &state,
            "Approval demo: queued and steering requests arrive "
            "every 10-20 seconds. Alt-A focuses approvals; Alt-Y approves, "
            "Alt-N rejects while focused, Alt-E edits, Esc returns. "
            "`/approve` toggles auto-approval; `/approve on|off` sets it.") !=
            0) {
      exit_code = 1;
      goto cleanup;
    }
    if (demo_forms_enabled(state.forms) &&
        render_terminal_note(
            &state, "Form demo: sample approvals and questions appear "
                    "during chat. Use Alt-A to review them or run `/form` "
                    "to queue one now.") != 0) {
      exit_code = 1;
      goto cleanup;
    }
  }
  if (state.web_only) {
    exit_code = run_web_only(&state) ? 1 : 0;
    goto cleanup;
  }
  for (;;) {
    source = SL_PROMPT_SOURCE_NONE;
    line = sl_next_prompt(state.sl, NULL, &source);
    if (state.demo_failed) {
      sl_free_string(state.sl, line);
      report_failure(&state, "approval demo");
      exit_code = 1;
      break;
    }
    if (state.exit_requested) {
      if (line)
        sl_free_string(state.sl, line);
      break;
    }
    if (!line) {
      status = sl_last_readline_status(state.sl);
      if (status == SL_READLINE_SUSPENDED) {
#ifdef SOFTLINE_CBOR_TCP
        if (state.remote) {
          if (!state.remote_shell) {
            exit_code = 1;
            break;
          }
          demo_client_pause(state.remote);
        }
#endif
        if (run_shell(&state, 1) != 0) {
          report_failure(&state, "shell handoff");
          exit_code = 1;
          break;
        }
#ifdef SOFTLINE_CBOR_TCP
        if (state.remote) {
          state.remote_shell = 0;
          (void)demo_client_reconnect(state.remote);
        }
#endif
        continue;
      }
      if (status == SL_READLINE_CANCELLED ||
          status == SL_READLINE_INTERRUPTED) {
        cancelled_busy = interactive && state.busy;
#ifdef SOFTLINE_CBOR_TCP
        if (state.remote) {
          state.shell_requested = 0;
          if (demo_client_cancel(state.remote, NULL, 0) != SL_OK) {
            (void)set_chat_message(
                state.sl,
                "Disconnected; retrying automatically. Alt-R reconnects.");
            continue;
          }
          (void)finish_response_document(&state);
          (void)set_busy(&state, 0);
        }
#endif
        if ((cancelled_busy && !state.remote && cancel_response(&state)) ||
            (interactive &&
             (cancelled_busy
                  ? render_terminal_note(&state, "*Operation cancelled.*")
                  : render_note(&state, "*Cancelled.*")))) {
          report_failure(&state, "cancel");
          exit_code = 1;
          break;
        }
        continue;
      }
      if (status == SL_READLINE_ERROR) {
        report_failure(&state, "readline");
        exit_code = 1;
      }
      break;
    }
    if (strcmp(line, "/quit") == 0) {
      if (show_goodbye(&state) != 0)
        exit_code = 1;
      sl_free_string(state.sl, line);
      break;
    }
    if (line[0] == '\0') {
      sl_free_string(state.sl, line);
      if (interactive && render_note(&state, "*Empty turn ignored.*") != 0) {
        exit_code = 1;
        break;
      }
      continue;
    }
    if (is_shell_command(line)) {
      int failed = 0;
      if (!interactive || state.busy) {
        failed = render_note(
            &state, !interactive ? "Shell requires an interactive terminal."
                                 : "Shell is available only between turns.");
      } else {
        failed =
            render_user_prompt(&state, line) != 0 || run_shell(&state, 0) != 0;
      }
      sl_free_string(state.sl, line);
      if (failed) {
        report_failure(&state, "shell handoff");
        exit_code = 1;
        break;
      }
      continue;
    }
    if (interactive) {
      int handled;
      if (handle_command(&state, line, &handled) != 0) {
        sl_free_string(state.sl, line);
        report_failure(&state, "command");
        exit_code = 1;
        break;
      }
      if (handled) {
        sl_free_string(state.sl, line);
        continue;
      }
    }
    if ((interactive && !state.busy ? start_operation(&state, line, NULL)
                                    : render_user_prompt(&state, line)) != 0) {
      sl_free_string(state.sl, line);
      report_failure(&state, "operation start");
      exit_code = 1;
      break;
    }
    sl_free_string(state.sl, line);
    (void)source;
  }

cleanup:
  demo_forms_close(state.forms);
#ifdef SOFTLINE_CBOR_TCP
  demo_client_results(state.remote, NULL, NULL, NULL);
#endif
  demo_web_close(state.web);
  state.web = NULL;
  if (state.reconnect_watch)
    (void)sl_watch_remove(state.sl, state.reconnect_watch);
  if (state.reconnect_fd >= 0)
    close(state.reconnect_fd);
  if (state.busy && !state.remote)
    (void)cancel_operation(&state);
  if (state.note_renderer)
    state.note_renderer->destroy(state.note_renderer);
  if (state.response_renderer)
    state.response_renderer->destroy(state.response_renderer);
  if (state.sl) {
    if (state.sl->output_stream_end)
      (void)state.sl->output_stream_end(state.sl);
    sl_destroy(state.sl);
  }
  destroy_remote(&state);
  if (state.null_fd >= 0)
    close(state.null_fd);
  return exit_code;
}
