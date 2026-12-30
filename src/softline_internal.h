#ifndef SOFTLINE_INTERNAL_H
#define SOFTLINE_INTERNAL_H

#include "softline/softline.h"
#include "softline_completion.h"
#include "softline_edit.h"
#include "softline_form.h"
#include "softline_history.h"
#include "softline_surface.h"
#include "softline_tty_guard.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

#define SL_BUF_INITIAL 256
#define SL_LINE_DEFAULT_MAX (128u * 1024u)
#define SL_HISTORY_DEFAULT_MAX 100
#define SL_PROMPT_QUEUE_DEFAULT_MAX 64
#define SL_PROMPT_QUEUE_DEFAULT_PREVIEWS 3
#define SL_ERROR_LEN 160
#define SL_DEFAULT_PROMPT "> "
#define SL_MAX_KEY_BINDINGS 64
#define SL_MAX_WATCHES 32
#define SL_PENDING_INPUT_MAX 32

typedef struct sl_key_binding {
  sl_key_t key;
  sl_key_callback_t callback;
  void *userdata;
} sl_key_binding_t;

typedef struct sl_history {
  char **items;
  int len;
  int max_len;
} sl_history_t;

typedef struct sl_prompt_queue_entry {
  char *text;
  sl_prompt_queue_entry_info_t info;
  int history_recorded;
  int64_t display_started;
} sl_prompt_queue_entry_t;

typedef struct sl_prompt_queue {
  sl_prompt_queue_entry_t *items;
  int len;
  int cap;
  int max_entries;
  int preview_entries;
  int display_delay_ms;
  int display_visible;
  int64_t display_deadline;
  int enabled;
  int remote;
  sl_prompt_id_t serial;
  sl_prompt_id_t last_id;
  sl_prompt_queue_mode_t last_mode;
  int auto_approval;
  sl_prompt_id_t approval_id;
  sl_prompt_id_t approval_preview_id;
  unsigned long approval_epoch, approval_rendered_epoch;
  unsigned int focus_epoch, rendered_focus_epoch;
  int approval_overflow;
  int approval_focused;
  int approval_review;
  int draining_inline;
  int approval_reject;
  /* Own the original while its text is edited; its queue slot stays reserved.
   */
  sl_prompt_queue_entry_t editing;
  /* Reserved position among visible entries, adjusted by queue mutations.
   * An insertion at this position follows the reserved entry. */
  int editing_index;
  /* A queued-turns cancellation retains drafts but stops automatic FIFO
   * release until the user intentionally submits or promotes a turn. */
  int stopped;
  int host_controls_delivery;
  sl_prompt_queue_delivery_t delivery;
  sl_prompt_queue_profile_t profile;
  sl_prompt_queue_keys_t keys;
  sl_prompt_queue_policy_callback_t policy_callback;
  void *policy_userdata;
} sl_prompt_queue_t;

sl_prompt_id_t sl_prompt_queue_approval_head(const sl_prompt_queue_t *queue);
void sl_prompt_queue_approval_changed(sl_prompt_queue_t *queue);

typedef struct sl_backend sl_backend_t;
typedef struct sl_image sl_image_t;

typedef struct sl_statusline {
  char *elements[SL_STATUS_MAX_ELEMENTS];
  size_t count;
  size_t start_element;
  int enabled;
  int busy;
  int spinner;
  char idle_marker;
  int truncated;
  int spinner_frame;
  int spinner_time_valid;
  struct timeval spinner_time;
} sl_statusline_t;

typedef struct sl_watch {
  sl_watch_id_t id;
  int fd;
  unsigned int events;
  sl_watch_callback_t callback;
  void *userdata;
} sl_watch_t;

/* Logical prompt rows retained while the terminal reflows their physical
 * cells. Transcript bytes never enter this frame. */
typedef struct {
  char **lines;
  size_t *lens;
  int *cols;
  int rows;
  int editor_first;
  int cursor_row;
  int cursor_col;
} sl_reflow_frame_t;

typedef struct sl_history_search {
  char *saved;
  char *query;
  size_t query_len;
  size_t query_cap;
  int match_index;
  int has_match;
  char *prompt;
} sl_history_search_t;

typedef struct {
  sl_prompt_id_t id;
  sl_queue_request_id_t recovery;
  unsigned long epoch;
  unsigned int focus_epoch;
  sl_prompt_id_t inline_id;
  unsigned long next_form;
} sl_review_target_t;

/* The first byte fixes the available targets. The completed shortcut
 * selects one of them before any deferred key is queued. */
typedef struct {
  sl_review_target_t target;
  sl_prompt_id_t offered, modal;
  unsigned long cycle_epoch;
} sl_review_input_t;

typedef struct sl_impl {
  sl_form_live_t *forms, *form, *form_focus_pending;
  unsigned long form_serial;
  int64_t form_preview_deadline;
  enum {
    SL_FORM_PASTE_NONE,
    SL_FORM_PASTE_EDIT,
    SL_FORM_PASTE_DISCARD
  } form_paste;
  sl_image_t *image;
  sl_image_paste_callback_t image_callback;
  void *image_context;
  size_t image_limit;
  int image_source_timeout, image_host_timeout, image_total_timeout;
  int image_callback_active;
  int image_literal;
  struct sl_pty *terminal_children;
  int terminal_active;
  int terminal_recovery_pending;
  int terminal_recovery_display;
  /* Producer endpoint before a teardown or recovery write moves the cursor. */
  int terminal_recovery_row, terminal_recovery_col;
  int terminal_recovery_rows, terminal_recovery_width;
  int terminal_recovery_line_open;
  /* Only the geometry of any prompt rows left by a failed clear. */
  int terminal_recovery_frame_top, terminal_recovery_frame_count;
  int terminal_recovery_frame_height, terminal_recovery_frame_width;
  struct sl_transcripts *transcripts;
  struct sl_output_backlog *output_backlog;
  int input_fd;
  int output_fd;
  /* Input handed back by a terminal relay as it exits. */
  char *pending_input;
  size_t pending_input_len;
  int screen_width;
  int live_scroll_region;
  int clear_prompt_on_exit;
  int auto_scroll_pinned;
  int scroll_region_pin_pending;
  int output_stream_active;
  int output_write_active;
  int output_trailing_newlines;
  int output_ansi_state;
  const char *startup_banner;
  sl_osc8_info_t osc8;
  /* One bounded incomplete control/UTF-8 unit; never producer text. */
  char output_pending[SL_OSC8_MAX_BYTES];
  size_t output_pending_len;
  sl_surface_t *output_surface;
  /* Append point after an ordinary stream close. */
  int native_cursor_valid;
  int native_cursor_row, native_cursor_height, native_cursor_width;
  int native_history_rows; /* Viewport shifts only; no transcript storage. */
  char *buf;
  size_t len;
  size_t cap;
  size_t line_max_len;
  int disable_prompt_trim;
  int disable_image_paste;
  char *image_paste_path_template;
  size_t cursor;
  sl_edit_t edit;
  sl_completion_state_t completion;
  int preferred_column;
  int preferred_column_width;
  int preferred_column_valid;
  int control_x_pending;
  int raw_active;
  sl_tty_guard_t *raw_guard, *terminal_guard;
  struct termios original_termios;
  sl_history_t history;
  /* Sole reverse-search mode flag; readable by application key bindings. */
  int history_search_active;
  char *history_key;
  sl_history_append_callback_t history_append;
  void *history_userdata;
  sl_history_store_t *history_store;
  int history_busy;
  int history_auto_add;
  sl_prompt_queue_t prompt_queue;
  sl_backend_t *backend;
  sl_prompt_theme_t prompt_theme;
  char *quoted_prompt_prefix;
  sl_quote_style_t quoted_prompt_style;
  int quoted_prompt_style_custom;
  sl_statusline_t statusline;
  char *status_message;
  char *status_message_prefix;
  sl_theme_color_t status_message_prefix_color;
  sl_theme_color_t status_message_text_color;
  int history_index;
  char *history_edit;
  int bracketed_paste;
  size_t paste_begin_prefix, paste_end_prefix;
  sl_review_input_t review_input;
  int cursor_hidden;
  int rendered_rows;
  int rendered_dialog;
  unsigned long rendered_form_serial;
  int resize_width, resize_height;
  int64_t resize_deadline;
  int rendered_editor_first;
  int rendered_top_row;
  int rendered_cursor_row;
  int rendered_cursor_col;
  /* Logical cursor is part of the prompt frame; this tracks whether the
   * terminal cursor currently matches it. Output may invalidate only this. */
  int rendered_cursor_valid;
  int rendered_width;
  int rendered_height;
  int native_prompt_rows;
  /* First visual input row in the local editor viewport. Never producer text.
   */
  int editor_view_first;
  char **rendered_lines;
  size_t *rendered_lens;
  int *rendered_cols;
  int rendered_cap;
  sl_reflow_frame_t reflow_frame;
  const char *active_prompt;
  /* Owned prompt text only; producer transcript is never retained. */
  char *retained_prompt;
  int output_reconcile_active;
  int active_readline;
  int readline_suspended;
  /* Input ownership survives a suspended read, including a partial paste. */
  int draining_dialog;
  enum {
    SL_APPROVAL_EDIT_NONE,
    SL_APPROVAL_EDIT_QUEUED,
    SL_APPROVAL_EDIT_ACQUIRING
  } approval_edit;
  sl_prompt_id_t suspended_review_id;
  unsigned long suspended_review_epoch;
  sl_history_search_t suspended_search;
  int request_submit;
  unsigned long draft_revision;
  struct {
    char *text;
    size_t length, offset;
    int64_t deadline;
    unsigned long revision;
    sl_prompt_simulation_options_t options;
  } prompt_simulation;
  int request_cancel;
  int request_suspend;
  int request_queue_dispatch;
  int plain_skip_lf;
  int input_lookahead; /* One undecoded byte plus one, or zero when empty. */
  sl_readline_status_t last_readline_status;
  sl_idle_callback_t idle_callback;
  void *idle_userdata;
  sl_watch_t watches[SL_MAX_WATCHES];
  sl_watch_id_t next_watch_id;
  /* Next registry slot considered first when dispatching ready watches. */
  unsigned int watch_dispatch_cursor;
  /* Nonzero while one or more watch callbacks are using this handle. */
  unsigned int watch_callback_depth;
  sl_key_binding_t key_bindings[SL_MAX_KEY_BINDINGS];
  char error[SL_ERROR_LEN];
} sl_impl_t;

void sl_terminal_reap(sl_impl_t *impl);
void sl_terminal_cleanup(sl_impl_t *impl);
void sl_terminal_init_receiver(sl_t *self);
void sl_terminal_abandon(sl_t *self);
void sl_transcript_destroy(sl_t *self);
void sl_transcript_init_receiver(sl_t *self);
int sl_transcript_key(sl_t *self, int key, const char *bytes, size_t length);
int sl_transcript_paint(sl_t *self, int rows, int columns);
int sl_transcript_leave(sl_t *self);
int sl_output_replay_transcript(sl_t *self);

int sl_image_start(sl_t *, sl_image_paste_id_t *);
int sl_image_start_source(sl_t *, const sl_image_paste_source_t *,
                          sl_image_paste_id_t *);
int sl_image_prepare(sl_t *, sl_image_paste_wait_t *);
int sl_image_pump(sl_t *);
int sl_image_resume(sl_t *, sl_image_paste_id_t);
int sl_image_complete(sl_t *, sl_image_paste_id_t, const char *, const char *);
int sl_image_cancel(sl_t *, sl_image_paste_id_t);
int sl_image_pending(const sl_impl_t *);
void sl_image_changed(sl_t *, size_t, size_t, size_t);
void sl_image_invalidate(sl_t *, const char *);
void sl_image_destroy(sl_t *);
int sl_image_insert_result(sl_t *, size_t, const char *);
int sl_image_valid_path(const char *);

/* Internal editor/cache operations shared with the transport-independent queue
 * adapter. These are not application queue admission or consumption seams. */
int sl_queue_cached_edit_begin(sl_t *self, int index);
void sl_queue_cached_edit_restore(sl_t *self);
void sl_history_nav_reset(sl_impl_t *impl);
int sl_backend_create(sl_t *self, const sl_config_t *config);
void sl_backend_destroy(sl_t *self);
int sl_backend_callback_active(const sl_impl_t *impl);
int sl_backend_pump(sl_t *self);
int sl_backend_submit(sl_t *self, sl_prompt_queue_mode_t mode);
int sl_backend_edit_newest(sl_t *self);
int sl_backend_promote_newest(sl_t *self);
int sl_prompt_is_empty(const sl_impl_t *impl);
int sl_backend_withdrawing(const sl_impl_t *impl, int index);
int sl_backend_wait_edit(const sl_impl_t *impl);
int sl_backend_wait_keys(const sl_impl_t *impl);
int sl_backend_item_pending(const sl_impl_t *impl);
int sl_backend_reading_paste(const sl_impl_t *impl);
int sl_backend_has_keys(const sl_impl_t *impl);
int sl_backend_review_pending(const sl_impl_t *impl);
int sl_backend_push_key(sl_t *self, int key, const char *bytes, size_t len,
                        int binding_done, sl_review_target_t review);
int sl_backend_pop_key(sl_impl_t *impl, int *key, char *bytes, size_t *len,
                       int *binding_done, sl_review_target_t *review);
int sl_backend_action(sl_t *self, sl_prompt_id_t id,
                      sl_queue_operation_t operation);
int sl_backend_cancel_edit(sl_t *self);
int sl_backend_dismiss_review(sl_impl_t *impl);
void sl_backend_discard_keys(sl_impl_t *impl);
void sl_discard_review_input(sl_impl_t *impl);
void sl_backend_cancel_waiting(sl_impl_t *impl);
int sl_backend_unsupported(sl_t *self);
sl_queue_request_id_t sl_backend_required_recovery(const sl_impl_t *impl);
int64_t sl_queue_display_now(void);
int sl_prompt_simulation_options_valid(const sl_prompt_simulation_options_t *);
int sl_quoted_prompt_text_valid(const char *);
size_t sl_utf8_cluster_len_width(const char *, size_t, size_t, int *);
size_t sl_utf8_prev_cluster_len(const char *, size_t);
size_t sl_utf8_next_cluster_len(const char *, size_t, size_t);
size_t sl_utf8_clamp_cluster_boundary(const char *, size_t, size_t);
int64_t sl_queue_display_start(const sl_impl_t *impl);
int sl_queue_display_ready(const sl_impl_t *impl, int64_t started, int64_t now,
                           int64_t *deadline);
int sl_backend_notice(const sl_impl_t *impl, int64_t now, int64_t *deadline,
                      int *visible, char *text, size_t size);
const char *sl_backend_approval_notice(const sl_impl_t *impl);
int sl_queue_backend_request_impl(sl_t *, const sl_queue_request_t *,
                                  sl_queue_request_id_t *);
int sl_queue_backend_result_impl(sl_t *, const sl_queue_result_t *);
int sl_queue_backend_update_impl(sl_t *, const sl_queue_change_t *);
int sl_queue_backend_info_impl(const sl_t *, sl_queue_backend_info_t *);
int sl_queue_backend_entry_impl(const sl_t *, size_t, sl_queue_entry_t *);
int sl_queue_backend_pending_impl(const sl_t *, size_t,
                                  sl_queue_pending_info_t *);
int sl_queue_backend_recover_impl(sl_t *, sl_queue_request_id_t);

#endif
