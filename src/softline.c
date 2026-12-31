/* Expose the platform's kernel tab-expansion flags alongside POSIX termios. */
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "softline/transcript.h"
#include "softline_clipboard.h"
#include "softline_internal.h"
#include "softline_unicode.h"
#include "softline_unicode_word.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <time.h>

typedef struct sl_row {
  char *text;
  size_t len;
  size_t start;
  size_t end;
  int has_cursor;
  int base_col;
  int cols;
  size_t text_first, text_end;
  int leading_tab, trailing_tab;
} sl_row_t;

typedef struct sl_render {
  int width, columns;
  sl_row_t *rows;
  int cap;
  int count;
  int dialog;
  /* Full repaint applies only to this frame, including after dialog reflow. */
  int reset;
  int preset_cursor;
  int cursor_row;
  int cursor_col;
  int editor_first;
  int editor_offset;
  const char *input;
  size_t input_len, input_cursor, ghost_start, ghost_end;
  char *projected;
  int64_t queue_deadline;
  int queue_visible;
} sl_render_t;

enum { SL_BACKLOG_LINES = 1000, SL_BACKLOG_BYTES = 256 * 1024 };

struct sl_output_backlog {
  size_t head, used, lines;
  int dropping_line, truncated, initial_newlines, osc8;
  sl_surface_t *validator;
  char bytes[SL_BACKLOG_BYTES];
  char partial[SL_OSC8_MAX_BYTES];
};

typedef struct sl_rgb {
  unsigned char red;
  unsigned char green;
  unsigned char blue;
} sl_rgb_t;

typedef struct sl_theme_palette {
  sl_rgb_t elements[8];
  sl_rgb_t separator;
  sl_rgb_t prompt;
  sl_rgb_t secondary;
  int prompt_bold;
  sl_rgb_t input;
  int input_bold;
} sl_theme_palette_t;

static const sl_theme_palette_t sl_theme_palettes[] = {{{{0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0}},
                                                        {0, 0, 0},
                                                        {0, 0, 0},
                                                        {0, 0, 0},
                                                        0,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{56, 189, 248},
                                                         {34, 211, 238},
                                                         {167, 139, 250},
                                                         {244, 114, 182},
                                                         {251, 191, 36},
                                                         {52, 211, 153},
                                                         {251, 146, 60},
                                                         {248, 113, 113}},
                                                        {100, 116, 139},
                                                        {6, 182, 212},
                                                        {148, 163, 184},
                                                        1,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{139, 233, 253},
                                                         {241, 250, 140},
                                                         {189, 147, 249},
                                                         {255, 184, 108},
                                                         {80, 250, 123},
                                                         {255, 85, 85},
                                                         {255, 121, 198},
                                                         {195, 183, 201}},
                                                        {98, 114, 164},
                                                        {98, 114, 164},
                                                        {195, 183, 201},
                                                        0,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{250, 189, 47},
                                                         {184, 187, 38},
                                                         {131, 165, 152},
                                                         {211, 134, 155},
                                                         {254, 128, 25},
                                                         {142, 192, 124},
                                                         {251, 73, 52},
                                                         {213, 196, 161}},
                                                        {102, 92, 84},
                                                        {184, 187, 38},
                                                        {213, 196, 161},
                                                        1,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90},
                                                         {224, 184, 90}},
                                                        {88, 83, 74},
                                                        {168, 118, 40},
                                                        {169, 152, 101},
                                                        1,
                                                        {255, 224, 138},
                                                        0},
                                                       {{{51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51},
                                                         {51, 255, 51}},
                                                        {79, 91, 79},
                                                        {22, 122, 31},
                                                        {95, 158, 111},
                                                        1,
                                                        {51, 255, 51},
                                                        1},
                                                       {{{0, 229, 255},
                                                         {248, 248, 242},
                                                         {157, 78, 221},
                                                         {255, 42, 109},
                                                         {199, 125, 255},
                                                         {0, 255, 204},
                                                         {184, 169, 201},
                                                         {122, 107, 143}},
                                                        {78, 69, 99},
                                                        {78, 69, 99},
                                                        {184, 169, 201},
                                                        0,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{54, 249, 246},
                                                         {254, 222, 93},
                                                         {185, 103, 255},
                                                         {255, 139, 139},
                                                         {0, 240, 255},
                                                         {255, 0, 204},
                                                         {255, 126, 219},
                                                         {172, 164, 184}},
                                                        {72, 76, 105},
                                                        {255, 255, 255},
                                                        {172, 164, 184},
                                                        1,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{255, 126, 219},
                                                         {248, 248, 242},
                                                         {54, 249, 246},
                                                         {185, 103, 255},
                                                         {54, 249, 246},
                                                         {255, 126, 219},
                                                         {179, 169, 192},
                                                         {130, 120, 156}},
                                                        {95, 89, 117},
                                                        {255, 126, 219},
                                                        {179, 169, 192},
                                                        1,
                                                        {0, 0, 0},
                                                        0},
                                                       {{{0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0},
                                                         {0, 0, 0}},
                                                        {0, 0, 0},
                                                        {0, 0, 0},
                                                        {0, 0, 0},
                                                        0,
                                                        {0, 0, 0},
                                                        0}};

static size_t sl_utf8_decode(const char *buf, size_t len, size_t pos,
                             unsigned long *codepoint);
static int sl_render_clear_active(sl_t *self);
static int sl_render_apply(sl_t *self, const char *prompt);
static void sl_output_track_tail(sl_impl_t *impl, const char *bytes,
                                 size_t length);
static int sl_write_cursor_pos(int fd, int row, int col);
static int sl_wstr(int fd, const char *s);
static int sl_theme_color_style(sl_prompt_theme_t theme, sl_theme_color_t color,
                                int italic, char *style, size_t size);
static int sl_try_pin_scroll_region(sl_t *self);
static void sl_refresh_scroll_region(sl_t *self);
static int sl_enable_raw(sl_t *self);
static int sl_disable_raw(sl_t *self);
static void sl_output_discard_backlog(sl_impl_t *impl);
static int sl_output_write_validated(sl_t *self, const char *bytes,
                                     size_t length);
static int sl_print_above_backlog(sl_t *self, sl_stream_callback_t callback,
                                  void *userdata);

static sl_impl_t *sl_impl(sl_t *self) {
  if (!self || (self->impl && ((sl_impl_t *)self->impl)->image_callback_active))
    return NULL;
  return (sl_impl_t *)self->impl;
}

static const sl_impl_t *sl_impl_const(const sl_t *self) {
  if (!self)
    return NULL;
  return (const sl_impl_t *)self->impl;
}

static void sl_set_error(sl_t *self, const char *message) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return;
  if (!message)
    message = "";
  strncpy(impl->error, message, sizeof(impl->error) - 1);
  impl->error[sizeof(impl->error) - 1] = '\0';
}

static void sl_set_readline_status(sl_t *self, sl_readline_status_t status) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (impl)
    impl->last_readline_status = status;
}

static char *sl_strdup(const char *s) {
  size_t n;
  char *copy;
  if (!s)
    s = "";
  n = strlen(s) + 1;
  copy = (char *)malloc(n);
  if (copy)
    memcpy(copy, s, n);
  return copy;
}

static int sl_buf_set(sl_t *self, const char *s);
static int sl_completion_finish(sl_t *self);
static void sl_completion_prepare(sl_t *self);

/* A host can release the focused item with decisions still buffered.
 * Invalidate the displayed revision before detaching its input owner. */
static void sl_prompt_queue_release_approval(sl_prompt_queue_t *queue,
                                             sl_prompt_id_t id) {
  if (!id || id != queue->approval_id)
    return;
  sl_prompt_queue_approval_changed(queue);
  queue->approval_id = 0;
  queue->approval_focused = 0;
  queue->approval_preview_id = 0;
}

static void sl_prompt_queue_clear_raw(sl_prompt_queue_t *queue) {
  int i;
  if (!queue)
    return;
  sl_prompt_queue_release_approval(queue, queue->approval_id);
  for (i = 0; i < queue->len; i++)
    free(queue->items[i].text);
  queue->len = 0;
  queue->editing_index = 0;
}

static int sl_prompt_queue_reserve(sl_prompt_queue_t *queue, int entries) {
  sl_prompt_queue_entry_t *items;
  int cap;
  if (!queue)
    return -1;
  if (entries <= queue->cap)
    return 0;
  cap = queue->cap > 0 ? queue->cap : 8;
  while (cap < entries) {
    if (cap > INT_MAX / 2) {
      cap = entries;
      break;
    }
    cap *= 2;
  }
  items = (sl_prompt_queue_entry_t *)realloc(queue->items,
                                             (size_t)cap * sizeof(*items));
  if (!items)
    return -1;
  queue->items = items;
  queue->cap = cap;
  return 0;
}

int64_t sl_queue_display_now(void) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    return -1;
  return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* New arrivals do not wait behind an already drawn queue. Retain this choice
 * on the entry even if older entries disappear before its next frame. */
int64_t sl_queue_display_start(const sl_impl_t *impl) {
  return impl->prompt_queue.display_visible ? -1 : sl_queue_display_now();
}

/* Record the earliest hidden-row deadline in the frame being built. The
 * input wait uses this frame deadline, including a deadline that just expired,
 * so an otherwise idle editor always gets a render turn. */
int sl_queue_display_ready(const sl_impl_t *impl, int64_t started, int64_t now,
                           int64_t *deadline) {
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  int64_t due;
  if (!queue->display_delay_ms || started < 0 || now < 0 ||
      now - started >= queue->display_delay_ms)
    return 1;
  due = started + queue->display_delay_ms;
  if (!*deadline || due < *deadline)
    *deadline = due;
  return 0;
}

static int sl_prompt_queue_insert_raw(sl_impl_t *impl, int index,
                                      const char *text,
                                      sl_prompt_queue_mode_t mode, int held,
                                      sl_prompt_id_t id) {
  sl_prompt_queue_t *queue;
  char *copy;
  int i, entries;
  if (!impl || !text)
    return -1;
  queue = &impl->prompt_queue;
  if (index < 0 || index > queue->len)
    return -2;
  /* New entries must leave backing storage for allocation-free edit restore.
   * Requeueing the edit itself consumes that reserved slot instead. */
  entries = queue->len + (queue->editing.info.id && !id ? 1 : 0);
  if (entries >= queue->max_entries ||
      (!id && queue->serial == (sl_prompt_id_t)LONG_MAX))
    return 1;
  copy = sl_strdup(text);
  if (!copy)
    return -1;
  if (sl_prompt_queue_reserve(queue, entries + 1) != 0) {
    free(copy);
    return -1;
  }
  for (i = queue->len; i > index; i--)
    queue->items[i] = queue->items[i - 1];
  queue->items[index].text = copy;
  memset(&queue->items[index].info, 0, sizeof(queue->items[index].info));
  queue->items[index].info.id = id ? id : ++queue->serial;
  queue->items[index].info.mode = mode;
  queue->items[index].info.held = held && !queue->auto_approval;
  queue->items[index].info.policy.executable = 1;
  queue->items[index].info.stopped = queue->stopped;
  queue->items[index].history_recorded = 0;
  queue->items[index].display_started = sl_queue_display_start(impl);
  if (id) {
    queue->items[index].info = queue->editing.info;
    queue->items[index].info.mode = mode;
    queue->items[index].history_recorded = queue->editing.history_recorded;
    queue->items[index].display_started = queue->editing.display_started;
  }
  if (queue->editing.info.id && index < queue->editing_index)
    queue->editing_index++;
  queue->len++;
  return 0;
}

static int sl_prompt_queue_append_raw(sl_impl_t *impl, const char *text,
                                      sl_prompt_queue_mode_t mode) {
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  if (queue->editing.info.id && mode == SL_PROMPT_QUEUE_MODE_QUEUED)
    mode = queue->editing.info.mode;
  return sl_prompt_queue_insert_raw(impl, queue->len, text, mode,
                                    queue->editing.info.held,
                                    queue->editing.info.id);
}

static void sl_prompt_queue_finish_edit(sl_prompt_queue_t *queue) {
  free(queue->editing.text);
  memset(&queue->editing, 0, sizeof(queue->editing));
  queue->editing_index = 0;
}

/* The edited entry was appended only after its replacement was committed.
 * Restore its reserved position without allocation, keeping failure rollback
 * at the append slot. Queue positions are independent of arrival identities. */
static void sl_prompt_queue_restore_edit_order(sl_prompt_queue_t *queue) {
  sl_prompt_queue_entry_t entry = queue->items[queue->len - 1];
  int index = queue->editing_index;
  memmove(queue->items + index + 1, queue->items + index,
          (size_t)(queue->len - index - 1) * sizeof(*queue->items));
  queue->items[index] = entry;
}

void sl_prompt_queue_approval_changed(sl_prompt_queue_t *queue) {
  ++queue->approval_epoch;
  /* Inline review shares input with chat. A repaint is not evidence that
   * the operator has seen a replacement and typed a new decision. */
  if (queue->approval_focused && !queue->approval_review)
    queue->draining_inline = 1;
}

static void sl_invalidate_approval(sl_prompt_queue_t *queue,
                                   sl_prompt_id_t id) {
  if (queue->approval_preview_id == id)
    queue->approval_preview_id = 0;
  if (queue->approval_id == id || sl_prompt_queue_approval_head(queue) == id)
    sl_prompt_queue_approval_changed(queue);
}

static void sl_prompt_queue_finish_requeue(sl_prompt_queue_t *queue) {
  if (queue->editing.info.id)
    sl_prompt_queue_restore_edit_order(queue);
  if (queue->editing.info.held) {
    queue->approval_id = queue->editing.info.id;
    queue->approval_focused = 0;
    if (strcmp(queue->editing.text, queue->items[queue->editing_index].text))
      sl_invalidate_approval(queue, queue->approval_id);
  }
  sl_prompt_queue_finish_edit(queue);
}

static void sl_prompt_queue_schedule(sl_impl_t *impl);

/* Alt-E reserves its removed slot, so restoring the original cannot allocate.
 * In-progress edits are discarded on cancellation, EOF or read failure. */
void sl_queue_cached_edit_restore(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  queue->last_id = 0;
  if (!queue->editing.info.id)
    return;
  queue->items[queue->len++] = queue->editing;
  sl_prompt_queue_restore_edit_order(queue);
  memset(&queue->editing, 0, sizeof(queue->editing));
  queue->editing_index = 0;
  (void)sl_buf_set(self, "");
  sl_prompt_queue_schedule(impl);
}

static void sl_prompt_queue_restore_edit(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  /* EOF or terminal failure detaches presentation; it must not release a
   * backend hold. Deliberate cancellation sends ABORT explicitly below. */
  if (!impl->backend)
    sl_queue_cached_edit_restore(self);
}

static char *sl_prompt_queue_take_raw(sl_prompt_queue_t *queue, int index) {
  char *item;
  int i;
  if (!queue || index < 0 || index >= queue->len)
    return NULL;
  item = queue->items[index].text;
  for (i = index; i + 1 < queue->len; i++)
    queue->items[i] = queue->items[i + 1];
  if (queue->editing.info.id && index < queue->editing_index)
    queue->editing_index--;
  queue->len--;
  return item;
}

/* One eligibility rule serves automatic dispatch, inspection, promotion and
 * host takes. Explicit fresh admissions may pass the stopped backlog, but
 * cannot resume it. Independent queries do not disturb other entries. */
static int sl_prompt_queue_blocks(const sl_prompt_queue_t *queue,
                                  const sl_prompt_queue_entry_info_t *before,
                                  const sl_prompt_queue_entry_info_t *after) {
  if (before->policy.independent || before->stopped)
    return 0;
  /* Suggestions do not hold ordinary user input. Steering keeps seam priority
   * over ordinary turns, but cannot pass older managed commands or waive its
   * own execution hold. */
  if (!before->policy.enqueue &&
      (before->held || (after->mode == SL_PROMPT_QUEUE_MODE_STEER &&
                        before->mode == SL_PROMPT_QUEUE_MODE_QUEUED)))
    return 0;
  return queue->policy_callback || after->policy.enqueue ||
         before->policy.enqueue || !before->policy.executable;
}

static int
sl_prompt_queue_blocked_before(const sl_prompt_queue_t *queue,
                               const sl_prompt_queue_entry_info_t *info,
                               int index) {
  int i;
  if (info->policy.independent)
    return 0;
  for (i = 0; i < index; i++)
    if (sl_prompt_queue_blocks(queue, &queue->items[i].info, info))
      return 1;
  return 0;
}

static int
sl_prompt_queue_entry_eligible(const sl_prompt_queue_t *queue,
                               const sl_prompt_queue_entry_info_t *info,
                               int index) {
  if (queue->remote)
    return 0;
  if (info->held || !info->policy.executable || info->stopped)
    return 0;
  if (info->policy.independent)
    return 1;
  if (queue->editing.info.id && queue->editing.info.id != info->id &&
      index >= queue->editing_index &&
      sl_prompt_queue_blocks(queue, &queue->editing.info, info))
    return 0;
  return !sl_prompt_queue_blocked_before(queue, info, index);
}

static int sl_prompt_queue_eligible(const sl_prompt_queue_t *queue, int index) {
  return sl_prompt_queue_entry_eligible(queue, &queue->items[index].info,
                                        index);
}

static int
sl_prompt_queue_dispatches(const sl_prompt_queue_t *queue,
                           const sl_prompt_queue_entry_info_t *info) {
  return !queue->remote && !queue->host_controls_delivery &&
         (info->policy.enqueue ||
          (queue->delivery == SL_PROMPT_QUEUE_DELIVERY_AUTO &&
           info->mode == SL_PROMPT_QUEUE_MODE_QUEUED));
}

static int sl_prompt_queue_first_queued(const sl_prompt_queue_t *queue) {
  int i;
  if (!queue)
    return -1;
  for (i = 0; i < queue->len; i++) {
    if (sl_prompt_queue_dispatches(queue, &queue->items[i].info) &&
        sl_prompt_queue_eligible(queue, i))
      return i;
  }
  return -1;
}

static void sl_prompt_queue_schedule(sl_impl_t *impl) {
  impl->request_queue_dispatch =
      impl->active_readline &&
      sl_prompt_queue_first_queued(&impl->prompt_queue) >= 0;
}

/* Approval order follows arrival identity, including an entry temporarily
 * removed for editing. Requeueing or inserting cannot bypass that decision. */
sl_prompt_id_t sl_prompt_queue_approval_head(const sl_prompt_queue_t *queue) {
  sl_prompt_id_t id = queue->editing.info.held ? queue->editing.info.id : 0;
  int i;
  if (queue->remote) {
    for (i = 0; i < queue->len; ++i) {
      if (id && i >= queue->editing_index)
        return id;
      if (queue->items[i].info.held)
        return queue->items[i].info.id;
    }
    return id;
  }
  for (i = 0; i < queue->len; ++i)
    if (queue->items[i].info.held && (!id || queue->items[i].info.id < id))
      id = queue->items[i].info.id;
  return id;
}

static int
sl_prompt_queue_require_fifo(sl_t *self, const sl_impl_t *impl,
                             const sl_prompt_queue_entry_info_t *info) {
  if (info->held &&
      sl_prompt_queue_approval_head(&impl->prompt_queue) != info->id) {
    sl_set_error(self, "approval decisions must follow FIFO order");
    return SL_ERROR_INVALID;
  }
  return SL_OK;
}

/* An offered question stays visible when typing resumes. Eligibility to
 * acquire input is separate from the lifetime of that displayed entry. */
static int sl_prompt_held_index(const sl_impl_t *impl, sl_prompt_id_t id) {
  sl_prompt_id_t head;
  int i;
  if (!impl || !impl->prompt_queue.enabled || impl->prompt_queue.auto_approval)
    return -1;
  head = sl_prompt_queue_approval_head(&impl->prompt_queue);
  if (!head || (id && id != head))
    return -1;
  for (i = 0; i < impl->prompt_queue.len; i++)
    if (impl->prompt_queue.items[i].info.id == head)
      return sl_backend_withdrawing(impl, i) ? -1 : i;
  return -1;
}

static int sl_prompt_review_index(const sl_impl_t *impl, sl_prompt_id_t id) {
  if (!impl || !impl->active_readline || impl->prompt_queue.editing.info.id ||
      impl->history_search_active || impl->bracketed_paste)
    return -1;
  return sl_prompt_held_index(impl, id);
}

/* Alt-A visits the queue only after the last form. Zero means the next
 * view is not a queue approval, even if a watch later supplies one. */
static sl_prompt_id_t sl_next_review_approval(const sl_impl_t *impl) {
  int index;
  /* Alt-E owns queue input until its acquisition settles. Wrap among
   * forms instead of reopening a dialog that cannot receive decisions. */
  if (impl->approval_edit || (impl->forms && (!impl->form || impl->form->next)))
    return 0;
  index = sl_prompt_review_index(impl, 0);
  return index < 0 ? 0 : impl->prompt_queue.items[index].info.id;
}

/* Zero asks the FIFO lookup for its next candidate. It can never identify
 * the dialog that owns input, even if a watch just resolved its item. */
static sl_prompt_id_t sl_modal_review_id(const sl_prompt_queue_t *queue) {
  return queue->approval_review && queue->approval_focused ? queue->approval_id
                                                           : 0;
}

/* Offer inline approvals at an empty editing boundary. Explicit review can
 * keep a held item focused while the operator's draft is present. */
static int sl_prompt_approval_index(const sl_impl_t *impl, sl_prompt_id_t id) {
  if (impl && sl_backend_required_recovery(impl))
    return -1;
  if (impl && impl->len &&
      (!id || id != sl_modal_review_id(&impl->prompt_queue)))
    return -1;
  return sl_prompt_review_index(impl, id);
}

static int sl_queue_reviewing(const sl_impl_t *impl) {
  sl_prompt_id_t id = sl_modal_review_id(&impl->prompt_queue);
  return id && sl_prompt_review_index(impl, id) >= 0;
}

static sl_prompt_id_t sl_review_input_owner(const sl_impl_t *impl,
                                            int in_transcript) {
  if (in_transcript || impl->approval_edit)
    return 0;
  return sl_modal_review_id(&impl->prompt_queue);
}

/* A host callback can replace or release the modal's item during a read
 * or after polling. Buffered input still belongs to the original revision. */
static void sl_check_review_owner(sl_impl_t *impl, sl_prompt_id_t owner,
                                  unsigned long epoch) {
  if (owner && (epoch != impl->prompt_queue.approval_epoch ||
                owner != sl_modal_review_id(&impl->prompt_queue) ||
                sl_prompt_review_index(impl, owner) < 0))
    impl->draining_dialog = 1;
}

static int sl_review_target_changed(const sl_impl_t *impl, sl_prompt_id_t id,
                                    unsigned long epoch) {
  return id && (epoch != impl->prompt_queue.approval_epoch ||
                sl_prompt_review_index(impl, id) < 0);
}

static void sl_focus_approval(sl_prompt_queue_t *queue, int index, int modal) {
  /* Refocusing invalidates decisions, but Alt-E can edit the same revision
   * before or after focus. */
  ++queue->focus_epoch;
  queue->approval_id = queue->items[index].info.id;
  queue->approval_focused = 1;
  queue->approval_review = modal;
  queue->approval_reject = 0;
}

static char *sl_prompt_queue_deliver_raw(sl_prompt_queue_t *queue, int index) {
  sl_prompt_id_t id = queue->items[index].info.id;
  char *text;
  queue->last_mode = queue->items[index].info.mode;
  text = sl_prompt_queue_take_raw(queue, index);
  queue->last_id = text ? id : 0;
  return text;
}

static int sl_prompt_queue_enabled(const sl_impl_t *impl) {
  return impl && impl->prompt_queue.enabled;
}

/* The queued-turns preset uses the status busy signal as its turn lifecycle.
 * Keeping this policy here makes an owner-thread completion callback a single
 * state transition rather than an application-managed dequeue protocol. */
static void sl_prompt_queue_sync_queued_turns_delivery(sl_impl_t *impl) {
  if (!impl || impl->backend || !impl->prompt_queue.enabled ||
      impl->prompt_queue.profile != SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS)
    return;
  impl->prompt_queue.delivery =
      impl->statusline.busy || impl->prompt_queue.stopped ||
              impl->prompt_queue.host_controls_delivery
          ? SL_PROMPT_QUEUE_DELIVERY_MANUAL
          : SL_PROMPT_QUEUE_DELIVERY_AUTO;
  sl_prompt_queue_schedule(impl);
}

static void sl_prompt_queue_stop_queued_turns(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  int i;
  if (!impl || !impl->prompt_queue.enabled)
    return;
  if (impl->backend) {
    sl_queue_request_t request;
    memset(&request, 0, sizeof(request));
    request.operation = SL_QUEUE_STOP;
    (void)sl_queue_backend_request(self, &request, NULL);
    return;
  }
  if (impl->prompt_queue.profile != SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS &&
      !impl->prompt_queue.policy_callback &&
      !impl->prompt_queue.editing.info.policy.enqueue) {
    for (i = 0; i < impl->prompt_queue.len; i++)
      if (impl->prompt_queue.items[i].info.policy.enqueue)
        break;
    if (i == impl->prompt_queue.len)
      return;
  }
  impl->prompt_queue.stopped = 1;
  for (i = 0; i < impl->prompt_queue.len; ++i)
    impl->prompt_queue.items[i].info.stopped = 1;
  if (impl->prompt_queue.editing.info.id)
    impl->prompt_queue.editing.info.stopped = 1;
  if (impl->prompt_queue.profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS)
    impl->prompt_queue.delivery = SL_PROMPT_QUEUE_DELIVERY_MANUAL;
  impl->request_queue_dispatch = 0;
}

static void sl_prompt_queue_resume_backlog(sl_impl_t *impl) {
  int i;
  impl->prompt_queue.stopped = 0;
  for (i = 0; i < impl->prompt_queue.len; ++i)
    impl->prompt_queue.items[i].info.stopped = 0;
  impl->prompt_queue.editing.info.stopped = 0;
  sl_prompt_queue_sync_queued_turns_delivery(impl);
  sl_prompt_queue_schedule(impl);
}

static void sl_prompt_queue_resume_on_user_turn(sl_impl_t *impl,
                                                sl_prompt_source_t source) {
  if (!impl || !impl->prompt_queue.stopped ||
      (source != SL_PROMPT_SOURCE_DIRECT &&
       source != SL_PROMPT_SOURCE_PROMOTED))
    return;
  sl_prompt_queue_resume_backlog(impl);
}

static int sl_prompt_queue_require_enabled(sl_t *self, sl_impl_t *impl) {
  if (!impl || !impl->prompt_queue.enabled) {
    sl_set_error(self, "prompt queue is not enabled");
    return SL_ERROR_INVALID;
  }
  return SL_OK;
}

static int sl_prompt_queue_index_valid(size_t index, int length,
                                       int allow_end) {
  if (index > (size_t)INT_MAX)
    return 0;
  if (allow_end)
    return (int)index <= length;
  return (int)index < length;
}

static void sl_statusline_clear(sl_statusline_t *statusline) {
  size_t i;
  if (!statusline)
    return;
  for (i = 0; i < SL_STATUS_MAX_ELEMENTS; i++) {
    free(statusline->elements[i]);
    statusline->elements[i] = NULL;
  }
  statusline->count = 0;
  statusline->truncated = 0;
}

static int sl_statusline_text_valid(const char *text) {
  size_t len;
  size_t pos;
  if (!text)
    return 1;
  len = strlen(text);
  pos = 0;
  while (pos < len) {
    unsigned long codepoint;
    size_t n;
    n = sl_utf8_decode(text, len, pos, &codepoint);
    if (n == 0 || ((unsigned char)text[pos] >= 0x80 && n == 1) ||
        codepoint < 32 || codepoint == 127 ||
        (codepoint >= 0x80 && codepoint <= 0x9f))
      return 0;
    pos += n;
  }
  return 1;
}

int sl_image_valid_path(const char *path) {
  return sl_statusline_text_valid(path);
}

int sl_quoted_prompt_text_valid(const char *text) {
  size_t len;
  size_t pos;
  if (!text)
    return 0;
  len = strlen(text);
  for (pos = 0; pos < len;) {
    unsigned long codepoint;
    size_t n = sl_utf8_decode(text, len, pos, &codepoint);
    if (n == 0 || ((unsigned char)text[pos] >= 0x80 && n == 1) ||
        (codepoint < 32 && codepoint != '\n' && codepoint != '\t') ||
        codepoint == 127 || (codepoint >= 0x80 && codepoint <= 0x9f))
      return 0;
    pos += n;
  }
  return 1;
}

static const sl_theme_palette_t *sl_theme_palette(sl_prompt_theme_t theme) {
  if (theme < SL_PROMPT_THEME_PLAIN || theme > SL_PROMPT_THEME_DEFAULT)
    return NULL;
  return &sl_theme_palettes[(int)theme];
}

static int sl_rgb_style(char *buf, size_t cap, sl_rgb_t rgb, int bold) {
  int n;
  n = snprintf(buf, cap, bold ? "\033[1;38;2;%u;%u;%um" : "\033[38;2;%u;%u;%um",
               (unsigned int)rgb.red, (unsigned int)rgb.green,
               (unsigned int)rgb.blue);
  return n > 0 && n < (int)cap ? 0 : -1;
}

static int sl_write_all(int fd, const char *buf, size_t len) {
  while (len > 0) {
    ssize_t n;
    n = write(fd, buf, len);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (n == 0)
      return -1;
    buf += n;
    len -= (size_t)n;
  }
  return 0;
}

static int sl_wstr(int fd, const char *s) {
  if (!s)
    return 0;
  return sl_write_all(fd, s, strlen(s));
}

static int sl_wchar(int fd, char c) { return sl_write_all(fd, &c, 1); }

/* Use the line discipline's CR expansion when available. Redirected output
 * stays LF-delimited. */
static const char *sl_output_line_break(int fd) {
  struct termios termios_state;
  if (!isatty(fd) ||
      (tcgetattr(fd, &termios_state) == 0 && (termios_state.c_oflag & OPOST) &&
       (termios_state.c_oflag & ONLCR)))
    return "\n";
  return "\r\n";
}

static int sl_write_line_break(sl_impl_t *impl) {
  return impl ? sl_wstr(impl->output_fd, sl_output_line_break(impl->output_fd))
              : -1;
}

static int sl_write_cursor_up(int fd, int rows) {
  char seq[32];
  int n;
  if (rows <= 0)
    return 0;
  n = snprintf(seq, sizeof(seq), "\033[%dA", rows);
  if (n <= 0 || n >= (int)sizeof(seq))
    return -1;
  return sl_write_all(fd, seq, (size_t)n);
}

static int sl_write_cursor_down(int fd, int rows) {
  char seq[32];
  int n;
  if (rows <= 0)
    return 0;
  n = snprintf(seq, sizeof(seq), "\033[%dB", rows);
  if (n <= 0 || n >= (int)sizeof(seq))
    return -1;
  return sl_write_all(fd, seq, (size_t)n);
}

static int sl_write_cursor_forward(int fd, int cols) {
  char seq[32];
  int n;
  if (cols <= 0)
    return 0;
  n = snprintf(seq, sizeof(seq), "\033[%dC", cols);
  if (n <= 0 || n >= (int)sizeof(seq))
    return -1;
  return sl_write_all(fd, seq, (size_t)n);
}

static int sl_write_cursor_pos(int fd, int row, int col) {
  char seq[48];
  int n;
  if (row < 0)
    row = 0;
  if (col < 0)
    col = 0;
  n = snprintf(seq, sizeof(seq), "\033[%d;%dH", row + 1, col + 1);
  if (n <= 0 || n >= (int)sizeof(seq))
    return -1;
  return sl_write_all(fd, seq, (size_t)n);
}

/* A frame uses one geometry snapshot. Position native prompt cells from the
 * physical bottom even if the terminal resizes before its PTY hint arrives. */
static int sl_write_frame_cursor(sl_impl_t *impl, int height, int row,
                                 int col) {
  char seq[64];
  int count, below;
  if (!sl_surface_is_native(impl->output_surface))
    return sl_write_cursor_pos(impl->output_fd, row, col);
  sl_surface_native_release_cursor(impl->output_surface);
  below = height - 1 - row;
  count = snprintf(seq, sizeof(seq), "\033[65535;%dH", col + 1);
  if (below > 0)
    count +=
        snprintf(seq + count, sizeof(seq) - (size_t)count, "\033[%dA", below);
  return count > 0 && count < (int)sizeof(seq)
             ? sl_write_all(impl->output_fd, seq, (size_t)count)
             : -1;
}

static int sl_set_scroll_region(int fd, int top, int bottom) {
  char seq[48];
  int n;
  if (top < 0)
    top = 0;
  if (bottom < top)
    bottom = top;
  n = snprintf(seq, sizeof(seq), "\033[%d;%dr", top + 1, bottom + 1);
  if (n <= 0 || n >= (int)sizeof(seq))
    return -1;
  return sl_write_all(fd, seq, (size_t)n);
}

static int sl_reset_scroll_region(int fd) { return sl_wstr(fd, "\033[r"); }

/* Start on a known blank row without erasing existing terminal contents. */
static int sl_terminal_anchor_bottom(sl_impl_t *impl, int rows) {
  int fd = impl->output_fd;
  if (sl_reset_scroll_region(fd) != 0 || sl_wstr(fd, "\033[65535;1H") != 0)
    return -1;
  while (rows-- > 0) {
    if (sl_wstr(fd, "\033D") != 0)
      return -1;
  }
  return 0;
}

static void sl_release_auto_scroll_region(sl_impl_t *impl) {
  if (!impl || !impl->auto_scroll_pinned)
    return;
  (void)sl_reset_scroll_region(impl->output_fd);
  impl->auto_scroll_pinned = 0;
}

static int sl_scroll_region_up(sl_impl_t *impl, int top, int bottom, int rows) {
  int i;
  int fd;
  if (!impl)
    return -1;
  fd = impl->output_fd;
  if (rows <= 0 || bottom < top)
    return 0;
  if (sl_set_scroll_region(fd, top, bottom) != 0 ||
      sl_write_cursor_pos(fd, bottom, 0) != 0)
    return -1;
  for (i = 0; i < rows; i++) {
    if (sl_write_line_break(impl) != 0) {
      (void)sl_reset_scroll_region(fd);
      return -1;
    }
  }
  return sl_reset_scroll_region(fd);
}

static int sl_enable_bracketed_paste(sl_impl_t *impl) {
  return sl_wstr(impl->output_fd, "\033[?2004h");
}

static void sl_disable_bracketed_paste(sl_impl_t *impl) {
  (void)sl_wstr(impl->output_fd, "\033[?2004l");
}

static int sl_hide_cursor(sl_impl_t *impl) {
  if (!impl || impl->cursor_hidden)
    return impl ? 0 : -1;
  if (sl_wstr(impl->output_fd, "\033[?25l") != 0)
    return -1;
  impl->cursor_hidden = 1;
  return 0;
}

static int sl_show_cursor(sl_impl_t *impl) {
  if (!impl || !impl->cursor_hidden)
    return impl ? 0 : -1;
  if (sl_wstr(impl->output_fd, "\033[?25h") != 0)
    return -1;
  impl->cursor_hidden = 0;
  return 0;
}

static int sl_terminal_columns(sl_impl_t *impl) {
  struct winsize ws;
  if (ioctl(impl->output_fd, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
    return (int)ws.ws_col;
  return 80;
}

static int sl_terminal_rows(sl_impl_t *impl) {
  struct winsize ws;
  if (ioctl(impl->output_fd, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0)
    return (int)ws.ws_row;
  return 24;
}

static int sl_wrap_width(sl_impl_t *impl, int columns) {
  if (sl_surface_is_native(impl->output_surface) ||
      (impl->output_stream_active && isatty(impl->input_fd) &&
       isatty(impl->output_fd)))
    return columns;
  if (impl->screen_width == 0 ||
      (impl->screen_width > columns && impl->live_scroll_region &&
       isatty(impl->input_fd) && isatty(impl->output_fd)))
    return columns;
  return impl->screen_width;
}

static int sl_terminal_width(sl_impl_t *impl) {
  return sl_wrap_width(impl, sl_terminal_columns(impl));
}

static int sl_terminal_height(sl_impl_t *impl) {
  return sl_terminal_rows(impl);
}

static int sl_prompt_uses_absolute_rows(sl_impl_t *impl) {
  return impl && (impl->auto_scroll_pinned ||
                  sl_surface_is_native(impl->output_surface) ||
                  impl->output_stream_active);
}

/* Erase with the default background so blank cells do not acquire a full-width
 * extent that the terminal can reflow into extra rows on a later shrink. */
static int sl_clear_prompt_tail(sl_impl_t *impl) {
  return sl_wstr(impl->output_fd, "\033[0m\033[0K");
}

/* Callers position the cursor at column zero before clearing a whole row. */
static int sl_clear_prompt_row(sl_impl_t *impl) {
  return sl_clear_prompt_tail(impl);
}

static int sl_terminal_bottom(sl_impl_t *impl) {
  return sl_terminal_height(impl) - 1;
}

static int sl_prompt_top(sl_impl_t *impl, int prompt_rows) {
  int top, below;
  int height;
  height = sl_terminal_height(impl);
  if (prompt_rows < 1)
    prompt_rows = 1;
  if (prompt_rows > height)
    prompt_rows = height;
  top = sl_terminal_bottom(impl) - prompt_rows + 1;
  if (!impl->active_prompt && sl_surface_is_native(impl->output_surface) &&
      impl->rendered_rows > 0) {
    /* A retained, inactive frame follows native reflow. An active editor
     * stays at the current terminal bottom, including after height growth. */
    below =
        impl->rendered_height - impl->rendered_top_row - impl->rendered_rows;
    if (below > 0)
      top -= below;
    if (top < 2)
      top = 2;
  }
  if (top < 0)
    top = 0;
  return top;
}

static int sl_output_prompt_rows(sl_impl_t *impl) {
  int rows;
  int height;
  rows = impl->native_prompt_rows > 0 ? impl->native_prompt_rows : 1;
  height = sl_terminal_height(impl);
  /* DECSTBM requires at least two output rows. */
  if (height > 2 && rows > height - 2)
    rows = height - 2;
  return rows;
}

static int sl_native_resize_pending(sl_impl_t *impl) {
  return sl_surface_native_resize_pending(impl->output_surface);
}

static int sl_output_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0)
    return -1;
  return flags;
}

static int sl_handoff_geometry_matches(const sl_impl_t *impl, int rows,
                                       int width) {
  return impl->terminal_recovery_rows == rows &&
         impl->terminal_recovery_width == width &&
         impl->terminal_recovery_row < rows &&
         impl->terminal_recovery_col >= 0 &&
         impl->terminal_recovery_col <= width;
}

static int sl_clear_handoff_frame(sl_impl_t *impl, int rows) {
  int i;
  for (i = 0; i < impl->terminal_recovery_frame_count; i++) {
    int row = impl->terminal_recovery_frame_top + i;
    if (row >= 0 && row < rows &&
        (sl_write_cursor_pos(impl->output_fd, row, 0) != 0 ||
         sl_clear_prompt_row(impl) != 0))
      return -1;
  }
  impl->terminal_recovery_frame_count = 0;
  return 0;
}

static int sl_output_surface_reconcile(sl_t *self, int prompt_top) {
  sl_impl_t *impl = sl_impl(self);
  int width;
  if (!impl || !isatty(impl->input_fd) || !isatty(impl->output_fd))
    return 0;
  width = sl_terminal_columns(impl);
  /* No editor frame exists yet, so reserve no prompt rows. */
  if (!impl->active_prompt && impl->rendered_rows == 0)
    prompt_top = sl_terminal_rows(impl);
  if (sl_terminal_rows(impl) < 3 || prompt_top < 2 ||
      prompt_top > sl_terminal_rows(impl) ||
      (prompt_top == sl_terminal_rows(impl) &&
       (impl->active_prompt || impl->rendered_rows > 0))) {
    sl_set_error(self, "native output needs two scroll rows above the prompt");
    return -1;
  }
  if (!impl->output_surface) {
    int rows = sl_terminal_rows(impl);
    int row = rows - 1, col = 0, flags = -1;
    int history = impl->native_history_rows;
    int recovering = impl->terminal_recovery_pending;
    int saved_endpoint = impl->terminal_recovery_display;
    int was_raw = impl->raw_active;
    if (sl_enable_raw(self) != 0)
      return -1;
    if (recovering) {
      flags = sl_output_nonblocking(impl->output_fd);
      /* Cancel any incomplete control left by a short write. */
      if (flags < 0 || sl_wstr(impl->output_fd, "\030") != 0)
        goto restore_startup;
    }
    if (saved_endpoint) {
      if (!sl_handoff_geometry_matches(impl, rows, width) ||
          (impl->terminal_recovery_frame_count &&
           (impl->terminal_recovery_frame_height != rows ||
            impl->terminal_recovery_frame_width != width)))
        goto restore_startup;
      row = impl->terminal_recovery_row;
      col = impl->terminal_recovery_col;
      if (row < 0) {
        /* The old producer row is in terminal-owned history. Use the same
         * continuation boundary as a live write to a clipped endpoint. */
        row = impl->terminal_recovery_line_open ? 0 : prompt_top - 1;
        col = 0;
      }
      if (sl_reset_scroll_region(impl->output_fd) != 0 ||
          sl_clear_handoff_frame(impl, rows) != 0 ||
          sl_write_cursor_pos(impl->output_fd, row,
                              col == width ? width - 1 : col) != 0)
        goto restore_startup;
    } else if (impl->native_cursor_valid &&
               impl->native_cursor_height == rows &&
               impl->native_cursor_width == width) {
      row = impl->native_cursor_row;
    } else {
      if (sl_terminal_anchor_bottom(impl, 1) != 0)
        goto restore_startup;
      history = 1;
      impl->output_trailing_newlines = 1;
    }
    if (recovering && sl_wstr(impl->output_fd, "\033[?25h") != 0)
      goto restore_startup;
    impl->output_surface = sl_surface_create_native(
        impl->output_fd, width, prompt_top, row, col, history);
    sl_surface_set_osc8(impl->output_surface, impl->osc8.enabled);
    if (saved_endpoint)
      sl_surface_native_recover_line(impl->output_surface,
                                     impl->terminal_recovery_line_open);
  restore_startup:
    if (flags >= 0 && fcntl(impl->output_fd, F_SETFL, flags) != 0) {
      sl_surface_discard(impl->output_surface);
      impl->output_surface = NULL;
    }
    if (impl->output_surface && recovering) {
      impl->terminal_recovery_pending = 0;
      impl->terminal_recovery_display = 0;
      impl->terminal_recovery_rows = 0;
      impl->cursor_hidden = 0;
    }
    if (!impl->output_surface && !was_raw)
      sl_disable_raw(self);
    return impl->output_surface ? 0 : -1;
  }
  /* Changing the scroll region homes the cursor. Restore the editor cursor
   * on the next paint even if all of its cells are unchanged. */
  if (!sl_surface_matches(impl->output_surface, width, prompt_top))
    impl->rendered_cursor_valid = 0;
  return sl_surface_resize(impl->output_surface, width, prompt_top);
}

static tcflag_t sl_native_output_flags(tcflag_t flags) {
  /* The kernel counts ANSI bytes rather than terminal cursor movements.
   * Leave tabs to the terminal while retaining OPOST/ONLCR and other flags. */
#if defined(OXTABS)
  flags &= ~OXTABS;
#elif defined(TABDLY) && defined(TAB3)
  if ((flags & TABDLY) == TAB3)
    flags &= ~TABDLY;
#endif
  return flags;
}

static int sl_paste_in_progress(const sl_impl_t *impl) {
  return impl->paste_begin_prefix || impl->form_paste ||
         impl->bracketed_paste || sl_backend_reading_paste(impl);
}

/* Keep eligible work scheduled while a paste finishes, including when
 * the next prompt starts in the middle of a delimiter. */
static int sl_prompt_queue_dispatch_index(const sl_impl_t *impl) {
  if (impl->prompt_queue.editing.info.id || sl_paste_in_progress(impl))
    return -1;
  return sl_prompt_queue_first_queued(&impl->prompt_queue);
}

/* Ending a chat draft does not end a focused form's edit. An unfinished
 * opener blocks focus changes, and closing the form drains its input. */
static void sl_finish_chat_paste(sl_impl_t *impl) {
  if (impl->bracketed_paste || (impl->paste_begin_prefix && !impl->form)) {
    impl->bracketed_paste = 0;
    impl->form_paste = SL_FORM_PASTE_DISCARD;
  }
}

static int sl_enable_raw(sl_t *self) {
  sl_impl_t *impl;
  struct termios raw, output;
  int preserve_input;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  if (impl->raw_active)
    return 0;
  if (!isatty(impl->input_fd)) {
    sl_set_error(self, "input file descriptor is not a terminal");
    errno = ENOTTY;
    return -1;
  }
  if (tcgetattr(impl->input_fd, &impl->original_termios) != 0) {
    sl_set_error(self, "failed to read terminal attributes");
    return -1;
  }
  raw = impl->original_termios;
  raw.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL |
                   IXON | INPCK);
  /* Preserve output processing: native renderer newlines rely on ONLCR. */
  raw.c_oflag = sl_native_output_flags(raw.c_oflag);
  raw.c_cflag &= ~(CSIZE | PARENB);
  raw.c_cflag |= CS8;
  raw.c_lflag &= ~(ECHO | ECHONL | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1;
  impl->raw_guard =
      sl_tty_guard_begin(impl->input_fd, impl->output_fd, impl->terminal_guard);
  if (!impl->raw_guard) {
    sl_set_error(self, "failed to protect terminal raw mode");
    return -1;
  }
  impl->raw_active = 1;
  /* A paste or focus request can outlive a read. The current view must
   * finish its buffered input before focus changes. */
  preserve_input = impl->terminal_active || impl->terminal_recovery_pending ||
                   impl->form_focus_pending || sl_paste_in_progress(impl);
  if (sl_tty_setattr(impl->input_fd, preserve_input ? TCSANOW : TCSAFLUSH,
                     &raw) != 0) {
    sl_disable_raw(self);
    sl_set_error(self, "failed to enable terminal raw mode");
    return -1;
  }
  /* stdin and stdout often share a TTY through different descriptors. Query
   * after setting input raw mode, so that shared TTY needs no second change.
   * A separate output TTY only lends us its output flags, not its input mode.
   */
  if (isatty(impl->output_fd)) {
    if (tcgetattr(impl->output_fd, &output) != 0) {
      sl_set_error(self, "failed to read output terminal attributes");
      sl_disable_raw(self);
      return -1;
    }
    if (output.c_oflag != sl_native_output_flags(output.c_oflag)) {
      output.c_oflag = sl_native_output_flags(output.c_oflag);
      if (sl_tty_setattr(impl->output_fd, TCSANOW, &output) != 0) {
        sl_set_error(self, "failed to disable output kernel tab expansion");
        sl_disable_raw(self);
        return -1;
      }
    }
  }
  return 0;
}

static int sl_disable_raw(sl_t *self) {
  sl_impl_t *impl;
  int result;
  impl = sl_impl(self);
  if (!impl || !impl->raw_active)
    return 0;
  sl_output_discard_backlog(impl);
  result = sl_tty_guard_end(impl->raw_guard, 1, !impl->terminal_guard);
  if (result)
    sl_set_error(self, "failed to restore terminal attributes");
  impl->raw_guard = NULL;
  impl->raw_active = 0;
  (void)sl_transcript_leave(self);
  return result;
}

static int sl_buf_reserve(sl_t *self, size_t need) {
  sl_impl_t *impl;
  size_t cap;
  char *next;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  if (need > impl->line_max_len + 1) {
    sl_set_error(self, "line exceeds configured maximum length");
    return -1;
  }
  if (need <= impl->cap)
    return 0;
  cap = impl->cap ? impl->cap : SL_BUF_INITIAL;
  while (cap < need) {
    if (cap > ((size_t)-1) / 2) {
      sl_set_error(self, "line buffer is too large");
      return -1;
    }
    cap *= 2;
  }
  next = (char *)realloc(impl->buf, cap);
  if (!next) {
    sl_set_error(self, "out of memory while growing line buffer");
    return -1;
  }
  impl->buf = next;
  impl->cap = cap;
  return 0;
}

/* A typed separator is still part of the phrase when a cached candidate
 * matches through it and has a suffix left to offer. */
static int sl_completion_space_continues(const sl_impl_t *impl, size_t at,
                                         unsigned char space) {
  const sl_completion_state_t *state = &impl->completion;
  const sl_completion_list_t *list;
  size_t prefix, i;
  if (!state->active || state->failed || at <= state->start || at > state->end)
    return 0;
  list = sl_completion_list_for(state, impl->buf, at);
  prefix = at - state->start;
  for (i = 0; i < list->count; ++i) {
    const sl_completion_item_t *item = &list->items[i];
    if (item->length > prefix + 1 && item->text[prefix] == (char)space &&
        !memcmp(item->text, impl->buf + state->start, prefix))
      return 1;
  }
  return 0;
}

static void sl_completion_changed(sl_impl_t *impl, size_t at, size_t removed,
                                  size_t inserted, int undo) {
  sl_completion_state_t *state = &impl->completion;
  size_t i;
  int same_trigger;
  if (!state->active || state->finishing || state->cycle.updating)
    return;
  state->committed = 0;
  same_trigger = undo && at == state->start && inserted && at < impl->len &&
                 impl->buf[at] == state->provider.trigger;
  if ((!same_trigger && at <= state->start) || at > state->end ||
      (!same_trigger && removed > state->end - at)) {
    sl_completion_reset(state);
    return;
  }
  if (same_trigger && removed > state->end - at) {
    const sl_completion_list_t *list =
        sl_completion_list_for(state, impl->buf, impl->cursor);
    /* A phrase cycle can restore suffix bytes beyond its last, shorter
     * candidate. The undo envelope is not the restored token boundary.
     * Reuse complete cached phrases just as Tab reuses existing suffixes. */
    state->end = impl->cursor > state->start ? impl->cursor : state->start;
    while (state->end < impl->len &&
           !sl_completion_space((unsigned char)impl->buf[state->end]))
      ++state->end;
    for (i = 0; i < list->count; ++i) {
      const sl_completion_item_t *item = &list->items[i];
      if (item->length <= impl->len - state->start &&
          item->length > state->end - state->start &&
          !memcmp(item->text, impl->buf + state->start, item->length))
        state->end = state->start + item->length;
    }
    return;
  }
  state->end = state->end - removed + inserted;
  /* Ordinary insertion/yank ends the phrase only at a separator that cannot
   * continue a suggestion. Accepted phrases and undo keep existing spaces. */
  if (!undo)
    for (i = at; i < at + inserted; ++i)
      if (sl_completion_space((unsigned char)impl->buf[i]) &&
          !sl_completion_space_continues(impl, i,
                                         (unsigned char)impl->buf[i])) {
        if (i < state->end)
          state->end = i;
        break;
      }
}

static int sl_buf_replace(sl_t *self, size_t at, size_t removed,
                          const char *text, size_t inserted) {
  sl_impl_t *impl = sl_impl(self);
  size_t len;
  if (!impl || at > impl->len || removed > impl->len - at ||
      inserted > impl->line_max_len - (impl->len - removed)) {
    sl_set_error(self, "edit exceeds the line limit");
    return -1;
  }
  if (!removed && !inserted)
    return 0;
  if (!impl->completion.cycle.updating) {
    sl_completion_cycle_clear(&impl->completion.cycle);
    impl->completion.committed = 0;
  }
  if (removed == inserted && !memcmp(impl->buf + at, text, inserted))
    return 0;
  len = impl->len - removed + inserted;
  if (sl_buf_reserve(self, len + 1) != 0)
    return -1;
  if (!impl->history_search_active &&
      sl_edit_record(&impl->edit, at, impl->buf + at, removed, inserted,
                     impl->cursor) != 0) {
    sl_set_error(self, "out of memory while recording draft undo");
    return -1;
  }
  memmove(impl->buf + at + inserted, impl->buf + at + removed,
          impl->len - at - removed);
  if (inserted)
    memmove(impl->buf + at, text, inserted);
  impl->len = len;
  impl->buf[len] = '\0';
  ++impl->draft_revision;
  impl->image_literal = 0;
  sl_image_changed(self, at, removed, inserted);
  sl_completion_changed(impl, at, removed, inserted, 0);
  impl->edit.changed = 1;
  impl->preferred_column_valid = 0;
  return 0;
}

static int sl_buf_set(sl_t *self, const char *s) {
  sl_impl_t *impl;
  size_t n;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  sl_image_invalidate(self, "image upload cancelled: draft replaced");
  impl->image_literal = 0;
  n = s ? strlen(s) : 0;
  if (sl_buf_reserve(self, n + 1) != 0)
    return -1;
  /* A recalled/queued draft is a new editing context, not an undoable
   * mutation of the previous entry's identity. Public set_buffer is journaled.
   */
  sl_completion_reset(&impl->completion);
  if (!impl->history_search_active)
    sl_edit_clear_undo(&impl->edit);
  if (n > 0)
    memcpy(impl->buf, s, n);
  if (n || impl->len)
    ++impl->draft_revision;
  impl->buf[n] = '\0';
  impl->len = n;
  impl->cursor = n;
  impl->edit.changed = 1;
  impl->preferred_column_valid = 0;
  return 0;
}

int sl_image_insert_result(sl_t *self, size_t anchor, const char *path) {
  sl_impl_t *impl = sl_impl(self);
  size_t cursor, length = strlen(path);
  if (!impl || anchor > impl->len || length > impl->line_max_len - impl->len)
    return SL_ERROR_INVALID;
  cursor = impl->cursor;
  sl_edit_end(&impl->edit);
  impl->edit.last_command = SL_EDIT_OTHER;
  sl_edit_begin(&impl->edit, SL_EDIT_OTHER);
  sl_completion_reset(&impl->completion);
  if (sl_buf_replace(self, anchor, 0, path, length) != 0) {
    sl_edit_end(&impl->edit);
    return SL_ERROR;
  }
  impl->cursor = cursor >= anchor ? cursor + length : cursor;
  impl->image_literal = 1;
  sl_edit_end(&impl->edit);
  return SL_OK;
}

static int sl_buf_insert(sl_t *self, size_t at, const char *s, size_t n) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !s)
    return -1;
  if (at > impl->len)
    at = impl->len;
  return sl_buf_replace(self, at, 0, s, n);
}

static int sl_buf_delete(sl_t *self, size_t at, size_t n) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || at >= impl->len || n == 0)
    return 0;
  if (n > impl->len - at)
    n = impl->len - at;
  return sl_buf_replace(self, at, n, NULL, 0);
}

static int sl_buf_insert_cstr(sl_t *self, const char *text) {
  sl_impl_t *impl = sl_impl(self);
  size_t n, end;
  char *copy = NULL;
  int result;
  if (!impl || !text)
    return SL_ERROR_INVALID;
  n = strlen(text);
  if (!n)
    return SL_OK;
  /* A suffix borrowed from buffer() can be invalidated by growth or the
   * move that makes room for the inserted bytes. */
  if ((uintptr_t)text >= (uintptr_t)impl->buf &&
      (uintptr_t)text - (uintptr_t)impl->buf < impl->len) {
    copy = sl_strdup(text);
    if (!copy) {
      sl_set_error(self, "out of memory while copying draft text");
      return SL_ERROR_NOMEM;
    }
    text = copy;
  }
  result = sl_buf_insert(self, impl->cursor, text, n);
  free(copy);
  if (result != 0)
    return SL_ERROR;
  end = impl->cursor + n;
  impl->cursor = sl_utf8_clamp_cluster_boundary(impl->buf, impl->len, end);
  if (impl->cursor < end)
    impl->cursor +=
        sl_utf8_next_cluster_len(impl->buf, impl->len, impl->cursor);
  if (impl->completion.active && impl->cursor > impl->completion.end)
    return sl_completion_finish(self);
  return SL_OK;
}

static int sl_buf_set_public(sl_t *self, const char *text) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || !text)
    return SL_ERROR_INVALID;
  if (strlen(text) > impl->line_max_len) {
    sl_set_error(self, "edit exceeds the line limit");
    return SL_ERROR;
  }
  sl_image_invalidate(self, "image upload cancelled: draft replaced");
  impl->image_literal = 0;
  if (sl_buf_replace(self, 0, impl->len, text, strlen(text)) != 0)
    return SL_ERROR;
  /* Replacing the draft is a new context even when the bytes are identical. */
  sl_completion_reset(&impl->completion);
  if (impl->cursor != impl->len) {
    if (impl->edit.open && (impl->edit.command == SL_EDIT_INSERT ||
                            impl->edit.command == SL_EDIT_PASTE))
      impl->edit.group++;
    impl->edit.changed = 1;
    impl->edit.last_command = SL_EDIT_OTHER;
  }
  impl->cursor = impl->len;
  impl->preferred_column_valid = 0;
  impl->edit.yank_valid = 0;
  return SL_OK;
}

static int sl_completion_finish(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_state_t *state = &impl->completion;
  if (state->active && state->provider.strip_trigger &&
      sl_completion_exact(state, impl->buf, impl->len)) {
    size_t cursor = impl->cursor;
    int simulating = impl->prompt_simulation.text &&
                     impl->prompt_simulation.revision == impl->draft_revision &&
                     cursor == impl->len;
    /* A pasted separator can finish completion before the rest of the paste.
     * Keep the trigger removal in the paste's undo group. */
    if (!impl->edit.open || impl->edit.command != SL_EDIT_PASTE)
      sl_edit_begin(&impl->edit, SL_EDIT_OTHER);
    state->finishing = 1;
    if (sl_buf_replace(self, state->start, 1, NULL, 0) != 0) {
      state->finishing = 0;
      return SL_ERROR;
    }
    state->finishing = 0;
    impl->cursor = cursor > state->start ? cursor - 1 : cursor;
    /* Treat trigger stripping as part of typing. An earlier draft edit must
     * still cancel the simulation, even if completion also changes the draft.
     */
    if (simulating)
      impl->prompt_simulation.revision = impl->draft_revision;
    impl->preferred_column_valid = 0;
    impl->edit.yank_valid = 0;
  }
  sl_completion_reset(state);
  return SL_OK;
}

typedef struct sl_completion_sink {
  sl_completion_state_t *state;
  sl_completion_list_t *list;
  const char *prefix;
  size_t length;
  int failed;
} sl_completion_sink_t;

static int sl_completion_emit(const char *text, void *context) {
  sl_completion_sink_t *sink = context;
  sl_completion_state_t *state = sink->state;
  int status;
  if (sink->failed)
    return sink->failed;
  if (!text || !*text || text[0] != state->provider.trigger ||
      strlen(text) > state->limit || !sl_quoted_prompt_text_valid(text) ||
      (sink->prefix && (strlen(text) <= sink->length ||
                        memcmp(text, sink->prefix, sink->length))))
    status = SL_ERROR_INVALID;
  else
    status = sl_completion_add(sink->list, text);
  if (status != SL_OK)
    sink->failed = status;
  return status;
}

/* Resolve only from the input owner, never from a redraw or feed. */
static void sl_completion_prepare(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_state_t *state = &impl->completion;
  size_t start, end, i;
  int status;
  sl_completion_sink_t sink;
  if (!state->provider_count || !impl->active_readline || impl->image_literal ||
      impl->output_write_active || state->resolving ||
      impl->history_search_active || impl->bracketed_paste)
    return;
  if (state->active) {
    if (state->start < impl->len &&
        impl->buf[state->start] == state->provider.trigger &&
        impl->cursor > state->start && impl->cursor <= state->end) {
      sl_completion_match_t match;
      start = impl->cursor;
      while (start && !sl_completion_space((unsigned char)impl->buf[start - 1]))
        --start;
      /* A valid phrase owns its internal spaces. Once it stops matching, a
       * registered word-boundary trigger can start a fresh activation. */
      if (start <= state->start || start == impl->cursor ||
          sl_completion_find(state, impl->buf, impl->cursor, &match))
        return;
      for (i = 0; i < state->provider_count; ++i)
        if (state->providers[i].trigger == impl->buf[start] &&
            state->providers[i].scope == SL_COMPLETION_WORD)
          break;
      if (i == state->provider_count)
        return;
    }
    if (sl_completion_finish(self) != SL_OK)
      return;
  }
  start = impl->cursor;
  while (start && !sl_completion_space((unsigned char)impl->buf[start - 1]))
    --start;
  if (start == impl->cursor)
    return;
  for (i = 0; i < state->provider_count; ++i)
    if (state->providers[i].trigger == impl->buf[start] &&
        (!start || state->providers[i].scope == SL_COMPLETION_WORD))
      break;
  if (i == state->provider_count)
    return;
  if (state->allow) {
    int allowed;
    state->resolving = 1;
    allowed =
        state->allow(self, state->providers[i].trigger, state->predicate_data);
    state->resolving = 0;
    if (allowed <= 0)
      return;
  }
  end = impl->cursor;
  while (end < impl->len && !sl_completion_space((unsigned char)impl->buf[end]))
    ++end;
  state->provider = state->providers[i];
  state->start = start;
  state->end = end;
  state->limit = impl->line_max_len;
  state->active = state->resolving = 1;
  memset(&sink, 0, sizeof(sink));
  sink.state = state;
  sink.list = &state->list;
  status = state->provider.callback(self, state->provider.trigger,
                                    sl_completion_emit, &sink,
                                    state->provider.userdata);
  state->resolving = 0;
  if (status != SL_OK || sink.failed) {
    state->failed = status != SL_OK ? status : sink.failed;
    sl_completion_clear(&state->list);
    state->provider.strip_trigger = 0;
    sl_set_error(self,
                 "completion provider failed or emitted an invalid candidate");
    (void)sl_write_all(impl->output_fd, "\a", 1);
  }
}

static const char *sl_buffer_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl_const(self);
  if (!impl)
    return NULL;
  return impl->buf ? impl->buf : "";
}

static size_t sl_cursor_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl_const(self);
  if (!impl)
    return 0;
  return impl->cursor;
}

static int sl_set_cursor_method(sl_t *self, size_t cursor) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  sl_completion_cycle_clear(&impl->completion.cycle);
  impl->completion.committed = 0;
  if (cursor > impl->len)
    cursor = impl->len;
  impl->cursor = sl_utf8_clamp_cluster_boundary(impl->buf, impl->len, cursor);
  /* A watch may navigate while a typed UTF-8 key awaits continuation. That
   * key must start a new run without splitting a key callback's own group. */
  if (impl->edit.open && (impl->edit.command == SL_EDIT_INSERT ||
                          impl->edit.command == SL_EDIT_PASTE))
    impl->edit.group++;
  impl->edit.last_command = SL_EDIT_OTHER;
  impl->edit.changed = 1;
  impl->preferred_column_valid = 0;
  impl->edit.yank_valid = 0;
  if (impl->completion.active && (impl->cursor <= impl->completion.start ||
                                  impl->cursor > impl->completion.end))
    return sl_completion_finish(self);
  return SL_OK;
}

static int sl_submit_method(sl_t *self) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !impl->active_readline)
    return SL_ERROR_INVALID;
  if (sl_image_pending(impl)) {
    sl_set_error(self, "image upload is pending");
    return SL_ERROR_NOT_READY;
  }
  impl->request_submit = 1;
  return SL_OK;
}

int sl_prompt_simulation_options_valid(
    const sl_prompt_simulation_options_t *options) {
  return options->start_delay_ms <= SL_PROMPT_SIMULATION_DELAY_MAX_MS &&
         options->character_delay_ms <= SL_PROMPT_SIMULATION_DELAY_MAX_MS &&
         options->submit_delay_ms <= SL_PROMPT_SIMULATION_DELAY_MAX_MS &&
         (options->mode == SL_PROMPT_QUEUE_MODE_QUEUED ||
          options->mode == SL_PROMPT_QUEUE_MODE_STEER);
}

static int sl_cancel_prompt_simulation_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  free(impl->prompt_simulation.text);
  impl->prompt_simulation.text = NULL;
  return SL_OK;
}

/* Check ownership both when scheduling and before each simulated key.
 * A pending request alone does not take input away from chat. */
static int sl_prompt_simulation_blocked(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  return impl->history_search_active || impl->prompt_queue.editing.info.id ||
         sl_image_pending(impl) || sl_paste_in_progress(impl) || impl->form ||
         sl_queue_reviewing(impl) || sl_transcript_visible(self);
}

static int
sl_simulate_prompt_method(sl_t *self, const char *text,
                          const sl_prompt_simulation_options_t *options) {
  static const sl_prompt_simulation_options_t defaults = {0};
  sl_impl_t *impl = sl_impl(self);
  size_t length;
  int64_t now;
  if (!options)
    options = &defaults;
  if (!impl || !text || !text[strspn(text, " \t\n")] ||
      !sl_prompt_simulation_options_valid(options))
    return SL_ERROR_INVALID;
  length = strlen(text);
  if (length > impl->line_max_len)
    return SL_ERROR_FULL;
  if (!sl_quoted_prompt_text_valid(text))
    return SL_ERROR_INVALID;
  if (!isatty(impl->input_fd) || !isatty(impl->output_fd) ||
      (options->mode == SL_PROMPT_QUEUE_MODE_STEER &&
       (!sl_prompt_queue_enabled(impl) ||
        impl->prompt_queue.keys.submit_or_promote_newest == SL_KEY_NONE)))
    return SL_ERROR_UNSUPPORTED;
  if (impl->len || impl->prompt_simulation.text || impl->terminal_active ||
      impl->readline_suspended || sl_prompt_simulation_blocked(self))
    return SL_ERROR_NOT_READY;
  now = sl_queue_display_now();
  if (now < 0)
    return SL_ERROR_IO;
  impl->prompt_simulation.text = malloc(length + 1);
  if (!impl->prompt_simulation.text)
    return SL_ERROR_NOMEM;
  memcpy(impl->prompt_simulation.text, text, length + 1);
  impl->prompt_simulation.length = length;
  impl->prompt_simulation.offset = 0;
  impl->prompt_simulation.deadline = now + options->start_delay_ms;
  impl->prompt_simulation.revision = impl->draft_revision;
  impl->prompt_simulation.options = *options;
  return SL_OK;
}

static int sl_prompt_simulation_key(sl_t *self, int key) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_simulation_options_t *options = &impl->prompt_simulation.options;
  size_t offset = impl->prompt_simulation.offset;
  size_t length = impl->prompt_simulation.length;
  size_t amount;
  int64_t now;
  if (!impl->prompt_simulation.text)
    return key;
  if (impl->prompt_simulation.revision != impl->draft_revision ||
      impl->cursor != impl->len || sl_prompt_simulation_blocked(self)) {
    (void)sl_cancel_prompt_simulation_method(self);
    return key;
  }
  if (key != SL_KEY_NONE) {
    (void)sl_cancel_prompt_simulation_method(self);
    if (key == SL_KEY_ESCAPE && sl_buf_set_public(self, "") == SL_OK)
      return SL_KEY_UNKNOWN;
    return key;
  }
  if (errno || impl->request_submit || impl->request_cancel ||
      impl->request_suspend)
    return key;
  now = sl_queue_display_now();
  if (now < 0 || now < impl->prompt_simulation.deadline)
    return key;
  if (offset < length) {
    amount = options->character_delay_ms
                 ? sl_utf8_next_cluster_len(impl->prompt_simulation.text,
                                            length, offset)
                 : length - offset;
    if (sl_buf_insert(self, impl->cursor, impl->prompt_simulation.text + offset,
                      amount) != 0) {
      (void)sl_cancel_prompt_simulation_method(self);
      return key;
    }
    impl->prompt_simulation.revision = impl->draft_revision;
    impl->cursor += amount;
    impl->prompt_simulation.offset = offset + amount;
    impl->prompt_simulation.deadline =
        now + (impl->prompt_simulation.offset == length
                   ? options->submit_delay_ms
                   : options->character_delay_ms);
    if (impl->prompt_simulation.offset != length || options->submit_delay_ms)
      return key;
  }
  key = options->mode == SL_PROMPT_QUEUE_MODE_STEER
            ? impl->prompt_queue.keys.submit_or_promote_newest
            : SL_KEY_ENTER;
  (void)sl_cancel_prompt_simulation_method(self);
  return key;
}

static int sl_cancel_method(sl_t *self) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !impl->active_readline)
    return SL_ERROR_INVALID;
  impl->request_cancel = 1;
  return SL_OK;
}

static int sl_suspend_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || !impl->active_readline)
    return SL_ERROR_INVALID;
  impl->request_suspend = 1;
  return SL_OK;
}

static size_t sl_line_start(const char *buf, size_t pos) {
  while (pos > 0 && buf[pos - 1] != '\n')
    pos--;
  return pos;
}

static size_t sl_line_end(const char *buf, size_t len, size_t pos) {
  while (pos < len && buf[pos] != '\n')
    pos++;
  return pos;
}

static int sl_word_at(const char *buf, size_t len, size_t pos) {
  unsigned long cp;
  (void)sl_utf8_decode(buf, len, pos, &cp);
  return sl_codepoint_is_word(cp);
}

static size_t sl_word_forward(const char *buf, size_t len, size_t pos) {
  while (pos < len && !sl_word_at(buf, len, pos))
    pos += sl_utf8_next_cluster_len(buf, len, pos);
  while (pos < len && sl_word_at(buf, len, pos))
    pos += sl_utf8_next_cluster_len(buf, len, pos);
  return pos;
}

static size_t sl_word_backward(const char *buf, size_t pos) {
  size_t at = 0, start = 0, last = 0;
  int in_word = 0;
  /* A forward cluster walk keeps this linear even for a long Unicode word. */
  while (at < pos) {
    int word = sl_word_at(buf, pos, at);
    if (word && !in_word)
      start = at;
    if (word)
      last = start;
    in_word = word;
    at += sl_utf8_next_cluster_len(buf, pos, at);
  }
  return last;
}

static size_t sl_whitespace_word_backward(const char *buf, size_t pos) {
  if (pos == 0)
    return 0;
  pos--;
  while (pos > 0 && isspace((unsigned char)buf[pos]))
    pos--;
  while (pos > 0 && !isspace((unsigned char)buf[pos - 1]))
    pos--;
  return pos;
}

static size_t sl_utf8_prev_len(const char *buf, size_t pos) {
  size_t start;
  if (pos == 0)
    return 0;
  start = pos - 1;
  while (start > 0 && (((unsigned char)buf[start] & 0xc0) == 0x80))
    start--;
  return pos - start;
}

static size_t sl_utf8_decode(const char *buf, size_t len, size_t pos,
                             unsigned long *codepoint) {
  unsigned char c;
  size_t n;
  size_t i;
  unsigned long cp;
  if (codepoint)
    *codepoint = 0xfffdUL;
  if (pos >= len)
    return 0;
  c = (unsigned char)buf[pos];
  if ((c & 0x80) == 0) {
    if (codepoint)
      *codepoint = c;
    return 1;
  }
  if ((c & 0xe0) == 0xc0) {
    n = 2;
    cp = (unsigned long)(c & 0x1f);
  } else if ((c & 0xf0) == 0xe0) {
    n = 3;
    cp = (unsigned long)(c & 0x0f);
  } else if ((c & 0xf8) == 0xf0) {
    n = 4;
    cp = (unsigned long)(c & 0x07);
  } else {
    return 1;
  }
  if (pos + n > len)
    return 1;
  for (i = 1; i < n; i++) {
    c = (unsigned char)buf[pos + i];
    if ((c & 0xc0) != 0x80)
      return 1;
    cp = (cp << 6) | (unsigned long)(c & 0x3f);
  }
  if ((n == 2 && cp < 0x80UL) || (n == 3 && cp < 0x800UL) ||
      (n == 4 && cp < 0x10000UL) || cp > 0x10ffffUL ||
      (cp >= 0xd800UL && cp <= 0xdfffUL))
    return 1;
  if (codepoint)
    *codepoint = cp;
  return n;
}

static int sl_prompt_whitespace(unsigned long cp) {
  return (cp >= 0x09 && cp <= 0x0d) || cp == 0x20 || cp == 0x85 || cp == 0xa0 ||
         cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 ||
         cp == 0x2029 || cp == 0x202f || cp == 0x205f || cp == 0x3000;
}

static size_t sl_prompt_start(const char *text, size_t len) {
  size_t start = 0;
  while (start < len) {
    unsigned long cp;
    size_t count = sl_utf8_decode(text, len, start, &cp);
    if (!sl_prompt_whitespace(cp))
      break;
    start += count;
  }
  return start;
}

int sl_prompt_is_empty(const sl_impl_t *impl) {
  return !impl->len || (!impl->disable_prompt_trim &&
                        sl_prompt_start(impl->buf, impl->len) == impl->len);
}

static int sl_set_prompt_trim_method(sl_t *self, int enabled) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  impl->disable_prompt_trim = !enabled;
  return SL_OK;
}

static int sl_get_prompt_trim_method(const sl_t *self) {
  const sl_impl_t *impl = sl_impl_const(self);
  return !impl || !impl->disable_prompt_trim;
}

static char *sl_prepare_prompt_method(const sl_t *self, const char *text) {
  size_t start, end;
  char *copy;
  if (!text)
    return NULL;
  if (!sl_get_prompt_trim_method(self))
    return sl_strdup(text);
  end = strlen(text);
  start = sl_prompt_start(text, end);
  while (end > start) {
    unsigned long cp;
    size_t pos = end - 1;
    while (pos > start && end - pos < 4 &&
           ((unsigned char)text[pos] & 0xc0) == 0x80)
      --pos;
    if (sl_utf8_decode(text, end, pos, &cp) != end - pos ||
        !sl_prompt_whitespace(cp))
      break;
    end = pos;
  }
  copy = (char *)malloc(end - start + 1);
  if (copy) {
    memcpy(copy, text + start, end - start);
    copy[end - start] = '\0';
  }
  return copy;
}

static int sl_codepoint_is_variation(unsigned long cp) {
  return (cp >= 0xfe00UL && cp <= 0xfe0fUL) ||
         (cp >= 0xe0100UL && cp <= 0xe01efUL);
}

static int sl_codepoint_accepts_emoji_modifier(unsigned long cp) {
  return (cp >= 0x1f000UL && cp <= 0x1faffUL &&
          !sl_codepoint_is_regional_indicator(cp)) ||
         cp == 0x261dUL || cp == 0x26f9UL || (cp >= 0x270aUL && cp <= 0x270dUL);
}

size_t sl_utf8_cluster_len_width(const char *buf, size_t len, size_t pos,
                                 int *width) {
  size_t n;
  size_t step;
  unsigned long cp;
  int w;
  int emoji_sequence;
  int modifier_eligible;
  n = sl_utf8_decode(buf, len, pos, &cp);
  if (n == 0) {
    if (width)
      *width = 0;
    return 0;
  }
  w = sl_codepoint_width(cp);
  emoji_sequence = sl_codepoint_is_wide(cp);
  modifier_eligible = sl_codepoint_accepts_emoji_modifier(cp);
  if (sl_codepoint_is_regional_indicator(cp)) {
    step = sl_utf8_decode(buf, len, pos + n, &cp);
    if (step > 0 && sl_codepoint_is_regional_indicator(cp)) {
      n += step;
      w = 2;
    }
  }
  for (;;) {
    if (pos + n >= len)
      break;
    step = sl_utf8_decode(buf, len, pos + n, &cp);
    if (step == 0)
      break;
    if (cp < 0x300UL && cp != 0x200dUL && cp != 0x20e3UL)
      break;
    if (sl_codepoint_is_combining(cp) || sl_codepoint_is_variation(cp)) {
      if (cp == 0xfe0fUL)
        emoji_sequence = 1;
      n += step;
      continue;
    }
    if (cp >= 0x1f3fbUL && cp <= 0x1f3ffUL && modifier_eligible) {
      n += step;
      emoji_sequence = 1;
      modifier_eligible = 0;
      continue;
    }
    if (cp == 0x200dUL) {
      n += step;
      if (pos + n >= len)
        break;
      step = sl_utf8_decode(buf, len, pos + n, &cp);
      if (step == 0)
        break;
      n += step;
      emoji_sequence = 1;
      modifier_eligible = sl_codepoint_accepts_emoji_modifier(cp);
      continue;
    }
    if (cp == 0x20e3UL) {
      n += step;
      emoji_sequence = 1;
      continue;
    }
    break;
  }
  if (emoji_sequence && w < 2)
    w = 2;
  if (width)
    *width = w;
  return n;
}

size_t sl_utf8_next_cluster_len(const char *buf, size_t len, size_t pos) {
  return sl_utf8_cluster_len_width(buf, len, pos, NULL);
}

size_t sl_utf8_prev_cluster_len(const char *buf, size_t pos) {
  size_t scan;
  size_t last;
  size_t n;
  if (pos == 0)
    return 0;
  scan = 0;
  last = 0;
  while (scan < pos) {
    last = scan;
    n = sl_utf8_next_cluster_len(buf, pos, scan);
    if (n == 0)
      break;
    scan += n;
  }
  if (scan == pos)
    return pos - last;
  return sl_utf8_prev_len(buf, pos);
}

size_t sl_utf8_clamp_cluster_boundary(const char *buf, size_t len, size_t pos) {
  size_t scan;
  size_t n;
  if (!buf || pos == 0)
    return 0;
  if (pos >= len)
    return len;
  scan = 0;
  while (scan < len) {
    if (scan == pos)
      return pos;
    n = sl_utf8_next_cluster_len(buf, len, scan);
    if (n == 0)
      break;
    if (pos < scan + n)
      return scan;
    scan += n;
  }
  return pos;
}

static void sl_history_clear(sl_history_t *history) {
  int i;
  if (!history)
    return;
  for (i = 0; i < history->len; i++)
    free(history->items[i]);
  free(history->items);
  history->items = NULL;
  history->len = 0;
}

/* A selected entry that falls out of history is now before the first entry.
 * Keep the saved draft until the user navigates past the newest entry. */
enum { SL_HISTORY_BEFORE_FIRST = -2 };

static void sl_history_nav_evict(sl_impl_t *impl, int count) {
  if (impl->history_index >= 0)
    impl->history_index = impl->history_index >= count
                              ? impl->history_index - count
                              : SL_HISTORY_BEFORE_FIRST;
}

static int sl_history_set_max(sl_t *self, int max_len) {
  sl_impl_t *impl;
  sl_history_t *history;
  char **items;
  int keep;
  int start;
  int i;
  impl = sl_impl(self);
  if (!impl || impl->history_busy || max_len < 0) {
    sl_set_error(self, "invalid history length");
    return SL_ERROR_INVALID;
  }
  history = &impl->history;
  if (max_len == history->max_len)
    return SL_OK;
  if (max_len == 0) {
    sl_history_clear(history);
    sl_history_nav_reset(impl);
    history->max_len = 0;
    return SL_OK;
  }
  keep = history->len < max_len ? history->len : max_len;
  start = history->len - keep;
  items = (char **)calloc((size_t)max_len, sizeof(*items));
  if (!items) {
    sl_set_error(self, "out of memory while resizing history");
    return SL_ERROR_NOMEM;
  }
  for (i = 0; i < keep; i++)
    items[i] = history->items[start + i];
  for (i = 0; i < start; i++)
    free(history->items[i]);
  free(history->items);
  history->items = items;
  history->len = keep;
  history->max_len = max_len;
  sl_history_nav_evict(impl, start);
  return SL_OK;
}

static int sl_history_add_memory(sl_t *self, const char *line) {
  sl_impl_t *impl;
  sl_history_t *history;
  char *copy;
  size_t len;
  int i;
  impl = sl_impl(self);
  if (!impl || !line)
    return SL_ERROR_INVALID;
  history = &impl->history;
  if (history->max_len == 0 || line[0] == '\0')
    return SL_OK;
  len = strlen(line);
  if (len > impl->line_max_len) {
    sl_set_error(self, "history entry exceeds configured maximum length");
    return SL_ERROR_INVALID;
  }
  if (!history->items) {
    history->items =
        (char **)calloc((size_t)history->max_len, sizeof(*history->items));
    if (!history->items) {
      sl_set_error(self, "out of memory while allocating history");
      return SL_ERROR_NOMEM;
    }
  }
  if (history->len > 0 && strcmp(history->items[history->len - 1], line) == 0)
    return SL_OK;
  copy = sl_strdup(line);
  if (!copy) {
    sl_set_error(self, "out of memory while adding history entry");
    return SL_ERROR_NOMEM;
  }
  if (impl->history_append && !impl->history_busy) {
    int status;
    impl->history_busy = 1;
    status =
        impl->history_append(impl->history_key, line, impl->history_userdata);
    impl->history_busy = 0;
    if (status != SL_OK) {
      free(copy);
      if (impl->history_store && status == SL_ERROR_IO)
        snprintf(impl->error, sizeof(impl->error),
                 "native history append failed: %s", strerror(errno));
      else
        sl_set_error(self, "history backend append failed");
      return status < 0 ? status : SL_ERROR;
    }
  }
  if (history->len == history->max_len) {
    sl_history_nav_evict(impl, 1);
    free(history->items[0]);
    for (i = 1; i < history->len; i++)
      history->items[i - 1] = history->items[i];
    history->len--;
  }
  history->items[history->len] = copy;
  history->len++;
  return SL_OK;
}

/* Loading uses a staged receiver with no append hook. Public mutations are
 * rejected during callbacks, including reentrant calls from custom backends. */
static int sl_history_add_impl(sl_t *self, const char *line) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || impl->history_busy) {
    sl_set_error(self, "history callback cannot reenter history methods");
    return SL_ERROR_INVALID;
  }
  return sl_history_add_memory(self, line);
}

static int sl_history_close_impl(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || impl->history_busy) {
    sl_set_error(self, "cannot detach history during its callback");
    return SL_ERROR_INVALID;
  }
  free(impl->history_key);
  impl->history_key = NULL;
  impl->history_append = NULL;
  impl->history_userdata = NULL;
  sl_history_store_destroy(impl->history_store);
  impl->history_store = NULL;
  return SL_OK;
}

struct sl_history_import {
  sl_t receiver;
  sl_impl_t impl;
  int status;
};

static int sl_history_emit(void *context, const char *prompt) {
  struct sl_history_import *import = (struct sl_history_import *)context;
  if (import->status == SL_OK)
    import->status = sl_history_add_memory(&import->receiver, prompt);
  return import->status;
}

static int sl_history_set_backend_impl(sl_t *self, const char *key,
                                       sl_history_load_callback_t load,
                                       sl_history_append_callback_t append,
                                       void *userdata) {
  sl_impl_t *impl = sl_impl(self);
  struct sl_history_import import;
  char *copy;
  int i, status;
  if (!impl || impl->history_busy || !key || !*key || !append) {
    sl_set_error(self,
                 "history backend requires a nonempty key and append hook");
    return SL_ERROR_INVALID;
  }
  copy = sl_strdup(key);
  if (!copy)
    return SL_ERROR_NOMEM;
  memset(&import, 0, sizeof(import));
  import.impl.history_index = -1;
  import.receiver.impl = &import.impl;
  import.impl.line_max_len = impl->line_max_len;
  import.impl.history.max_len = impl->history.max_len;
  status = SL_OK;
  for (i = 0; i < impl->history.len && status == SL_OK; i++)
    status = sl_history_emit(&import, impl->history.items[i]);
  import.impl.history_index = impl->history_index;
  if (status == SL_OK && load) {
    impl->history_busy = 1;
    status = load(copy, sl_history_emit, &import, userdata);
    impl->history_busy = 0;
    if (status == SL_OK)
      status = import.status;
  }
  if (status != SL_OK) {
    free(copy);
    sl_history_clear(&import.impl.history);
    if (load == sl_history_store_load && status == SL_ERROR_IO)
      snprintf(impl->error, sizeof(impl->error),
               "native history load failed: %s", strerror(errno));
    else if (load == sl_history_store_load && status == SL_ERROR_INVALID)
      sl_set_error(self, "invalid or oversized native history record");
    else
      sl_set_error(self, "history backend load failed");
    return status < 0 ? status : SL_ERROR;
  }
  (void)sl_history_close_impl(self);
  sl_history_clear(&impl->history);
  impl->history = import.impl.history;
  impl->history_index = import.impl.history_index;
  impl->history_key = copy;
  impl->history_append = append;
  impl->history_userdata = userdata;
  return SL_OK;
}

static int sl_history_open_impl(sl_t *self, const char *key,
                                const char *directory) {
  sl_impl_t *impl = sl_impl(self);
  sl_history_store_t *store;
  int status;
  if (!impl || impl->history_busy)
    return SL_ERROR_INVALID;
  status = sl_history_store_create(key, directory, impl->line_max_len, &store);
  if (status != SL_OK) {
    if (status == SL_ERROR_INVALID)
      sl_set_error(self,
                   "history store requires a nonempty key and an absolute "
                   "directory or XDG_STATE_HOME/HOME");
    else if (status == SL_ERROR_IO)
      snprintf(impl->error, sizeof(impl->error),
               "cannot create private history directory: %s", strerror(errno));
    else
      sl_set_error(self, "out of memory setting up history store");
    return status;
  }
  status = sl_history_set_backend_impl(self, key, sl_history_store_load,
                                       sl_history_store_append, store);
  if (status == SL_OK)
    impl->history_store = store;
  else
    sl_history_store_destroy(store);
  return status;
}

static int sl_history_compact_impl(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  int status;
  if (!impl || impl->history_busy || !impl->history_store) {
    sl_set_error(self, "history compaction requires an attached native store");
    return SL_ERROR_INVALID;
  }
  status = sl_history_store_compact(impl->history_store, impl->history.max_len);
  if (status != SL_OK)
    sl_set_error(self, "native history compaction failed");
  return status;
}

static int sl_history_set_auto_add_impl(sl_t *self, int enabled) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || impl->history_busy)
    return SL_ERROR_INVALID;
  impl->history_auto_add = enabled != 0;
  return SL_OK;
}

static int sl_history_search_active_impl(const sl_t *self) {
  const sl_impl_t *impl = sl_impl_const(self);
  return impl ? impl->history_search_active : 0;
}

static sl_key_binding_t *sl_find_key_binding(sl_impl_t *impl, sl_key_t key) {
  int i;
  if (!impl)
    return NULL;
  for (i = 0; i < SL_MAX_KEY_BINDINGS; i++) {
    if (impl->key_bindings[i].callback && impl->key_bindings[i].key == key)
      return &impl->key_bindings[i];
  }
  return NULL;
}

static int sl_bind_key_method(sl_t *self, sl_key_t key,
                              sl_key_callback_t callback, void *userdata) {
  sl_impl_t *impl;
  sl_key_binding_t *empty;
  int i;
  impl = sl_impl(self);
  if (!impl || key == SL_KEY_NONE)
    return SL_ERROR_INVALID;
  empty = NULL;
  for (i = 0; i < SL_MAX_KEY_BINDINGS; i++) {
    if (impl->key_bindings[i].callback && impl->key_bindings[i].key == key) {
      if (!callback) {
        impl->key_bindings[i].callback = NULL;
        impl->key_bindings[i].userdata = NULL;
      } else {
        impl->key_bindings[i].callback = callback;
        impl->key_bindings[i].userdata = userdata;
      }
      return SL_OK;
    }
    if (!empty && !impl->key_bindings[i].callback)
      empty = &impl->key_bindings[i];
  }
  if (!callback)
    return SL_OK;
  if (!empty) {
    sl_set_error(self, "too many key bindings");
    return SL_ERROR_NOMEM;
  }
  empty->key = key;
  empty->callback = callback;
  empty->userdata = userdata;
  return SL_OK;
}

static int sl_history_save_impl(sl_t *self, const char *filename) {
  sl_impl_t *impl;
  FILE *fp;
  int fd;
  int i;
  impl = sl_impl(self);
  if (!impl || impl->history_busy || !filename)
    return SL_ERROR_INVALID;
  fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
  if (fd < 0) {
    sl_set_error(self, "failed to open history file for writing");
    return SL_ERROR_IO;
  }
  if (fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
    close(fd);
    sl_set_error(self, "failed to set history file permissions");
    return SL_ERROR_IO;
  }
  fp = fdopen(fd, "w");
  if (!fp) {
    close(fd);
    sl_set_error(self, "failed to open history file for writing");
    return SL_ERROR_IO;
  }
  for (i = 0; i < impl->history.len; i++) {
    if (sl_history_write_record(fp, impl->history.items[i]) != SL_OK) {
      fclose(fp);
      sl_set_error(self, "failed to write history file");
      return SL_ERROR_IO;
    }
  }
  if (fclose(fp) != 0) {
    sl_set_error(self, "failed to close history file");
    return SL_ERROR_IO;
  }
  return SL_OK;
}

static int sl_history_load_impl(sl_t *self, const char *filename) {
  sl_impl_t *impl;
  FILE *fp;
  char *line;
  int had_too_long;
  int record;
  if (!self || !filename)
    return SL_ERROR_INVALID;
  impl = sl_impl(self);
  if (!impl || impl->history_busy)
    return SL_ERROR_INVALID;
  fp = fopen(filename, "r");
  if (!fp) {
    sl_set_error(self, "failed to open history file for reading");
    return SL_ERROR_IO;
  }
  line = (char *)malloc(impl->line_max_len + 1);
  if (!line) {
    fclose(fp);
    sl_set_error(self, "out of memory while loading history");
    return SL_ERROR_NOMEM;
  }
  had_too_long = 0;
  while ((record = sl_history_read_record(fp, line, impl->line_max_len + 1,
                                          0)) != 0) {
    if (record == SL_ERROR_IO) {
      free(line);
      fclose(fp);
      sl_set_error(self, "failed to read history file");
      return SL_ERROR_IO;
    }
    if (record == SL_ERROR_INVALID) {
      had_too_long = 1;
      sl_set_error(self, "invalid or oversized history record");
      continue;
    }
    {
      int status;
      impl->history_busy = 1;
      status = sl_history_add_memory(self, line);
      impl->history_busy = 0;
      if (status != SL_OK) {
        free(line);
        fclose(fp);
        return status;
      }
    }
  }
  free(line);
  if (ferror(fp)) {
    fclose(fp);
    sl_set_error(self, "failed to read history file");
    return SL_ERROR_IO;
  }
  if (fclose(fp) != 0) {
    sl_set_error(self, "failed to close history file");
    return SL_ERROR_IO;
  }
  if (had_too_long)
    return SL_ERROR_INVALID;
  return SL_OK;
}

static int sl_row_append(sl_row_t *row, const char *s, size_t n) {
  char *next;
  if (n == 0)
    return 0;
  next = (char *)realloc(row->text, row->len + n + 1);
  if (!next)
    return -1;
  row->text = next;
  memcpy(row->text + row->len, s, n);
  row->len += n;
  row->text[row->len] = '\0';
  return 0;
}

static int sl_row_append_cells(sl_row_t *row, const char *s, size_t n,
                               int cells) {
  if (sl_row_append(row, s, n) != 0)
    return -1;
  row->cols += cells;
  return 0;
}

static int sl_render_init(sl_t *self, sl_render_t *render) {
  if (!sl_impl(self))
    return -1;
  memset(render, 0, sizeof(*render));
  return 0;
}

static int sl_render_reserve_rows(sl_render_t *render, int rows) {
  sl_row_t *next;
  int cap;
  if (rows <= render->cap)
    return 0;
  cap = render->cap > 0 ? render->cap : 8;
  while (cap < rows) {
    if (cap > INT_MAX / 2) {
      cap = rows;
      break;
    }
    cap *= 2;
  }
  next = (sl_row_t *)realloc(render->rows, (size_t)cap * sizeof(*render->rows));
  if (!next)
    return -1;
  memset(next + render->cap, 0,
         (size_t)(cap - render->cap) * sizeof(*render->rows));
  render->rows = next;
  render->cap = cap;
  return 0;
}

static int sl_render_new_row_at(sl_render_t *render, size_t start,
                                int base_col) {
  if (sl_render_reserve_rows(render, render->count + 1) != 0)
    return -1;
  render->rows[render->count].text = NULL;
  render->rows[render->count].len = 0;
  render->rows[render->count].start = start;
  render->rows[render->count].end = start;
  render->rows[render->count].has_cursor = 0;
  render->rows[render->count].base_col = base_col;
  render->rows[render->count].cols = base_col;
  render->rows[render->count].text_first = start;
  render->rows[render->count].text_end = start;
  render->rows[render->count].leading_tab = 0;
  render->rows[render->count].trailing_tab = 0;
  render->count++;
  return 0;
}

static int sl_render_new_indented_row(sl_render_t *render, int indent,
                                      size_t start) {
  if (sl_render_new_row_at(render, start, indent) != 0)
    return -1;
  render->rows[render->count - 1].cols = 0;
  while (indent-- > 0) {
    if (sl_row_append_cells(&render->rows[render->count - 1], " ", 1, 1) != 0)
      return -1;
  }
  return 0;
}

static void sl_render_free(sl_render_t *render) {
  int i;
  for (i = 0; i < render->count; i++)
    free(render->rows[i].text);
  free(render->rows);
  free(render->projected);
  render->projected = NULL;
  render->rows = NULL;
  render->cap = 0;
  render->count = 0;
}

static void sl_reflow_frame_clear(sl_reflow_frame_t *frame) {
  int i;
  for (i = 0; i < frame->rows; i++)
    free(frame->lines[i]);
  free(frame->lines);
  free(frame->lens);
  free(frame->cols);
  memset(frame, 0, sizeof(*frame));
}

static void sl_render_store_clear(sl_impl_t *impl) {
  int i;
  if (!impl)
    return;
  for (i = 0; i < impl->rendered_rows; i++)
    free(impl->rendered_lines[i]);
  free(impl->rendered_lines);
  free(impl->rendered_lens);
  free(impl->rendered_cols);
  sl_reflow_frame_clear(&impl->reflow_frame);
  impl->rendered_lines = NULL;
  impl->rendered_lens = NULL;
  impl->rendered_cols = NULL;
  impl->rendered_cap = 0;
  impl->rendered_rows = 0;
  impl->rendered_dialog = 0;
  impl->resize_deadline = 0;
  impl->prompt_queue.display_visible = 0;
  impl->rendered_editor_first = 0;
  impl->rendered_cursor_row = 0;
  impl->rendered_cursor_col = 0;
  impl->rendered_cursor_valid = 0;
  impl->rendered_width = 0;
  impl->rendered_height = 0;
}

static int sl_render_store_reserve(sl_impl_t *impl, int rows) {
  char **lines;
  size_t *lens;
  int *cols;
  int i;
  if (rows <= impl->rendered_cap)
    return 0;
  lines = (char **)realloc(impl->rendered_lines,
                           (size_t)rows * sizeof(*impl->rendered_lines));
  if (!lines)
    return -1;
  impl->rendered_lines = lines;
  lens = (size_t *)realloc(impl->rendered_lens,
                           (size_t)rows * sizeof(*impl->rendered_lens));
  if (!lens)
    return -1;
  impl->rendered_lens = lens;
  cols = (int *)realloc(impl->rendered_cols,
                        (size_t)rows * sizeof(*impl->rendered_cols));
  if (!cols)
    return -1;
  impl->rendered_cols = cols;
  for (i = impl->rendered_cap; i < rows; i++) {
    impl->rendered_lines[i] = NULL;
    impl->rendered_lens[i] = 0;
    impl->rendered_cols[i] = 0;
  }
  impl->rendered_cap = rows;
  return 0;
}

static int sl_render_store_update(sl_impl_t *impl, sl_render_t *render,
                                  int first_row, int row_count, int cursor_row,
                                  int cursor_col, int top_row) {
  int i;
  if (sl_render_store_reserve(impl, row_count) != 0)
    return -1;
  for (i = 0; i < row_count; i++) {
    char *copy;
    sl_row_t *row;
    row = &render->rows[first_row + i];
    copy = (char *)malloc(row->len + 1);
    if (!copy)
      return -1;
    if (row->len > 0)
      memcpy(copy, row->text, row->len);
    copy[row->len] = '\0';
    free(impl->rendered_lines[i]);
    impl->rendered_lines[i] = copy;
    impl->rendered_lens[i] = row->len;
    impl->rendered_cols[i] = row->cols;
  }
  for (i = row_count; i < impl->rendered_rows; i++) {
    free(impl->rendered_lines[i]);
    impl->rendered_lines[i] = NULL;
    impl->rendered_lens[i] = 0;
    impl->rendered_cols[i] = 0;
  }
  impl->rendered_rows = row_count;
  impl->rendered_dialog = render->dialog;
  impl->rendered_editor_first = render->editor_first - first_row;
  if (impl->rendered_editor_first < 0)
    impl->rendered_editor_first = 0;
  if (impl->rendered_editor_first > row_count)
    impl->rendered_editor_first = row_count;
  impl->rendered_top_row = top_row;
  impl->rendered_cursor_row = cursor_row;
  impl->rendered_cursor_col = cursor_col;
  impl->rendered_cursor_valid = 1;
  sl_reflow_frame_clear(&impl->reflow_frame);
  return 0;
}

/* Map the retained prompt and its cursor into the terminal's new width. */
static size_t sl_ansi_sequence_len(const char *text, size_t len, size_t pos);

/* Count physical rows from the rendered clusters: a wide cluster moves as a
 * whole when it meets the new right margin. */
static int sl_render_reflow_row(const char *text, size_t len, int width,
                                int cursor_col, int *cursor_row,
                                int *cursor_column, int *carry) {
  size_t pos = 0;
  int rows = 1, col = carry ? *carry : 0, cells_seen = 0;
  if (cursor_row)
    *cursor_row = col == width;
  if (cursor_column)
    *cursor_column = col == width ? 0 : col;
  while (pos < len) {
    size_t step = sl_ansi_sequence_len(text, len, pos);
    int cells;
    if (step > 0) {
      pos += step;
      continue;
    }
    step = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (step == 0)
      break;
    if (cells > 0 && col + cells > width) {
      rows++;
      col = 0;
    }
    col += cells;
    cells_seen += cells;
    if (cursor_row && cells_seen == cursor_col) {
      *cursor_row = rows - 1 + (col == width);
      if (cursor_column)
        *cursor_column = col == width ? 0 : col;
    }
    pos += step;
  }
  if (carry)
    *carry = col;
  /* Trailing style escapes and a cursor just beyond the text do not create
   * a physical row. The terminal clamps that cursor to the rightmost cell. */
  if (cursor_row && *cursor_row >= rows) {
    *cursor_row = rows - 1;
    if (cursor_column)
      *cursor_column = width - 1;
  }
  return rows;
}

static int sl_render_joined_dialog(const sl_impl_t *impl) {
  /* The relative readline renderer uses explicit line breaks. */
  return impl->rendered_dialog && impl->rendered_top_row >= 0;
}

static void sl_render_reflow_geometry(sl_impl_t *impl, int width, int *span,
                                      int *offset, int *column,
                                      int *editor_offset) {
  const sl_reflow_frame_t *source = &impl->reflow_frame;
  int source_rows = source->rows ? source->rows : impl->rendered_rows;
  int source_cursor_row =
      source->rows ? source->cursor_row : impl->rendered_cursor_row;
  int source_cursor_col =
      source->rows ? source->cursor_col : impl->rendered_cursor_col;
  int source_editor_first =
      source->rows ? source->editor_first : impl->rendered_editor_first;
  int i, carry = 0;
  int joined = sl_render_joined_dialog(impl);
  *span = *offset = 0;
  *column = *editor_offset = 0;
  for (i = 0; i < source_rows; i++) {
    const char *line =
        source->rows ? source->lines[i] : impl->rendered_lines[i];
    size_t len = source->rows ? source->lens[i] : impl->rendered_lens[i];
    int cols = source->rows ? source->cols[i] : impl->rendered_cols[i];
    /* A soft-wrapped row starts in the last physical row of its
     * predecessor, at the column left by its last cluster. */
    int start = *span - (joined && i > 0);
    int cursor_row = 0, start_col = carry;
    int rows =
        cols == INT_MAX
            ? 1
            : sl_render_reflow_row(line, len, width, source_cursor_col,
                                   i == source_cursor_row ? &cursor_row : NULL,
                                   i == source_cursor_row ? column : NULL,
                                   joined ? &carry : NULL);
    *span = start + rows;
    if (i == source_cursor_row)
      *offset = start + cursor_row;
    if (i == source_editor_first)
      *editor_offset = start + (start_col == width);
  }
  if (source_editor_first >= source_rows)
    *editor_offset = *span;
}

/* Retain unchanged physical prompt rows after native width reflow. Only
 * rows that crossed the new right margin become unknown; fitted rows keep
 * their cached cells so MVU can leave them untouched. */
static int sl_render_store_reflow(sl_impl_t *impl, int width, int height,
                                  int top, int span, int cursor_offset,
                                  int cursor_column, int editor_offset) {
  char **lines;
  size_t *lens;
  int *cols;
  int start = top < 0 ? -top : 0;
  int rows = span - start;
  int offset = 0, i, reusable;
  sl_reflow_frame_t *source = &impl->reflow_frame;
  if (rows > height - (top > 0 ? top : 0))
    rows = height - (top > 0 ? top : 0);
  if (rows < 0)
    rows = 0;
  lines = (char **)calloc((size_t)(rows > 0 ? rows : 1), sizeof(*lines));
  lens = (size_t *)calloc((size_t)(rows > 0 ? rows : 1), sizeof(*lens));
  cols = (int *)malloc((size_t)(rows > 0 ? rows : 1) * sizeof(*cols));
  if (!lines || !lens || !cols) {
    free(lines);
    free(lens);
    free(cols);
    return -1;
  }
  for (i = 0; i < rows; i++)
    cols[i] = INT_MAX; /* Unknown cells inside an owned prompt row. */
  if (source->rows == 0) {
    source->lines = impl->rendered_lines;
    source->lens = impl->rendered_lens;
    source->cols = impl->rendered_cols;
    source->rows = impl->rendered_rows;
    source->editor_first = impl->rendered_editor_first;
    source->cursor_row = impl->rendered_cursor_row;
    source->cursor_col = impl->rendered_cursor_col;
  } else {
    for (i = 0; i < impl->rendered_rows; i++)
      free(impl->rendered_lines[i]);
    free(impl->rendered_lines);
    free(impl->rendered_lens);
    free(impl->rendered_cols);
  }
  impl->rendered_lines = lines;
  impl->rendered_lens = lens;
  impl->rendered_cols = cols;
  impl->rendered_cap = impl->rendered_rows = rows;
  /* A rewrapped dialog has no independently reusable physical rows. */
  reusable = sl_render_joined_dialog(impl) ? 0 : source->rows;
  for (i = 0; i < reusable; i++) {
    int count = source->cols[i] == INT_MAX
                    ? 1
                    : sl_render_reflow_row(source->lines[i], source->lens[i],
                                           width, 0, NULL, NULL, NULL);
    int target = offset - start;
    if (count < 1)
      count = 1;
    if (count == 1 && target >= 0 && target < rows && source->lines[i]) {
      lines[target] = (char *)malloc(source->lens[i] + 1);
      if (!lines[target])
        return -1;
      memcpy(lines[target], source->lines[i], source->lens[i] + 1);
      lens[target] = source->lens[i];
      cols[target] = source->cols[i];
    }
    offset += count;
  }
  impl->rendered_top_row = top > 0 ? top : 0;
  impl->rendered_editor_first =
      editor_offset > start ? editor_offset - start : 0;
  impl->rendered_cursor_row = cursor_offset - start;
  impl->rendered_cursor_col = cursor_column;
  return 0;
}

static int sl_row_equal(sl_impl_t *impl, sl_render_t *render, int row,
                        int render_row) {
  if (render->reset || impl->rendered_dialog != render->dialog)
    return 0;
  if (row >= impl->rendered_rows || render_row >= render->count)
    return 0;
  if (impl->rendered_cols[row] != render->rows[render_row].cols ||
      impl->rendered_lens[row] != render->rows[render_row].len)
    return 0;
  if (impl->rendered_lens[row] == 0)
    return 1;
  return memcmp(impl->rendered_lines[row], render->rows[render_row].text,
                impl->rendered_lens[row]) == 0;
}

static size_t sl_ansi_sequence_len(const char *text, size_t len, size_t pos) {
  size_t i;
  if (!text || pos + 2 > len || text[pos] != '\033' || text[pos + 1] != '[')
    return 0;
  i = pos + 2;
  while (i < len && (text[i] < '@' || text[i] > '~'))
    i++;
  return i < len ? i - pos + 1 : 0;
}

static int sl_row_prefix_cols(const char *text, size_t len) {
  int cols;
  size_t pos;
  cols = 0;
  pos = 0;
  while (pos < len) {
    int cells;
    size_t ansi_len;
    size_t char_len;
    ansi_len = sl_ansi_sequence_len(text, len, pos);
    if (ansi_len > 0) {
      pos += ansi_len;
      continue;
    }
    char_len = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (char_len == 0)
      break;
    cols += cells;
    pos += char_len;
  }
  return cols;
}

/* Return a cluster-safe byte prefix shared by two retained view rows. */
static size_t sl_row_shared_prefix(const char *old_text, size_t old_len,
                                   const char *new_text, size_t new_len) {
  size_t pos;
  size_t limit;
  pos = 0;
  limit = old_len < new_len ? old_len : new_len;
  while (pos < limit && old_text[pos] == new_text[pos]) {
    size_t ansi_len;
    int cells;
    size_t char_len;
    /* Parse the complete new sequence even when the old row is shorter.
     * Otherwise a longer colour escape can look like shared text bytes. */
    ansi_len = sl_ansi_sequence_len(new_text, new_len, pos);
    if (ansi_len > 0) {
      if (ansi_len > limit - pos ||
          memcmp(old_text + pos, new_text + pos, ansi_len) != 0)
        break;
      pos += ansi_len;
      continue;
    }
    char_len = sl_utf8_cluster_len_width(new_text, limit, pos, &cells);
    if (char_len == 0 || pos + char_len > limit ||
        memcmp(old_text + pos, new_text + pos, char_len) != 0)
      break;
    pos += char_len;
  }
  return pos;
}

static int sl_render_visible_equal(sl_impl_t *impl, sl_render_t *render,
                                   int first_row, int row_count, int cursor_row,
                                   int cursor_col, int top_row) {
  int i;
  int editor_first = render->editor_first - first_row;
  if (editor_first < 0)
    editor_first = 0;
  if (editor_first > row_count)
    editor_first = row_count;
  if (impl->rendered_editor_first != editor_first)
    return 0;
  if (impl->rendered_rows != row_count)
    return 0;
  if (impl->rendered_top_row != top_row)
    return 0;
  if (impl->rendered_cursor_row != cursor_row ||
      impl->rendered_cursor_col != cursor_col)
    return 0;
  for (i = 0; i < row_count; i++) {
    if (!sl_row_equal(impl, render, i, first_row + i))
      return 0;
  }
  return 1;
}

static int sl_word_byte(char ch) {
  return ch != '\0' && ch != '\n' && ch != '\t' && !isspace((unsigned char)ch);
}

static size_t sl_next_word_len(const char *buf, size_t len, size_t pos) {
  size_t n;
  n = 0;
  while (pos + n < len && sl_word_byte(buf[pos + n]))
    n++;
  return n;
}

static int sl_text_width(const char *buf, size_t len) {
  size_t pos;
  int width;
  pos = 0;
  width = 0;
  while (pos < len) {
    int cells;
    size_t n;
    if (buf[pos] == '\t') {
      cells = 8 - (width % 8);
      pos++;
    } else {
      n = sl_utf8_cluster_len_width(buf, len, pos, &cells);
      if (n == 0)
        break;
      pos += n;
    }
    width += cells;
  }
  return width;
}

static int sl_word_width(const char *buf, size_t len, size_t pos,
                         size_t byte_len) {
  int width;
  size_t end;
  width = 0;
  end = pos + byte_len;
  while (pos < end && pos < len) {
    int cells;
    size_t n;
    n = sl_utf8_cluster_len_width(buf, len, pos, &cells);
    if (n == 0)
      break;
    width += cells;
    pos += n;
  }
  return width;
}

static int sl_queue_row_append_span(sl_row_t *row, const char *text, size_t len,
                                    int available, const char *style,
                                    size_t *consumed, int wrap_words) {
  size_t pos;
  int cols;
  int screen_cols;
  int clipped;
  size_t break_pos = 0;
  size_t break_len = 0;
  int break_cols = 0;
  const char *reset;
  if (!row || !text || available < 1)
    return 0;
  reset = style && style[0] != '\0' ? "\033[0m" : "";
  if (sl_row_append(row, style ? style : "", style ? strlen(style) : 0) != 0)
    return -1;
  pos = 0;
  cols = 0;
  screen_cols = row->cols;
  clipped = 0;
  while (pos < len && text[pos] != '\n') {
    unsigned char ch;
    unsigned long codepoint;
    int cells;
    int escaped_control;
    size_t n;
    char visible[9];
    ch = (unsigned char)text[pos];
    /* Wrapped rows drop the separating whitespace, never part of a word.
     * Keep the rendered boundary too: tabs and escaped controls use cells
     * differently from their source bytes. Single-line previews stay clipped.
     */
    if (wrap_words && consumed && cols > 0 && (ch == ' ' || ch == '\t') &&
        (pos == 0 || (text[pos - 1] != ' ' && text[pos - 1] != '\t'))) {
      break_pos = pos;
      while (break_pos < len &&
             (text[break_pos] == ' ' || text[break_pos] == '\t'))
        break_pos++;
      break_len = row->len;
      break_cols = row->cols;
    }
    n = 1;
    escaped_control = 0;
    if (ch == '\t') {
      cells = 8 - (screen_cols % 8);
      memset(visible, ' ', (size_t)cells);
      visible[cells] = '\0';
    } else if (ch < 0x20 || ch == 0x7f) {
      cells = 2;
      visible[0] = '^';
      visible[1] = ch == 0x7f ? '?' : (char)(ch + '@');
      visible[2] = '\0';
    } else if (ch >= 0x80 && ch <= 0x9f) {
      cells = 4;
      (void)snprintf(visible, sizeof(visible), "\\x%02X", ch);
      escaped_control = 1;
    } else {
      n = sl_utf8_decode(text, len, pos, &codepoint);
      if (n == 0) {
        n = 1;
        cells = 1;
      } else if (codepoint >= 0x80 && codepoint <= 0x9f) {
        cells = 4;
        (void)snprintf(visible, sizeof(visible), "\\x%02lX", codepoint);
        escaped_control = 1;
      } else {
        n = sl_utf8_cluster_len_width(text, len, pos, &cells);
        if (n == 0) {
          n = 1;
          cells = 1;
        }
      }
    }
    if (cells > 0 && cols + cells > available) {
      if (break_pos > 0) {
        row->len = break_len;
        row->text[row->len] = '\0';
        row->cols = break_cols;
        pos = break_pos;
      } else if (consumed && cols == 0) {
        if (sl_row_append_cells(row, "?", 1, 1) != 0)
          return -1;
        pos += n;
      }
      clipped = 1;
      break;
    }
    if (ch == '\t' || ch < 0x20 || ch == 0x7f || escaped_control) {
      if (sl_row_append_cells(row, visible, strlen(visible), cells) != 0)
        return -1;
    } else if (sl_row_append_cells(row, text + pos, n, cells) != 0) {
      return -1;
    }
    cols += cells;
    screen_cols += cells;
    pos += n;
  }
  if (pos < len)
    clipped = 1;
  if (consumed)
    *consumed = pos;
  if (!consumed && clipped && available - cols >= 3 &&
      sl_row_append_cells(row, "...", 3, 3) != 0)
    return -1;
  return sl_row_append(row, reset, strlen(reset));
}

static int sl_queue_row_append_preview(sl_row_t *row, const char *text,
                                       int available, const char *style) {
  return sl_queue_row_append_span(row, text, strlen(text), available, style,
                                  NULL, 0);
}

static int sl_render_queue_text(sl_render_t *render, const char *text,
                                int width, const char *prefix,
                                const char *style, int max_rows) {
  size_t remaining = strlen(text);
  int indent = width > 2 ? 2 : 0;
  int rows = 0;
  do {
    size_t consumed = 0;
    const char *next;
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_row_append(&render->rows[render->count - 1], style, strlen(style)) !=
            0 ||
        sl_row_append_cells(&render->rows[render->count - 1], prefix,
                            (size_t)indent, indent) != 0 ||
        sl_queue_row_append_span(&render->rows[render->count - 1], text,
                                 remaining, width - indent, style, &consumed,
                                 1) != 0)
      return -1;
    next = text + consumed;
    if (*next == '\n')
      ++next;
    if (++rows == max_rows && *next) {
      sl_row_t *row = &render->rows[render->count - 1];
      int dots = width - indent < 3 ? width - indent : 3;
      free(row->text);
      memset(row, 0, sizeof(*row));
      if (sl_row_append(row, style, strlen(style)) != 0 ||
          sl_row_append_cells(row, prefix, (size_t)indent, indent) != 0 ||
          sl_queue_row_append_span(row, text, remaining, width - indent - dots,
                                   style, &consumed, 1) != 0 ||
          sl_queue_row_append_span(row, "...", (size_t)dots, dots, style, NULL,
                                   0) != 0)
        return -1;
      return 0;
    }
    prefix = "  ";
    text += consumed;
    remaining -= consumed;
    if (*text == '\n') {
      ++text;
      --remaining;
    }
  } while (*text);
  return 0;
}

static const char sl_dialog_background[] = "\033[48;2;30;30;30m";
static const char sl_dialog_selection[] = "\033[48;2;60;60;60m";

static int sl_dialog_fill(sl_row_t *row, int width) {
  static const char spaces[] =
      "                                                                ";
  /* VTE reflows a colored erase-to-end while tmux can trim it. Paint
   * the background as cells so the terminal and retained frame agree
   * on the extent of every row, including blank separators. */
  if (row->cols >= width)
    return sl_row_append(row, "\033[0m", 4);
  if (sl_row_append(row, sl_dialog_background,
                    sizeof(sl_dialog_background) - 1) != 0)
    return -1;
  while (row->cols < width) {
    int cells = width - row->cols;
    if (cells > (int)sizeof(spaces) - 1)
      cells = (int)sizeof(spaces) - 1;
    if (sl_row_append_cells(row, spaces, (size_t)cells, cells) != 0)
      return -1;
  }
  return sl_row_append(row, "\033[0m", 4);
}

static const sl_form_field_t *sl_dialog_field(const sl_form_live_t *form) {
  return form && form->focus && form->focus <= form->request->field_count
             ? &form->request->fields[form->field]
             : NULL;
}

static int sl_dialog_presets(const sl_form_live_t *form) {
  const sl_form_field_t *field = sl_dialog_field(form);
  return field && field->type == SL_FORM_TEXT && field->option_count;
}

static const char *sl_review_editor_prompt(sl_impl_t *impl, const char *prompt,
                                           int width) {
  if (sl_dialog_presets(impl->form) && width >= 10)
    return sl_form_editing(impl->form) ? "? (●) " : "? ( ) ";
  return impl->form || sl_queue_reviewing(impl) ? "? " : prompt;
}

static int sl_dialog_body_style(const sl_impl_t *impl, char *style,
                                size_t size) {
  static const sl_rgb_t gruvbox_text = {235, 219, 178};
  if (impl->prompt_theme == SL_PROMPT_THEME_GRUVBOX)
    return sl_rgb_style(style, size, gruvbox_text, 0);
  if (impl->prompt_theme == SL_PROMPT_THEME_PLAIN ||
      impl->prompt_theme == SL_PROMPT_THEME_DEFAULT) {
    style[0] = '\0';
    return 0;
  }
  return sl_theme_color_style(impl->prompt_theme, SL_THEME_COLOR_SECONDARY, 0,
                              style, size);
}

static int sl_dialog_accent(const sl_impl_t *impl, sl_theme_color_t color,
                            char *style, size_t size) {
  if (impl->prompt_theme == SL_PROMPT_THEME_PLAIN) {
    style[0] = '\0';
    return 0;
  }
  return sl_theme_color_style(impl->prompt_theme, color, 0, style, size);
}

typedef struct {
  const char *title, *text;
  size_t remaining;
  int question;
  const sl_form_field_t *presets;
  size_t option, offset, selected, saved;
  char heading_style[48], text_style[48];
} sl_dialog_text_t;

static int sl_dialog_text_init(sl_impl_t *impl, sl_dialog_text_t *body,
                               int width) {
  sl_form_live_t *form = impl->form;
  memset(body, 0, sizeof(*body));
  if (form) {
    body->question = form->answer != NULL;
    if (body->question) {
      sl_form_prepare_question(form, width > 4 ? width - 4 : width);
      if (form->request->fields[0].option_count) {
        body->presets = form->request->fields;
        body->saved = form->saved_preset;
        body->selected =
            form->focus == 1 ? form->option : body->presets->option_count;
      }
    }
    body->title = body->question ? NULL : form->request->source;
    body->text =
        form->question_text ? form->question_text : form->request->message;
  } else {
    const sl_prompt_queue_entry_t *entry =
        &impl->prompt_queue
             .items[sl_prompt_held_index(impl, impl->prompt_queue.approval_id)];
    body->title = entry->info.mode == SL_PROMPT_QUEUE_MODE_STEER
                      ? "Steering prompt"
                      : "Queued prompt";
    body->text = entry->text;
  }
  body->remaining = strlen(body->text);
  while (body->remaining && body->text[body->remaining - 1] == '\n')
    --body->remaining;
  return sl_dialog_accent(impl, SL_THEME_COLOR_ELEMENT_0, body->heading_style,
                          sizeof(body->heading_style)) ||
         sl_dialog_body_style(impl, body->text_style, sizeof(body->text_style));
}

static int sl_dialog_row_style(sl_row_t *row, const char *style, int indent) {
  return sl_row_append(row, sl_dialog_background,
                       sizeof(sl_dialog_background) - 1) ||
         sl_row_append(row, style, strlen(style)) ||
         sl_row_append_cells(row, "  ", (size_t)indent, indent);
}

static int sl_dialog_body_row(sl_dialog_text_t *body, sl_row_t *row,
                              int width) {
  int indent = width > 4 ? 2 : 0;
  if (body->title) {
    if (sl_dialog_row_style(row, body->heading_style, indent) != 0 ||
        sl_row_append(row, "\033[1m", 4) != 0 ||
        sl_queue_row_append_preview(row, body->title, width - indent, "") != 0)
      return -1;
    body->title = NULL;
  } else {
    size_t used = 0;
    const char *style = body->question ? body->heading_style : body->text_style;
    if (sl_dialog_row_style(row, style, indent) != 0 ||
        (body->question && sl_row_append(row, "\033[1m", 4) != 0) ||
        sl_queue_row_append_span(row, body->text, body->remaining,
                                 width - 2 * indent, "", &used, 1) != 0)
      return -1;
    if (used < body->remaining && body->text[used] == '\n')
      ++used;
    body->text += used;
    body->remaining -= used;
    body->question = 0;
  }
  return 0;
}

/* Wrap each answer independently, with continuation lines aligned to the
 * first word. Scrollback carries the choices without a stale selection. */
static int sl_dialog_preset_row(sl_dialog_text_t *body, sl_row_t *row,
                                int width, int scrollback) {
  const char *label = body->presets->options[body->option].label;
  const char *text = label + body->offset;
  int active = !scrollback && body->option == body->selected;
  int saved = !scrollback && body->option + 1 == body->saved;
  int indent = width >= 10 ? 6 : width > 2 ? 2 : 0;
  size_t used = 0;
  if (sl_dialog_row_style(row, active ? body->heading_style : body->text_style,
                          0))
    return -1;
  if (indent) {
    const char *prefix = body->offset  ? (indent == 6 ? "      " : "  ")
                         : indent == 6 ? (saved    ? "  (✓) "
                                          : active ? "  (●) "
                                                   : "  ( ) ")
                                       : (saved    ? "✓ "
                                          : active ? "● "
                                                   : "○ ");
    if (sl_row_append_cells(row, prefix, strlen(prefix), indent))
      return -1;
  }
  if ((active && sl_row_append(row, "\033[1m", 4)) ||
      sl_queue_row_append_span(row, text, strlen(text),
                               width - indent - (indent == 6 ? 2 : 0), "",
                               &used, 1))
    return -1;
  if (text[used] == '\n')
    ++used;
  body->offset += used;
  if (!text[used]) {
    ++body->option;
    body->offset = 0;
  }
  return 0;
}

/* Reserve room for the list before laying out a long question. On a short
 * terminal keep the selected answer in view, starting at a whole option. */
static int sl_dialog_preset_window(sl_dialog_text_t *body, int width,
                                   int limit) {
  sl_dialog_text_t probe = *body;
  size_t count = body->presets->option_count;
  size_t active = body->selected < count ? body->selected : count - 1;
  int rows = 0;
  if (limit <= 0)
    return 0;
  while (probe.option < count && rows < limit) {
    sl_row_t row = {0};
    int result = sl_dialog_preset_row(&probe, &row, width, 0);
    free(row.text);
    if (result)
      return -1;
    ++rows;
    if (rows == limit && probe.option <= active && body->option != active) {
      body->option = active;
      break;
    }
  }
  return rows;
}

static int sl_dialog_line(sl_render_t *render, const char *text,
                          const char *style, int indent) {
  sl_row_t *row;
  if (sl_render_new_row_at(render, 0, 0) != 0)
    return -1;
  row = &render->rows[render->count - 1];
  return sl_dialog_row_style(row, style, indent) ||
         sl_queue_row_append_preview(row, text, render->width - indent, "");
}

static int sl_dialog_keys(sl_impl_t *impl, sl_row_t *row, const char *controls,
                          int width, int overflow) {
  static const char above[] = "  Full text above";
  const sl_form_live_t *form = impl->form;
  int presets = sl_dialog_presets(form);
  int cancel = form && form->cancel;
  int decline = presets && form->button_count;
  char keys[192];
  const char *navigation = "Alt+A next · ";
  const char *back = " · Esc chat";
  const char *move = presets ? "↑/↓ or Ctrl+P/N move · " : "";
  const char *draft =
      presets && !sl_form_editing(form)
          ? (form->saved_preset == form->option + 1 ? " · x clear saved"
                                                    : " · x save")
          : "";
  int key_width;
  int left;
  char style[48];
  /* Keep the answer, decline, and cancel hints ahead of optional controls. */
  for (;;) {
    (void)snprintf(keys, sizeof(keys), "%s%s%s%s%s%s%s", navigation, move,
                   controls, draft, decline ? " · Alt+D decline" : "",
                   cancel ? " · Alt+C cancel" : "", back);
    key_width = sl_text_width(keys, strlen(keys));
    if (key_width <= width - 2)
      break;
    if (presets && *move) {
      move = "↑/↓ move · ";
      presets = 0;
    } else if (*navigation)
      navigation = "";
    else if (*back)
      back = "";
    else if (*move)
      move = "";
    else if (*draft)
      draft = "";
    else {
      const char *compact = cancel    ? "Alt+C cancel"
                            : decline ? "Alt+D decline"
                                      : "Alt+A next · Esc chat";
      (void)snprintf(keys, sizeof(keys), "%s", compact);
      key_width = sl_text_width(keys, strlen(keys));
      break;
    }
  }
  left = width - key_width - 2;
  if (sl_dialog_accent(impl, SL_THEME_COLOR_ELEMENT_2, style, sizeof(style)) ||
      sl_dialog_row_style(row, style, 0))
    return -1;
  if (overflow && left > (int)sizeof(above) + 1 &&
      sl_row_append_cells(row, above, sizeof(above) - 1,
                          (int)sizeof(above) - 1))
    return -1;
  while (row->cols < left)
    if (sl_row_append_cells(row, " ", 1, 1) != 0)
      return -1;
  return sl_queue_row_append_preview(row, keys, width - row->cols, "");
}

static int sl_render_dialog(sl_impl_t *impl, sl_render_t *render) {
  sl_form_live_t *form = impl->form;
  const sl_form_field_t *field = sl_dialog_field(form);
  sl_dialog_text_t body;
  const char *keys, *detail = form ? form->error : NULL;
  int width = render->width;
  int available = sl_terminal_height(impl) - 2;
  int overflow, header = available > 1, preset_rows = 0;
  char label[300];
  if (sl_dialog_text_init(impl, &body, width) != 0)
    return -1;
  if (field && form->errors[form->field])
    detail = form->errors[form->field];
  if (field && !body.question && !detail) {
    (void)snprintf(label, sizeof(label), "%s%s", field->label,
                   field->required ? " *" : "");
    detail = label;
  }
  if (sl_dialog_presets(form))
    keys = "Enter send";
  else if (body.presets)
    keys = "h/l move · x choose · Tab answers";
  else if (field && sl_form_editing(form))
    keys = body.question ? "Enter send" : "Enter/Tab next";
  else if (field)
    keys = "h/l move · Space select · Tab next";
  else if (form && form->request->field_count)
    keys = "h/l move · x choose · Tab next";
  else
    keys = "h/l move · x choose";
  if (body.presets)
    header = available > 2 + (detail != NULL);
  if (header && sl_render_new_row_at(render, 0, 0) != 0)
    return -1;
  available -= render->count + 1 + (detail != NULL);
  if (body.presets) {
    /* Even a single-row viewport needs the selected answer. The cursor
     * pages it into view ahead of the inactive write-in editor. */
    if (available < 1 && body.selected < body.presets->option_count)
      available = 1;
    preset_rows = sl_dialog_preset_window(&body, width, available);
    if (preset_rows < 0)
      return -1;
    available -= preset_rows;
  }
  if (available > 3 && body.title) {
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_dialog_body_row(&body, &render->rows[render->count - 1], width) !=
            0 ||
        sl_dialog_line(render, "", "", 0) != 0)
      return -1;
    available -= 2;
  }
  while (available > 0 && (body.title || body.remaining)) {
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_dialog_body_row(&body, &render->rows[render->count - 1], width) != 0)
      return -1;
    --available;
  }
  overflow = body.title != NULL || body.remaining != 0 || body.option != 0;
  if (available > 0 && sl_dialog_line(render, "", "", 0) != 0)
    return -1;
  while (preset_rows-- > 0 && body.option < body.presets->option_count) {
    if (body.option == body.selected && !body.offset)
      render->preset_cursor = render->count + 1;
    if (sl_render_new_row_at(render, 0, 0) ||
        sl_dialog_preset_row(&body, &render->rows[render->count - 1], width, 0))
      return -1;
  }
  if (body.presets && body.option < body.presets->option_count)
    overflow = 1;
  if (form)
    form->overflow = overflow;
  else
    impl->prompt_queue.approval_overflow = overflow;
  if (detail && render->count + 1 < sl_terminal_height(impl) - 2 &&
      sl_dialog_line(render, detail, body.heading_style, width > 2 ? 2 : 0) !=
          0)
    return -1;
  return header ? sl_dialog_keys(impl, &render->rows[0], keys, width, overflow)
                : 0;
}

typedef struct {
  sl_dialog_text_t body;
  sl_row_t row;
  int width, started;
} sl_dialog_export_t;

static int sl_dialog_export_row(sl_t *self, void *context, const char **bytes,
                                size_t *length) {
  sl_dialog_export_t *preview = context;
  (void)self;
  if (!preview->started) {
    preview->started = 1;
    *bytes = "\n";
    *length = 1;
    return SL_OK;
  }
  free(preview->row.text);
  memset(&preview->row, 0, sizeof(preview->row));
  *length = 0;
  if (preview->body.title || preview->body.remaining) {
    if (sl_dialog_body_row(&preview->body, &preview->row, preview->width))
      return SL_ERROR_NOMEM;
  } else if (preview->body.presets &&
             preview->body.option < preview->body.presets->option_count) {
    if (sl_dialog_preset_row(&preview->body, &preview->row, preview->width, 1))
      return SL_ERROR_NOMEM;
  } else
    return SL_OK;
  if (sl_dialog_fill(&preview->row, preview->width) ||
      sl_row_append(&preview->row, "\n", 1))
    return SL_ERROR_NOMEM;
  *bytes = preview->row.text;
  *length = preview->row.len;
  return SL_OK;
}

static int sl_show_review_overflow(sl_t *self) {
  enum { line_wait_ms = 500 };
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  sl_dialog_export_t preview;
  char *question = NULL;
  int status;
  if (impl->form ? !impl->form->overflow || impl->form->overflow_written
                 : !sl_queue_reviewing(impl) || !queue->approval_overflow ||
                       queue->approval_preview_id == queue->approval_id)
    return SL_OK;
  if (sl_transcript_visible(self) || impl->output_pending_len ||
      (impl->output_surface && !sl_surface_complete(impl->output_surface)))
    return SL_OK;
  if (sl_surface_is_native(impl->output_surface) &&
      sl_surface_native_line_open(impl->output_surface)) {
    int64_t now = sl_queue_display_now();
    if (now >= 0) {
      if (!impl->form_preview_deadline)
        impl->form_preview_deadline = now + line_wait_ms;
      if (now < impl->form_preview_deadline)
        return SL_OK;
    }
  }
  impl->form_preview_deadline = 0;
  memset(&preview, 0, sizeof(preview));
  preview.width = sl_terminal_width(impl);
  if (sl_dialog_text_init(impl, &preview.body, preview.width) != 0)
    return SL_ERROR_NOMEM;
  /* The output writer may repaint after a resize. Keep the question's
   * current rendering alive while a repaint replaces its width cache. */
  if (impl->form && impl->form->question_text) {
    question = sl_strdup(preview.body.text);
    if (!question)
      return SL_ERROR_NOMEM;
    preview.body.text = question;
  }
  if (impl->output_stream_active) {
    for (;;) {
      const char *bytes;
      size_t length;
      status = sl_dialog_export_row(self, &preview, &bytes, &length);
      if (status != SL_OK || !length)
        break;
      status = sl_output_stream_write(self, bytes, length);
      if (status != SL_OK)
        break;
    }
  } else
    status = sl_print_above(self, sl_dialog_export_row, &preview);
  free(preview.row.text);
  free(question);
  if (status == SL_OK) {
    if (impl->form)
      impl->form->overflow_written = 1;
    else
      queue->approval_preview_id = queue->approval_id;
  }
  return status;
}

static const char *sl_dialog_option(const sl_form_field_t *field, size_t index,
                                    const char **value) {
  if (!index) {
    *value = "";
    return "Unset";
  }
  if (field->type == SL_FORM_BOOLEAN) {
    *value = index == 1 ? "true" : "false";
    return index == 1 ? "True" : "False";
  }
  *value = field->options[index - 1].id;
  return field->options[index - 1].label;
}

static int sl_render_dialog_buttons(sl_impl_t *impl, sl_row_t *row, int width) {
  static const sl_form_action_t queue_actions[] = {
      {"approve", "Approve", SL_FORM_COLLECT},
      {"reject", "Reject", SL_FORM_DECLINE}};
  sl_form_live_t *form = impl->form;
  const sl_form_field_t *field = sl_dialog_field(form);
  size_t count = 2, i, active = (size_t)impl->prompt_queue.approval_reject;
  int total = 0;
  char body_style[48], focus_style[48];
  if (sl_dialog_body_style(impl, body_style, sizeof(body_style)) != 0 ||
      sl_dialog_accent(impl, SL_THEME_COLOR_PROMPT, focus_style,
                       sizeof(focus_style)) != 0)
    return -1;
  if (field) {
    count = field->type == SL_FORM_BOOLEAN ? 3 : field->option_count + 1;
    active = form->option;
  } else if (form) {
    count = form->button_count;
    active = form->focus - form->request->field_count - 1;
  }
  for (i = 0; i < count; ++i) {
    const char *value;
    const char *label = field  ? sl_dialog_option(field, i, &value)
                        : form ? form->buttons[i]->label
                               : queue_actions[i].label;
    total += sl_text_width(label, strlen(label)) + (field ? 8 : 6);
  }
  for (i = total - 2 > width - row->cols ? active : 0;
       i < count && row->cols < width; ++i) {
    const char *value, *label, *opening = "[ ";
    int available, cells;
    label = field  ? sl_dialog_option(field, i, &value)
            : form ? form->buttons[i]->label
                   : queue_actions[i].label;
    if (field &&
        (*value ? sl_form_contains_option(form->values[form->field], value)
                : !*form->values[form->field]))
      opening = "[x ";
    available = width - row->cols;
    cells = sl_text_width(label, strlen(label)) + (int)strlen(opening) + 2;
    if (i > active && cells > available)
      break;
    if (available < (int)strlen(opening) + 3) {
      if (i == active)
        return sl_queue_row_append_preview(row, label, available, focus_style);
      break;
    }
    if (i == active &&
        (sl_row_append(row, sl_dialog_selection,
                       sizeof(sl_dialog_selection) - 1) != 0 ||
         sl_row_append(row, focus_style, strlen(focus_style)) != 0 ||
         sl_row_append(row, "\033[1m", 4) != 0))
      return -1;
    if (sl_row_append_cells(row, opening, strlen(opening),
                            (int)strlen(opening)) != 0 ||
        sl_queue_row_append_preview(
            row, label, available - (int)strlen(opening) - 2, "") != 0 ||
        sl_row_append_cells(row, " ]", 2, 2) != 0 ||
        sl_row_append(row, "\033[22m", 5) != 0 ||
        sl_dialog_row_style(row, body_style, 0) != 0)
      return -1;
    if (width - row->cols < 3)
      break;
    if (i + 1 < count && sl_row_append_cells(row, "  ", 2, 2) != 0)
      return -1;
  }
  return 0;
}

static const char *sl_prompt_theme_style(sl_prompt_theme_t theme) {
  if (theme == SL_PROMPT_THEME_DEFAULT)
    return "\033[1;97m";
  if (theme == SL_PROMPT_THEME_ACCENT)
    return "\033[1;36m";
  if (theme == SL_PROMPT_THEME_DRACULA)
    return "\033[38;2;98;114;164m";
  if (theme == SL_PROMPT_THEME_GRUVBOX)
    return "\033[1;38;2;184;187;38m";
  if (theme == SL_PROMPT_THEME_MONOCHROME)
    return "\033[1;38;2;168;118;40m";
  if (theme == SL_PROMPT_THEME_MONOGREEN)
    return "\033[1;38;2;22;122;31m";
  if (theme == SL_PROMPT_THEME_OUTRUN)
    return "\033[38;2;78;69;99m";
  if (theme == SL_PROMPT_THEME_RICED)
    return "\033[1;38;2;255;255;255m";
  if (theme == SL_PROMPT_THEME_SYNTHWAVE)
    return "\033[1;38;2;255;126;219m";
  return "";
}

static int sl_prompt_input_style(const sl_impl_t *impl, char *style,
                                 size_t style_cap) {
  const sl_theme_palette_t *palette;
  if (!impl || !style || style_cap == 0)
    return -1;
  palette = sl_theme_palette(impl->prompt_theme);
  if (!palette || (palette->input.red == 0 && palette->input.green == 0 &&
                   palette->input.blue == 0)) {
    style[0] = '\0';
    return 0;
  }
  return sl_rgb_style(style, style_cap, palette->input, palette->input_bold);
}

static int sl_render_new_input_row(sl_render_t *render, int indent,
                                   size_t start) {
  return sl_render_new_row_at(render, start, indent);
}

static int sl_row_append_styled(sl_row_t *row, const char *text,
                                const char *style) {
  const char *reset;
  if (!row || !text)
    return -1;
  reset = style && style[0] != '\0' ? "\033[0m" : "";
  return sl_row_append(row, style ? style : "", style ? strlen(style) : 0) ||
                 sl_row_append_cells(row, text, strlen(text),
                                     sl_text_width(text, strlen(text))) ||
                 sl_row_append(row, reset, strlen(reset))
             ? -1
             : 0;
}

static int sl_statusline_spinner_advance(sl_statusline_t *statusline) {
  struct timeval now;
  long elapsed_ms;
  if (!statusline || !statusline->spinner || !statusline->busy)
    return 0;
  if (gettimeofday(&now, NULL) != 0)
    return 0;
  if (!statusline->spinner_time_valid) {
    statusline->spinner_time = now;
    statusline->spinner_time_valid = 1;
    return 1;
  }
  elapsed_ms = (long)(now.tv_sec - statusline->spinner_time.tv_sec) * 1000L +
               (long)(now.tv_usec - statusline->spinner_time.tv_usec) / 1000L;
  if (elapsed_ms < 500L)
    return 0;
  statusline->spinner_frame = (statusline->spinner_frame + 1) % 4;
  statusline->spinner_time = now;
  return 1;
}

static int sl_statusline_append_wrapped(sl_render_t *render, int width,
                                        int *col, const char *text,
                                        const char *style, int indent) {
  size_t pos;
  size_t len;
  const char *reset;
  if (!render || !col || !text || width < 1)
    return -1;
  len = strlen(text);
  if (len == 0)
    return 0;
  reset = style && style[0] != '\0' ? "\033[0m" : "";
  if (sl_row_append(&render->rows[render->count - 1], style ? style : "",
                    style ? strlen(style) : 0) != 0)
    return -1;
  pos = 0;
  while (pos < len) {
    int cells;
    size_t n;
    n = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (n == 0) {
      n = 1;
      cells = 1;
    }
    if (cells > width - *col && *col > 0) {
      if (sl_row_append(&render->rows[render->count - 1], reset,
                        strlen(reset)) != 0 ||
          sl_render_new_row_at(render, 0, 0) != 0)
        return -1;
      *col = 0;
      if (indent > 0 && cells <= width - indent) {
        if (sl_row_append_cells(&render->rows[render->count - 1], "  ",
                                (size_t)indent, indent) != 0)
          return -1;
        *col = indent;
      }
      if (sl_row_append(&render->rows[render->count - 1], style ? style : "",
                        style ? strlen(style) : 0) != 0)
        return -1;
    }
    if (cells > width - *col) {
      pos += n;
      continue;
    }
    if (sl_row_append_cells(&render->rows[render->count - 1], text + pos, n,
                            cells) != 0)
      return -1;
    *col += cells;
    pos += n;
  }
  return sl_row_append(&render->rows[render->count - 1], reset, strlen(reset));
}

static int sl_render_append_statusline(sl_t *self, sl_render_t *render,
                                       int width) {
  static const char spinner_frames[] = "/-\\|";
  static const sl_rgb_t busy_colour = {255, 51, 51};
  static const sl_rgb_t idle_colour = {57, 255, 20};
  sl_impl_t *impl;
  sl_statusline_t *statusline;
  const sl_theme_palette_t *palette;
  const char *default_style;
  char marker[3];
  char style[32];
  int col;
  int marker_width;
  int have_element;
  size_t i;
  impl = sl_impl(self);
  if (!impl || !render || !impl->statusline.enabled)
    return 0;
  statusline = &impl->statusline;
  palette = sl_theme_palette(impl->prompt_theme);
  if (sl_render_new_row_at(render, 0, 0) != 0)
    return -1;
  if (statusline->spinner && statusline->busy) {
    (void)sl_statusline_spinner_advance(statusline);
    marker[0] = spinner_frames[statusline->spinner_frame];
    marker[1] = ' ';
    marker[2] = '\0';
    marker_width = 2;
  } else if (statusline->busy) {
    marker[0] = 'x';
    marker[1] = ' ';
    marker[2] = '\0';
    marker_width = 2;
  } else {
    marker[0] = statusline->idle_marker ? statusline->idle_marker : ' ';
    marker[1] = ' ';
    marker[2] = '\0';
    marker_width = 2;
  }
  if (marker_width > width)
    marker_width = width;
  marker[marker_width] = '\0';
  default_style = NULL;
  if (impl->prompt_theme == SL_PROMPT_THEME_DEFAULT &&
      (statusline->busy || statusline->idle_marker != '\0')) {
    default_style = statusline->busy ? "\033[31m" : "\033[32m";
  }
  if (default_style) {
    if (sl_row_append_styled(&render->rows[render->count - 1], marker,
                             default_style) != 0)
      return -1;
  } else if ((statusline->busy || statusline->idle_marker != '\0') && palette &&
             impl->prompt_theme != SL_PROMPT_THEME_PLAIN) {
    sl_rgb_t colour;
    colour = statusline->busy ? busy_colour : idle_colour;
    if (sl_rgb_style(style, sizeof(style), colour, 0) != 0 ||
        sl_row_append_styled(&render->rows[render->count - 1], marker, style) !=
            0)
      return -1;
  } else if (marker_width > 0 &&
             sl_row_append_cells(&render->rows[render->count - 1], marker,
                                 (size_t)marker_width, marker_width) != 0) {
    return -1;
  }
  col = marker_width;
  have_element = 0;
  for (i = 0; i < statusline->count; i++) {
    const char *element;
    int element_width;
    int indent;
    element = statusline->elements[i];
    if (!element || element[0] == '\0')
      continue;
    element_width = sl_text_width(element, strlen(element));
    indent = marker_width > 0 && width > 2 ? 2 : 0;
    if ((have_element && element_width + 3 > width - col) ||
        (!have_element && element_width > width - col)) {
      if (sl_render_new_row_at(render, 0, 0) != 0 ||
          (indent > 0 &&
           sl_row_append_cells(&render->rows[render->count - 1], "  ",
                               (size_t)indent, indent) != 0))
        return -1;
      col = indent;
      have_element = 0;
    }
    if (have_element) {
      if (impl->prompt_theme == SL_PROMPT_THEME_DEFAULT) {
        if (sl_row_append_styled(&render->rows[render->count - 1], " : ",
                                 "\033[90m") != 0)
          return -1;
      } else if (palette && impl->prompt_theme != SL_PROMPT_THEME_PLAIN) {
        if (sl_rgb_style(style, sizeof(style), palette->separator, 0) != 0 ||
            sl_row_append_styled(&render->rows[render->count - 1], " : ",
                                 style) != 0)
          return -1;
      } else if (sl_row_append_cells(&render->rows[render->count - 1], " : ", 3,
                                     3) != 0) {
        return -1;
      }
      col += 3;
    }
    if (impl->prompt_theme != SL_PROMPT_THEME_PLAIN) {
      sl_theme_color_t color =
          (sl_theme_color_t)(SL_THEME_COLOR_ELEMENT_0 +
                             (statusline->start_element + i) % 8);
      if (sl_theme_color_style(impl->prompt_theme, color, 0, style,
                               sizeof(style)) != 0 ||
          sl_statusline_append_wrapped(render, width, &col, element, style,
                                       indent) != 0)
        return -1;
    } else if (sl_statusline_append_wrapped(render, width, &col, element, "",
                                            indent) != 0) {
      return -1;
    }
    have_element = 1;
  }
  return 0;
}

static int sl_theme_color_style(sl_prompt_theme_t theme, sl_theme_color_t color,
                                int italic, char *style, size_t size) {
  static const int ansi_elements[] = {36, 33, 35, 34, 32, 31, 37, 97};
  const sl_theme_palette_t *palette;
  const sl_rgb_t *rgb;
  int ansi;
  int dim;
  int n;
  palette = sl_theme_palette(theme);
  if (color == SL_THEME_COLOR_QUEUE)
    color = SL_THEME_COLOR_ELEMENT_3;
  if (theme == SL_PROMPT_THEME_DEFAULT || theme == SL_PROMPT_THEME_PLAIN) {
    dim = color == SL_THEME_COLOR_MUTED;
    if (color == SL_THEME_COLOR_MUTED || color == SL_THEME_COLOR_SECONDARY)
      ansi = 90;
    else if (color == SL_THEME_COLOR_PROMPT || color == SL_THEME_COLOR_INPUT)
      ansi = 97;
    else
      ansi = ansi_elements[color - SL_THEME_COLOR_ELEMENT_0];
    n = snprintf(style, size, "\033[%s%s%dm", italic ? "3;" : "",
                 dim ? "2;" : "", ansi);
  } else {
    if (color == SL_THEME_COLOR_MUTED)
      rgb = &palette->separator;
    else if (color == SL_THEME_COLOR_SECONDARY)
      rgb = &palette->secondary;
    else if (color == SL_THEME_COLOR_PROMPT)
      rgb = &palette->prompt;
    else if (color == SL_THEME_COLOR_INPUT)
      rgb = &palette->input;
    else
      rgb = &palette->elements[color - SL_THEME_COLOR_ELEMENT_0];
    n = snprintf(style, size, "\033[%s38;2;%u;%u;%um", italic ? "3;" : "",
                 (unsigned int)rgb->red, (unsigned int)rgb->green,
                 (unsigned int)rgb->blue);
  }
  return n > 0 && (size_t)n < size ? 0 : -1;
}

static int sl_status_message_append_part(sl_row_t *row, const char *text,
                                         int width, const char *style) {
  size_t pos;
  size_t len;
  if (sl_row_append(row, style, strlen(style)) != 0)
    return -1;
  len = strlen(text);
  pos = 0;
  while (pos < len) {
    int cells;
    size_t n;
    n = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (n == 0 || (cells > 0 && row->cols + cells > width))
      break;
    if (sl_row_append_cells(row, text + pos, n, cells) != 0)
      return -1;
    pos += n;
  }
  return sl_row_append(row, "\033[0m", 4);
}

static int sl_status_message_new_row(sl_render_t *render, int indent,
                                     const char *style) {
  if (sl_row_append(&render->rows[render->count - 1], "\033[0m", 4) != 0 ||
      sl_render_new_indented_row(render, indent, 0) != 0)
    return -1;
  return sl_row_append(&render->rows[render->count - 1], style, strlen(style));
}

static int sl_status_message_append_wrapped(sl_render_t *render,
                                            const char *text, int width,
                                            int indent, const char *style) {
  size_t pos;
  size_t len;
  size_t word_end;
  sl_row_t *row;
  len = strlen(text);
  pos = 0;
  word_end = 0;
  row = &render->rows[render->count - 1];
  if (row->cols >= width && len > 0) {
    if (sl_render_new_indented_row(render, indent, 0) != 0)
      return -1;
    row = &render->rows[render->count - 1];
  }
  if (sl_row_append(row, style, strlen(style)) != 0)
    return -1;
  while (pos < len) {
    size_t n;
    int cells;
    row = &render->rows[render->count - 1];
    if (text[pos] == ' ') {
      size_t spaces;
      size_t next_word;
      int next_width;
      spaces = 0;
      while (pos + spaces < len && text[pos + spaces] == ' ')
        spaces++;
      next_word = sl_next_word_len(text, len, pos + spaces);
      next_width = sl_word_width(text, len, pos + spaces, next_word);
      if ((next_word > 0 && next_width <= width - indent &&
           spaces + (size_t)next_width > (size_t)(width - row->cols)) ||
          spaces > (size_t)(width - row->cols)) {
        pos += spaces;
        if (pos < len && sl_status_message_new_row(render, indent, style) != 0)
          return -1;
        continue;
      }
      if (sl_row_append_cells(row, text + pos, spaces, (int)spaces) != 0)
        return -1;
      pos += spaces;
      continue;
    }
    if (sl_word_byte(text[pos]) && pos >= word_end) {
      size_t word_len;
      int word_width;
      word_len = sl_next_word_len(text, len, pos);
      word_end = pos + word_len;
      word_width = sl_word_width(text, len, pos, word_len);
      if (row->cols > indent && word_width <= width - indent &&
          row->cols + word_width > width) {
        if (sl_status_message_new_row(render, indent, style) != 0)
          return -1;
        row = &render->rows[render->count - 1];
      }
    }
    n = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (n == 0)
      return -1;
    if (cells > width) {
      if (row->cols >= width) {
        if (sl_status_message_new_row(render, indent, style) != 0)
          return -1;
        row = &render->rows[render->count - 1];
      }
      if (sl_row_append_cells(row, "?", 1, 1) != 0)
        return -1;
      pos += n;
      continue;
    }
    if (row->cols + cells > width) {
      if (sl_status_message_new_row(render, indent, style) != 0)
        return -1;
      row = &render->rows[render->count - 1];
    }
    if (cells > width - row->cols)
      return -1;
    if (sl_row_append_cells(row, text + pos, n, cells) != 0)
      return -1;
    pos += n;
  }
  return sl_row_append(&render->rows[render->count - 1], "\033[0m", 4);
}

static int sl_render_append_status_message(sl_t *self, sl_render_t *render,
                                           int width) {
  sl_impl_t *impl;
  sl_row_t *row;
  char prefix_style[48];
  char text_style[48];
  const char *prefix;
  const char *controls = NULL;
  char pending[96];
  int status_width = width;
  int indent;
  impl = sl_impl(self);
  if (!impl)
    return 0;
  if (impl->forms) {
    const sl_form_live_t *form;
    unsigned long count = 0;
    for (form = impl->forms; form; form = form->next)
      ++count;
    (void)snprintf(pending, sizeof(pending), "%lu pending · Alt+A review",
                   count);
    controls = pending;
  }
  if ((!impl->status_message || !*impl->status_message) && !controls)
    return 0;
  if (sl_render_new_row_at(render, 0, 0) != 0)
    return -1;
  if (sl_theme_color_style(impl->prompt_theme,
                           impl->status_message_prefix_color, 0, prefix_style,
                           sizeof(prefix_style)) != 0 ||
      sl_theme_color_style(impl->prompt_theme, impl->status_message_text_color,
                           1, text_style, sizeof(text_style)) != 0)
    return -1;
  row = &render->rows[render->count - 1];
  prefix = impl->status_message_prefix ? impl->status_message_prefix : "! ";
  if (controls) {
    int hint_width = sl_text_width(controls, strlen(controls));
    if (hint_width >= width)
      controls = "Alt+A review";
    status_width = width - sl_text_width(controls, strlen(controls)) - 2;
    if (impl->status_message && *impl->status_message && status_width > 8) {
      if (sl_status_message_append_part(row, prefix, status_width,
                                        prefix_style) != 0 ||
          sl_queue_row_append_preview(row, impl->status_message,
                                      status_width - row->cols,
                                      text_style) != 0 ||
          sl_row_append_cells(row, "  ", 2, 2) != 0)
        return -1;
    }
    return sl_queue_row_append_preview(row, controls, width - row->cols,
                                       text_style);
  }
  if (sl_status_message_append_part(row, prefix, width, prefix_style) != 0)
    return -1;
  indent = sl_text_width(prefix, strlen(prefix));
  if (indent > width - 2)
    indent = width > 1 ? width - 2 : 0;
  return sl_status_message_append_wrapped(render, impl->status_message, width,
                                          indent, text_style);
}

static int sl_render_append_queue_panel(sl_t *self, sl_render_t *render,
                                        int width) {
  sl_impl_t *impl;
  sl_prompt_queue_t *queue;
  const char *style;
  char queue_style[32];
  int i;
  int shown;
  int remaining;
  int held;
  int approval;
  int focused;
  char summary[64];
  char backend_notice[192];
  const char *approval_notice;
  int64_t now;
  impl = sl_impl(self);
  if (!impl || !render)
    return 0;
  if (!sl_prompt_queue_enabled(impl))
    return 0;
  queue = &impl->prompt_queue;
  now = sl_queue_display_now();
  style = "";
  if (impl->prompt_theme != SL_PROMPT_THEME_PLAIN) {
    if (sl_theme_color_style(impl->prompt_theme, SL_THEME_COLOR_QUEUE, 0,
                             queue_style, sizeof(queue_style)) != 0)
      return -1;
    style = queue_style;
  }
  if (sl_backend_notice(impl, now, &render->queue_deadline,
                        &render->queue_visible, backend_notice,
                        sizeof(backend_notice))) {
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_queue_row_append_preview(&render->rows[render->count - 1],
                                    backend_notice, width, style) != 0)
      return -1;
  }
  approval_notice = sl_backend_approval_notice(impl);
  if (approval_notice &&
      sl_render_queue_text(render, approval_notice, width, "  ", style, 0) != 0)
    return -1;
  if (queue->len == 0 && !queue->editing.info.id)
    return 0;
  held = 0;
  for (i = 0; i < queue->len; i++)
    held += queue->items[i].info.held && !sl_backend_withdrawing(impl, i);
  (void)snprintf(summary, sizeof(summary), "%d %s", held,
                 held == 1 ? "approval" : "awaiting approval");
  approval = queue->approval_id && !sl_backend_required_recovery(impl)
                 ? sl_prompt_held_index(impl, queue->approval_id)
                 : -1;
  focused = queue->approval_focused &&
            sl_prompt_approval_index(impl, queue->approval_id) >= 0;
  if (queue->editing.info.id) {
    char editing[64];
    const char *heading =
        queue->editing.info.held ? "H editing: approval required"
        : queue->editing.info.mode == SL_PROMPT_QUEUE_MODE_STEER ? "S editing"
                                                                 : "Q editing";
    (void)snprintf(editing, sizeof(editing), "%s / Alt-N discard%s", heading,
                   queue->keys.submit_or_promote_newest == SL_KEY_ALT_ENTER
                       ? " / Alt-RET send"
                       : "");
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_queue_row_append_preview(&render->rows[render->count - 1], editing,
                                    width, style) != 0)
      return -1;
    render->queue_visible = 1;
  }
  if (held && approval < 0) {
    if (sl_render_queue_text(render, summary, width, "  ", style, 0) != 0)
      return -1;
    render->queue_visible = 1;
  }
  shown = 0;
  remaining = 0;
  for (i = 0; i < queue->len; i++) {
    char prefix[32];
    char number[24];
    const char *entry_prefix;
    int prefix_width;
    sl_row_t *row;
    if (queue->items[i].info.held || sl_backend_withdrawing(impl, i))
      continue;
    if (!sl_queue_display_ready(impl, queue->items[i].display_started, now,
                                &render->queue_deadline))
      continue;
    render->queue_visible = 1;
    if (shown >= queue->preview_entries) {
      remaining++;
      continue;
    }
    shown++;
    if (sl_render_new_row_at(render, 0, 0) != 0)
      return -1;
    row = &render->rows[render->count - 1];
    (void)snprintf(number, sizeof(number), "%d. ", i + 1);
    entry_prefix =
        queue->items[i].info.mode == SL_PROMPT_QUEUE_MODE_STEER ? "S " : "Q ";
    (void)snprintf(prefix, sizeof(prefix), "%s%s", entry_prefix, number);
    if (sl_queue_row_append_preview(row, prefix, width, style) != 0)
      return -1;
    prefix_width = row->cols;
    if (sl_queue_row_append_preview(row, queue->items[i].text,
                                    width - prefix_width, style) != 0)
      return -1;
  }
  if (remaining) {
    char more[64];
    (void)snprintf(more, sizeof(more), "  ... %d more", remaining);
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_queue_row_append_preview(&render->rows[render->count - 1], more,
                                    width, style) != 0)
      return -1;
  }
  if (approval >= 0 && !sl_queue_reviewing(impl)) {
    char heading[192];
    (void)snprintf(
        heading, sizeof(heading), "%s / %s / Alt-E edit / %s:", summary,
        focused ? "Alt-Y approve / Alt-N reject" : "Alt-A focus",
        queue->items[approval].info.mode == SL_PROMPT_QUEUE_MODE_STEER
            ? "Steering"
            : "Queued");
    if (sl_render_queue_text(render, heading, width, "A ",
                             focused ? "\033[1;7m" : style, 0) != 0)
      return -1;
    if (sl_render_queue_text(render, queue->items[approval].text, width, "  ",
                             style, 3) != 0)
      return -1;
    render->queue_visible = 1;
  }
  return 0;
}

/* A hint is a view of the draft, never an edit or a queue operation. */
static int sl_current_completion(sl_impl_t *impl,
                                 sl_completion_match_t *match) {
  if (impl->completion.committed || impl->history_search_active ||
      impl->bracketed_paste ||
      !sl_completion_find(&impl->completion, impl->buf, impl->cursor, match))
    return 0;
  return match->count > 1 ||
         match->list->items[match->first].length >
             impl->cursor - match->start ||
         (impl->cursor < impl->len &&
          !sl_completion_space((unsigned char)impl->buf[impl->cursor - 1]) &&
          !sl_completion_space((unsigned char)impl->buf[impl->cursor]));
}

static int sl_render_project_input(sl_t *self, sl_render_t *render) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_match_t match;
  const sl_completion_item_t *item;
  size_t prefix, overlap = 0, length, at;
  if (sl_form_editing(impl->form) || sl_dialog_presets(impl->form)) {
    sl_form_live_t *form = impl->form;
    render->input = form->values[form->field];
    render->input_len = strlen(render->input);
    render->input_cursor = form->cursor;
    return 0;
  }
  if (impl->form || sl_queue_reviewing(impl)) {
    render->input = "";
    return 0;
  }
  render->input = impl->buf;
  render->input_len = impl->len;
  render->input_cursor = impl->cursor;
  if (!impl->active_readline || impl->completion.cycle.original ||
      !sl_current_completion(impl, &match))
    return 0;
  item = &match.list->items[match.first];
  prefix = impl->cursor - match.start;
  while (prefix + overlap < item->length &&
         impl->cursor + overlap < impl->len &&
         item->text[prefix + overlap] == impl->buf[impl->cursor + overlap])
    ++overlap;
  /* Keep both UTF-8 values whole when their common bytes end mid-character. */
  while (overlap &&
         ((unsigned char)item->text[prefix + overlap] & 0xc0u) == 0x80u)
    --overlap;
  length = item->length - prefix - overlap;
  if (!length)
    return 0;
  if (length > (size_t)-1 - impl->len - 1)
    return -1;
  render->projected = malloc(impl->len + length + 1);
  if (!render->projected)
    return -1;
  at = impl->cursor + overlap;
  memcpy(render->projected, impl->buf, at);
  memcpy(render->projected + at, item->text + prefix + overlap, length);
  memcpy(render->projected + at + length, impl->buf + at, impl->len - at + 1);
  render->input = render->projected;
  render->input_len += length;
  render->ghost_start = at;
  render->ghost_end = at + length;
  /* A ghost combining mark/ZWJ can attach to the real prefix. Its whole glyph
   * owns one display caret, while the real byte cursor remains unchanged. */
  render->input_cursor = sl_utf8_clamp_cluster_boundary(
      render->input, render->input_len, impl->cursor);
  if (render->input_cursor < impl->cursor)
    render->input_cursor += sl_utf8_next_cluster_len(
        render->input, render->input_len, render->input_cursor);
  return 0;
}

/* Bounds describe cursor positions owned by this visual row, rather than
 * the content endpoint that can belong to the next soft-wrapped row. A row
 * filled only by a tab continuation may have no addressable position. */
static void sl_render_cursor(sl_render_t *render, size_t offset, int col,
                             size_t cursor) {
  sl_row_t *row = &render->rows[render->count - 1];
  if (!row->has_cursor) {
    row->start = offset;
    row->base_col = col;
    row->has_cursor = 1;
  }
  row->end = offset;
  if (offset == cursor) {
    render->cursor_row = render->count - 1;
    render->cursor_col = col;
  }
}

/* Input layout records source spans and cursor positions only. Formatting
 * text is allocated later for visible rows, including partial tab cells. */
static void sl_render_input_span(sl_render_t *render, size_t at, size_t len,
                                 int cells, int tab) {
  sl_row_t *row = &render->rows[render->count - 1];
  if (row->text_first == row->text_end)
    row->text_first = at;
  if (tab) {
    if (at == row->text_first)
      row->leading_tab += cells;
    if (row->text_end != at + len)
      row->trailing_tab = 0;
    row->trailing_tab += cells;
  } else
    row->trailing_tab = 0;
  row->text_end = at + len;
  row->cols += cells;
}

static int sl_render_layout(sl_t *self, const char *prompt,
                            sl_render_t *render) {
  sl_impl_t *impl;
  const char *buf = render->input;
  size_t len = render->input_len, cursor = render->input_cursor;
  int width;
  int col;
  int prompt_width;
  int indent;
  size_t i;
  size_t space_end = 0;
  int space_word_width = 0;
  int space_has_word = 0;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  render->columns = sl_terminal_columns(impl);
  width = sl_wrap_width(impl, render->columns);
  if (width < 1)
    width = 1;
  render->width = width;
  render->dialog = impl->form || sl_queue_reviewing(impl);
  if (render->dialog) {
    if (sl_render_dialog(impl, render) != 0)
      return -1;
  } else if (sl_render_append_queue_panel(self, render, width) != 0 ||
             sl_render_append_status_message(self, render, width) != 0 ||
             sl_render_append_statusline(self, render, width) != 0)
    return -1;
  prompt = sl_review_editor_prompt(impl, prompt, render->width);
  /* A search query is persistent chrome, not part of the scrollable result.
   * Keeping it on one bounded row also handles a query as wide as the PTY. */
  if (!impl->form && impl->history_search_active && prompt) {
    if (sl_render_new_row_at(render, 0, 0) != 0 ||
        sl_queue_row_append_preview(
            &render->rows[render->count - 1], prompt, width,
            sl_prompt_theme_style(impl->prompt_theme)) != 0)
      return -1;
    prompt = "";
  }
  render->editor_first = render->count;
  prompt_width = prompt ? sl_text_width(prompt, strlen(prompt)) : 0;
  if (sl_render_new_row_at(render, 0, prompt_width) != 0)
    return -1;
  indent = prompt_width;
  if (indent >= width)
    indent = width > 1 ? width - 1 : 0;
  col = prompt_width;
  i = 0;
  while (i < len) {
    char ch;
    size_t char_len;
    int char_width;
    size_t lookahead = render->ghost_end && i < render->ghost_start
                           ? render->ghost_start
                           : len;
    ch = buf[i];
    char_len = sl_utf8_cluster_len_width(buf, len, i, &char_width);
    if (char_len == 0)
      char_len = 1;
    if (ch == '\n') {
      sl_render_cursor(render, i, col, cursor);
      if (sl_render_new_input_row(render, indent, i + 1) != 0)
        return -1;
      col = indent;
      i++;
      continue;
    }
    if (ch == ' ' && col > indent) {
      size_t spaces;
      int word_width;
      int avail;
      if (i >= space_end) {
        size_t word_len;
        space_end = i;
        while (space_end < lookahead && buf[space_end] == ' ')
          ++space_end;
        word_len = sl_next_word_len(buf, lookahead, space_end);
        space_has_word = word_len != 0;
        space_word_width =
            word_len ? sl_word_width(buf, lookahead, space_end, word_len) : 0;
      }
      spaces = space_end - i;
      word_width = space_word_width;
      avail = width - indent;
      if (avail < 1)
        avail = 1;
      if (space_has_word && word_width <= avail &&
          col + (int)spaces + word_width > width) {
        if (sl_render_new_input_row(render, indent, i + spaces) != 0)
          return -1;
        col = indent;
        if (cursor >= i && cursor <= i + spaces) {
          render->cursor_row = render->count - 1;
          render->cursor_col = col;
        }
        i += spaces;
        continue;
      }
    }
    if (sl_word_byte(ch) && (i == 0 || !sl_word_byte(buf[i - 1])) &&
        col > indent) {
      size_t word_len;
      int word_width;
      int avail;
      word_len = sl_next_word_len(buf, lookahead, i);
      word_width = sl_word_width(buf, lookahead, i, word_len);
      avail = width - indent;
      if (avail < 1)
        avail = 1;
      if (word_width <= avail && col + word_width > width) {
        if (sl_render_new_input_row(render, indent, i) != 0)
          return -1;
        col = indent;
      }
    }
    if (col >= width || (char_width > 0 && col + char_width > width)) {
      if (sl_render_new_input_row(render, indent, i) != 0)
        return -1;
      col = indent;
    }
    sl_render_cursor(render, i, col, cursor);
    if (ch == '\t') {
      int spaces;
      spaces = 8 - (col % 8);
      while (spaces-- > 0) {
        if (col >= width) {
          if (sl_render_new_input_row(render, indent, i) != 0)
            return -1;
          col = indent;
        }
        sl_render_input_span(render, i, 1, 1, 1);
        col++;
      }
    } else {
      sl_render_input_span(render, i, char_len, char_width, 0);
      col += char_width;
    }
    i += char_len;
  }
  if (col < width || cursor == len) {
    if (col >= width) {
      if (sl_render_new_input_row(render, indent, len) != 0)
        return -1;
      col = indent;
    }
    sl_render_cursor(render, len, col, cursor);
  }
  return 0;
}

static int sl_render_build(sl_t *self, const char *prompt,
                           sl_render_t *render) {
  if (sl_render_init(self, render) != 0 ||
      sl_render_project_input(self, render) != 0)
    return -1;
  return sl_render_layout(self, prompt, render);
}

static size_t sl_cursor_for_render_col(sl_render_t *render, int row_index,
                                       int target_col, const char *buf) {
  sl_row_t *row;
  size_t pos;
  int col;
  if (row_index < 0 || row_index >= render->count)
    return 0;
  row = &render->rows[row_index];
  if (target_col <= row->base_col)
    return row->start;
  col = row->base_col;
  pos = row->start;
  while (pos < row->end) {
    int width;
    size_t char_len;
    if (buf[pos] == '\t') {
      width = 8 - (col % 8);
      char_len = 1;
    } else {
      char_len = sl_utf8_cluster_len_width(buf, row->end, pos, &width);
    }
    if (col + width > target_col)
      return pos;
    col += width;
    if (char_len == 0)
      char_len = 1;
    pos += char_len;
  }
  return row->end;
}

static int sl_move_visual(sl_t *self, const char *prompt, int direction) {
  sl_impl_t *impl;
  sl_render_t render;
  int target_row;
  int eof_row;
  size_t target;
  impl = sl_impl(self);
  if (!impl)
    return 0;
  /* Ghost rows are not editable positions. Navigate the real draft using the
   * same layout engine, then project the new cursor for the visible frame. */
  (void)sl_render_init(self, &render);
  render.input = impl->buf;
  render.input_len = impl->len;
  render.input_cursor = impl->cursor;
  if (sl_render_layout(self, prompt, &render) != 0) {
    sl_render_free(&render);
    return 0;
  }
  target_row = render.cursor_row + direction;
  while (target_row >= render.editor_first && target_row < render.count &&
         !render.rows[target_row].has_cursor)
    target_row += direction;
  /* A full final row paints its EOF continuation only while the cursor is
   * there. Navigation may reach it without reserving an extra painted row. */
  eof_row = direction > 0 && target_row == render.count &&
            render.rows[render.count - 1].cols >= render.width &&
            render.rows[render.count - 1].end < impl->len;
  if (!eof_row &&
      (target_row < render.editor_first || target_row >= render.count)) {
    sl_render_free(&render);
    return 0;
  }
  if (!impl->preferred_column_valid ||
      impl->preferred_column_width != render.width) {
    impl->preferred_column = render.cursor_col;
    impl->preferred_column_width = render.width;
    impl->preferred_column_valid = 1;
  }
  target = eof_row
               ? impl->len
               : sl_cursor_for_render_col(&render, target_row,
                                          impl->preferred_column, impl->buf);
  sl_render_free(&render);
  if (target == impl->cursor)
    return 0;
  impl->cursor = target;
  return 1;
}

/* Reserve only the rows in the current frame, leaving two output rows. */
static int sl_native_prompt_height(sl_impl_t *impl, const sl_render_t *render) {
  int rows = render->count;
  int limit = sl_terminal_height(impl) - 2;
  if (rows > limit)
    rows = limit;
  return rows > 0 ? rows : 1;
}

/* Page the editor within its space while retaining the queue/status panel. */
static void sl_render_page_editor(sl_impl_t *impl, sl_render_t *render) {
  int rows, first, i, available;
  int height = sl_terminal_height(impl);
  int count = render->count - render->editor_first;
  rows = height / 2;
  available = height - render->editor_first;
  if (impl->output_stream_active || sl_surface_is_native(impl->output_surface))
    available -= 2;
  if (rows > available)
    rows = available;
  if (rows < 1)
    rows = 1;
  if (rows > count)
    rows = count;
  first = impl->editor_view_first;
  if (first > count - rows)
    first = count - rows;
  if (first > render->cursor_row - render->editor_first)
    first = render->cursor_row - render->editor_first;
  if (first + rows <= render->cursor_row - render->editor_first)
    first = render->cursor_row - render->editor_first - rows + 1;
  impl->editor_view_first = first;
  render->editor_offset = first;
  first += render->editor_first;
  for (i = render->editor_first; i < first; i++)
    free(render->rows[i].text);
  for (i = first + rows; i < render->count; i++)
    free(render->rows[i].text);
  memmove(render->rows + render->editor_first, render->rows + first,
          (size_t)rows * sizeof(*render->rows));
  render->cursor_row -= first - render->editor_first;
  render->count = render->editor_first + rows;
}

/* Materialize only the selected input viewport. Layout/navigation retain byte
 * positions, never hidden display strings or any producer transcript. */
static int sl_render_paint_editor(sl_t *self, const char *prompt,
                                  sl_render_t *render) {
  sl_impl_t *impl = sl_impl(self);
  char input_style[32];
  char dialog_input[48], question_prompt[48];
  const char *prompt_style = sl_prompt_theme_style(impl->prompt_theme);
  int modal = render->dialog;
  const char *background = modal ? sl_dialog_background : "";
  int presets = sl_dialog_presets(impl->form);
  int buttons = (impl->form && !presets && !sl_form_editing(impl->form)) ||
                sl_queue_reviewing(impl);
  int i;
  prompt = sl_review_editor_prompt(impl, prompt, render->width);
  if (render->preset_cursor) {
    render->cursor_row = render->preset_cursor - 1;
    render->cursor_col = render->width >= 10 ? 3 : 0;
  }
  if (!impl->form && impl->history_search_active)
    prompt = "";
  if (sl_prompt_input_style(impl, input_style, sizeof(input_style)) != 0)
    return -1;
  if (modal &&
      sl_dialog_body_style(impl, dialog_input, sizeof(dialog_input)) != 0)
    return -1;
  if (modal && prompt && !strncmp(prompt, "? ", 2)) {
    if (sl_dialog_accent(impl, SL_THEME_COLOR_ELEMENT_0, question_prompt,
                         sizeof(question_prompt)) != 0)
      return -1;
    prompt_style = question_prompt;
  }
  for (i = render->editor_first; i < render->count; ++i) {
    sl_row_t *row = &render->rows[i];
    int indent = row->cols;
    size_t pos = row->text_first;
    int dim = 0;
    /* The layout's initial column is independent of cursor ownership (a
     * continuation of a tab may have no addressable cursor position). */
    int base = prompt ? sl_text_width(prompt, strlen(prompt)) : 0;
    int initial = i == render->editor_first &&
                  (!render->editor_offset || base < render->width);
    if (!initial && base >= render->width)
      base = render->width > 1 ? render->width - 1 : 0;
    row->cols = 0;
    if (sl_row_append(row, background, strlen(background)) != 0)
      return -1;
    if (initial) {
      if (sl_row_append_styled(row, prompt ? prompt : "", prompt_style) != 0)
        return -1;
    } else {
      while (base-- > 0)
        if (sl_row_append_cells(row, " ", 1, 1) != 0)
          return -1;
    }
    if (sl_row_append(row, background, strlen(background)) != 0)
      return -1;
    if (modal && sl_row_append(row, dialog_input, strlen(dialog_input)) != 0)
      return -1;
    if (presets && !render->input_len)
      return sl_queue_row_append_preview(row, "Other…",
                                         render->width - row->cols, "");
    if (buttons)
      return sl_render_dialog_buttons(impl, row, render->width);
    if (sl_row_append(row, input_style, strlen(input_style)) != 0)
      return -1;
    while (pos < row->text_end) {
      int cells;
      size_t n;
      int ghost = render->ghost_end && pos >= render->ghost_start &&
                  pos < render->ghost_end;
      if (ghost != dim) {
        if (sl_row_append(row, ghost ? "\033[2m" : "\033[0m", 4) != 0 ||
            (!ghost &&
             sl_row_append(row, input_style, strlen(input_style)) != 0))
          return -1;
        dim = ghost;
      }
      if (render->input[pos] == '\t') {
        cells = pos == row->text_first     ? row->leading_tab
                : pos + 1 == row->text_end ? row->trailing_tab
                                           : 8 - row->cols % 8;
        while (cells-- > 0)
          if (sl_row_append_cells(row, " ", 1, 1) != 0)
            return -1;
        ++pos;
      } else {
        n = sl_utf8_cluster_len_width(render->input, row->text_end, pos,
                                      &cells);
        if (!n)
          n = 1;
        if (sl_row_append_cells(row, render->input + pos, n, cells) != 0)
          return -1;
        pos += n;
      }
    }
    if ((dim || input_style[0]) && sl_row_append(row, "\033[0m", 4) != 0)
      return -1;
    if (row->cols != indent)
      return -1;
  }
  return 0;
}

/* A retained editor frame still has physical cells after readline returns.
 * Reconcile those cells before either repainting or closing the session. */
static int sl_native_reconcile_rendered_frame(sl_t *self, int width, int height,
                                              int repaint) {
  sl_impl_t *impl = sl_impl(self);
  struct winsize size;
  int span, height_only, old_offset, offset;
  int column, editor_offset, replace_frame;
  if (!sl_surface_is_native(impl->output_surface) || impl->rendered_rows == 0 ||
      (!sl_native_resize_pending(impl) && impl->rendered_width == width &&
       impl->rendered_height == height))
    return 0;
  span = impl->rendered_rows;
  height_only = impl->rendered_width == width;
  offset = old_offset = impl->rendered_cursor_row;
  if (ioctl(impl->output_fd, TIOCGWINSZ, &size) == 0 &&
      (size.ws_col != width || size.ws_row != height))
    return 1;
  if (!height_only)
    sl_render_reflow_geometry(impl, width, &span, &offset, &column,
                              &editor_offset);
  /* Reflow can move the painted tail of the last row below the caret.
   * Use the live cursor as the anchor whenever rows follow it. */
  replace_frame = repaint && impl->active_prompt &&
                  impl->rendered_cursor_valid &&
                  (old_offset < impl->rendered_rows - 1 ||
                   (impl->rendered_dialog && offset < span - 1));
  {
    int line_rows = sl_surface_native_reflow_rows(impl->output_surface, width);
    int top = impl->rendered_top_row + line_rows;
    int space =
        height - impl->rendered_height - line_rows - (offset - old_offset);
    /* A dialog kept on screen during resize can wrap past its caret.
     * Reserve its entire painted tail before addressing producer output. */
    int last_row = impl->resize_deadline ? span - 1 : offset;
    int available = height - 1 - (top + last_row);
    /* Native reflow adds rows before the prompt. The terminal can restore
     * history into the space revealed by growth or row contraction. */
    if (height < impl->rendered_height) {
      /* Height shrink retains the old physical cursor row, clamped to the
       * new screen, even when column reflow moves its logical row. */
      top = impl->rendered_top_row + old_offset;
      if (top >= height)
        top = height - 1;
      top -= offset;
      space = 0;
    }
    if (space > available)
      space = available;
    if (space > 0) {
      int restored = 0;
      if (height <= impl->rendered_height ||
          (impl->active_prompt &&
           (!height_only || span != 1 || !impl->rendered_cursor_valid)))
        restored =
            sl_surface_native_history_growth(impl->output_surface, space);
      top += restored;
      if (height > impl->rendered_height && restored < space) {
        int last = span - 1 - offset;
        int below = height - (top + span);
        /* Index from the frame's actual last row. Use zero restored rows
         * when the caret still anchors the frame: history may be cleared
         * or disabled. Indexing returns any restored rows to scrollback. */
        if (below > 0 &&
            (sl_write_cursor_down(impl->output_fd, last) != 0 ||
             sl_surface_index_full_screen(impl->output_fd, below) != 0 ||
             (replace_frame &&
              sl_write_cursor_up(impl->output_fd, below + last) != 0)))
          return -1;
      }
    }
    if (top + last_row >= height)
      top = height - 1 - last_row;
    if (replace_frame) {
      int fd = impl->output_fd;
      int rows = sl_output_prompt_rows(impl);
      /* The terminal may discard rows below the caret on shrink. Erase
       * from the reflowed frame's start and let indexing make room for the
       * replacement on the main screen before reinstating the margins. */
      if (sl_surface_index_full_screen(fd, 0) != 0 ||
          sl_write_cursor_up(fd, offset) != 0 ||
          sl_wstr(fd, "\r\033[0m\033[J") != 0 ||
          sl_surface_index_full_screen(fd, rows - 1) != 0)
        return -1;
      if (top > height - rows)
        top = height - rows;
    }
    sl_surface_native_history_shift(impl->output_surface,
                                    top - impl->rendered_top_row - line_rows);
    sl_surface_native_prompt_reflow(impl->output_surface,
                                    height - impl->rendered_height +
                                        impl->rendered_top_row - top);
    impl->rendered_top_row = top;
  }
  if (!height_only && !replace_frame &&
      sl_render_store_reflow(impl, width, height, impl->rendered_top_row, span,
                             offset, column, editor_offset) != 0)
    return -1;
  impl->rendered_height = height;
  impl->rendered_cursor_valid = 0;
  /* During a resize burst, reserve the cells the terminal has reflowed.
   * The settled dialog layout will set its own height on the next paint. */
  if (impl->resize_deadline)
    impl->native_prompt_rows = height - impl->rendered_top_row;
  /* Retained rows can sit above the bottom after sparse viewport growth.
   * The producer's margins must still exclude their actual cells. */
  if (sl_output_surface_reconcile(
          self,
          !impl->active_prompt && height_only && impl->rendered_top_row >= 2
              ? impl->rendered_top_row
              : sl_prompt_top(impl, sl_output_prompt_rows(impl))) != 0)
    return -1;
  if (replace_frame)
    sl_render_store_clear(impl);
  impl->rendered_width = width;
  if (ioctl(impl->output_fd, TIOCGWINSZ, &size) == 0 &&
      (size.ws_col != width || size.ws_row != height))
    return 1;
  return 0;
}

static int sl_clear_relative_rows(sl_impl_t *impl, int rows) {
  int i;
  for (i = 0; i < rows; i++) {
    if (sl_wstr(impl->output_fd, "\r\033[0K") != 0)
      return -1;
    if (i + 1 < rows && sl_write_cursor_down(impl->output_fd, 1) != 0)
      return -1;
  }
  return 0;
}

/* The terminal may have reflowed or displaced the old pinned frame. Erase
 * from its live cursor, then scroll only if the new frame needs more rows. */
static int sl_clear_resized_pinned_frame(sl_impl_t *impl, int width, int height,
                                         int new_rows) {
  int rows = impl->rendered_rows;
  int offset = impl->rendered_cursor_row;
  int column, editor_offset;
  int fd = impl->output_fd;
  if (width != impl->rendered_width)
    sl_render_reflow_geometry(impl, width, &rows, &offset, &column,
                              &editor_offset);
  if (rows > height)
    rows = height;
  if (new_rows > height)
    new_rows = height;
  if (sl_surface_index_full_screen(fd, 0) != 0 ||
      sl_write_cursor_up(fd, offset) != 0 || sl_wstr(fd, "\r\0337") != 0 ||
      sl_clear_relative_rows(impl, rows) != 0 || sl_wstr(fd, "\0338") != 0 ||
      sl_surface_index_full_screen(fd, new_rows - 1) != 0)
    return -1;
  sl_render_store_clear(impl);
  return 0;
}

static int sl_render_apply_absolute(sl_t *self, sl_render_t *render) {
  sl_impl_t *impl;
  int visible;
  int first;
  int cursor_row;
  int top;
  int old_rows;
  int old_top;
  int current_row;
  int current_col;
  int i;
  int rc;
  int height;
  int width;
  int transcript_top;
  char input_style[32];
  int input_styled, dialog;
  struct winsize size;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  if (sl_prompt_input_style(impl, input_style, sizeof(input_style)) != 0)
    return -1;
  dialog = render->dialog;
  input_styled = input_style[0] != '\0' || dialog;
  if (ioctl(impl->output_fd, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 &&
      size.ws_row > 0) {
    height = size.ws_row;
    width = size.ws_col;
  } else {
    height = sl_terminal_height(impl);
    width = sl_terminal_columns(impl);
  }
  /* Even at a fixed wrap width, dialog padding reaches the physical edge. */
  if (render->width != sl_wrap_width(impl, width) ||
      (dialog && render->columns != width))
    return 1;
  /* Stream creation must page the frame before its surface exists. */
  if (impl->output_stream_active ||
      sl_surface_is_native(impl->output_surface)) {
    impl->native_prompt_rows = sl_native_prompt_height(impl, render);
  }
  if (sl_surface_is_native(impl->output_surface) && impl->rendered_rows > 0 &&
      (sl_native_resize_pending(impl) || impl->rendered_width != width ||
       impl->rendered_height != height)) {
    /* A retry must see acknowledged dimensions, so it cannot apply a resize
     * twice. Height-only changes preserve the terminal's prompt pixels. */
    int result = sl_native_reconcile_rendered_frame(self, width, height, 1);
    if (result != 0)
      return result;
    if (dialog)
      render->reset = 1;
  }
  if (impl->auto_scroll_pinned && !impl->output_stream_active &&
      !impl->output_surface && impl->rendered_rows > 0 &&
      (impl->rendered_width != width || impl->rendered_height != height) &&
      sl_clear_resized_pinned_frame(impl, width, height, render->count) != 0)
    return -1;
  visible = render->count;
  if ((impl->output_stream_active ||
       sl_surface_is_native(impl->output_surface)) &&
      visible > sl_output_prompt_rows(impl))
    visible = sl_output_prompt_rows(impl);
  if (visible > height)
    visible = height;
  if (impl->output_stream_active && height > 1 && visible >= height)
    visible = height - 1;
  if (visible < 1)
    visible = 1;
  first = render->cursor_row - visible + 1;
  if (first < 0)
    first = 0;
  if (first > render->count - visible)
    first = render->count - visible;
  cursor_row = render->cursor_row - first;
  if (cursor_row < 0)
    cursor_row = 0;
  if (cursor_row >= visible)
    cursor_row = visible - 1;
  top = sl_prompt_top(impl, visible);
  transcript_top =
      (impl->output_stream_active || sl_surface_is_native(impl->output_surface))
          ? sl_prompt_top(impl, sl_output_prompt_rows(impl))
          : top;
  /* An explicit repaint can update a retained frame in place after growth.
   * The next readline will re-anchor it at the bottom for editing. */
  if (impl->output_reconcile_active && !impl->active_prompt &&
      impl->rendered_rows == visible && impl->rendered_top_row >= 2 &&
      impl->rendered_top_row < top) {
    top = impl->rendered_top_row;
    if (transcript_top > top)
      transcript_top = top;
  }
  if ((impl->output_stream_active || impl->output_surface) &&
      (!impl->output_surface ||
       !sl_surface_matches(impl->output_surface, width, transcript_top))) {
    /* Retry resized frames after observing their new position. If no frame
     * exists, reconcile the producer before drawing the first prompt. */
    if (sl_native_resize_pending(impl) && impl->rendered_rows > 0)
      return 1;
    impl->rendered_cursor_valid = 0;
    if (sl_output_surface_reconcile(self, transcript_top) != 0) {
      sl_set_error(self, "failed to resize live output surface");
      return -1;
    }
  }
  if (render->reset) {
    if (sl_surface_is_native(impl->output_surface)) {
      if (sl_surface_native_restore_region(impl->output_surface) != 0)
        return -1;
    } else if (impl->auto_scroll_pinned &&
               sl_set_scroll_region(impl->output_fd, 0, top - 1) != 0) {
      return -1;
    }
    impl->rendered_cursor_valid = 0;
  }
  if (sl_render_visible_equal(impl, render, first, visible, cursor_row,
                              render->cursor_col, top)) {
    if (!impl->rendered_cursor_valid) {
      if (sl_write_frame_cursor(impl, height, top + cursor_row,
                                render->cursor_col) != 0 ||
          sl_show_cursor(impl) != 0)
        return -1;
      impl->rendered_cursor_valid = 1;
    }
    impl->rendered_width = width;
    impl->rendered_height = height;
    return 0;
  }
  old_rows = impl->rendered_rows;
  old_top = impl->rendered_top_row;
  /* Keep the dialog one soft-wrapped line. Hard breaks between full-width
   * rows would double its height even on a one-column shrink. */
  if (dialog && (old_rows != visible || old_top != top))
    render->reset = 1;
  current_row = impl->rendered_cursor_valid && old_rows > 0 && old_top == top
                    ? impl->rendered_cursor_row
                    : -1;
  current_col = impl->rendered_cursor_valid && old_rows > 0 && old_top == top
                    ? impl->rendered_cursor_col
                    : -1;
  rc = 0;

  if (!sl_surface_is_native(impl->output_surface) && old_rows > 0 &&
      old_top != top && top < old_top &&
      sl_scroll_region_up(impl, 0, old_top - 1, old_top - top) != 0)
    return -1;

  for (i = 0; rc == 0 && i < visible; i++) {
    int render_row;
    int old_row;
    int patch_row;
    int prefix_col;
    size_t prefix_len;
    render_row = first + i;
    old_row = top + i - old_top;
    if (old_row < 0 || old_row >= old_rows ||
        !sl_row_equal(impl, render, old_row, render_row)) {
      int erase = render->reset || old_row < 0 || old_row >= old_rows ||
                  (impl->rendered_dialog && !dialog) ||
                  impl->rendered_cols[old_row] > render->rows[render_row].cols;
      patch_row = 0;
      prefix_len = 0;
      prefix_col = 0;
      if (!erase && !input_styled && render_row >= render->editor_first) {
        prefix_len = sl_row_shared_prefix(
            impl->rendered_lines[old_row], impl->rendered_lens[old_row],
            render->rows[render_row].text, render->rows[render_row].len);
        if (prefix_len > 0) {
          prefix_col =
              sl_row_prefix_cols(render->rows[render_row].text, prefix_len);
          patch_row = 1;
        }
      }
      if (!patch_row) {
        if (!(dialog && i && current_row == i - 1 && current_col == width) &&
            sl_write_frame_cursor(impl, height, top + i, 0) != 0)
          rc = -1;
        if (rc == 0 && !dialog && erase && sl_clear_prompt_row(impl) != 0)
          rc = -1;
        if (rc == 0 && render->rows[render_row].len > 0 &&
            sl_write_all(impl->output_fd, render->rows[render_row].text,
                         render->rows[render_row].len) != 0)
          rc = -1;
        current_row = i;
        current_col = render->rows[render_row].cols;
      } else {
        if (current_row != i || current_col != prefix_col) {
          if (sl_write_frame_cursor(impl, height, top + i, prefix_col) != 0)
            rc = -1;
        }
        if (rc == 0 && prefix_len < render->rows[render_row].len &&
            sl_write_all(impl->output_fd,
                         render->rows[render_row].text + prefix_len,
                         render->rows[render_row].len - prefix_len) != 0)
          rc = -1;
        current_row = i;
        current_col = render->rows[render_row].cols;
      }
      /* At the right margin an erase would include the last printed cell. */
      if (rc == 0 && !dialog && erase && current_col < width &&
          sl_clear_prompt_tail(impl) != 0)
        rc = -1;
    }
  }
  /* Clear only old prompt rows that are outside the new frame. */
  for (i = 0; rc == 0 && i < old_rows; i++) {
    int row = old_top + i;
    if (row < 0 || row >= height || (row >= top && row < top + visible))
      continue;
    if (sl_write_frame_cursor(impl, height, row, 0) != 0 ||
        sl_clear_prompt_row(impl) != 0)
      rc = -1;
    current_row = current_col = -1;
  }
  if (rc == 0 &&
      (current_row != cursor_row || current_col != render->cursor_col) &&
      sl_write_frame_cursor(impl, height, top + cursor_row,
                            render->cursor_col) != 0)
    rc = -1;
  if (rc == 0 && sl_show_cursor(impl) != 0)
    rc = -1;
  if (rc == 0 &&
      sl_render_store_update(impl, render, first, visible, cursor_row,
                             render->cursor_col, top) != 0) {
    sl_set_error(self, "out of memory while storing terminal render state");
    rc = -1;
  }
  if (rc == 0) {
    impl->rendered_width = width;
    impl->rendered_height = height;
  }
  if (rc != 0)
    (void)sl_show_cursor(impl);
  return rc;
}

static void sl_frame_rendered(sl_impl_t *impl, const sl_render_t *render) {
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  impl->rendered_form_serial = impl->form ? impl->form->serial : 0;
  queue->display_deadline = render->queue_deadline;
  queue->display_visible = render->queue_visible;
  queue->approval_rendered_epoch = queue->approval_epoch;
  queue->rendered_focus_epoch = queue->focus_epoch;
}

static int sl_render_apply_frame(sl_t *self, const char *prompt, int reset) {
  sl_impl_t *impl;
  sl_render_t render;
  int old_rows;
  int max_rows;
  int i;
  int fd;
  int rc;
  int resizing_width;
  int columns;
  int width;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  impl->resize_deadline = 0;
  if (sl_transcript_visible(self)) {
    /* The alternate screen has no queue preview to repaint at this deadline. */
    impl->prompt_queue.display_deadline = 0;
    impl->prompt_queue.display_visible = 0;
    return sl_transcript_paint(self, sl_terminal_rows(impl),
                               sl_terminal_columns(impl));
  }
  if (!impl->retained_prompt || strcmp(impl->retained_prompt, prompt) != 0) {
    char *copy = sl_strdup(prompt);
    if (!copy) {
      sl_set_error(self, "failed to retain prompt text");
      return -1;
    }
    free(impl->retained_prompt);
    impl->retained_prompt = copy;
  }
retry:
  if (sl_render_build(self, prompt, &render) != 0) {
    sl_render_free(&render);
    sl_set_error(self, "failed to render editor state");
    return -1;
  }
  render.reset = reset;
  if (impl->preferred_column_valid &&
      impl->preferred_column_width != render.width)
    impl->preferred_column_valid = 0;
  if (sl_form_editing(impl->form) || sl_dialog_presets(impl->form)) {
    int saved = impl->editor_view_first;
    impl->editor_view_first = impl->form->editor_view_first;
    sl_render_page_editor(impl, &render);
    impl->form->editor_view_first = impl->editor_view_first;
    impl->editor_view_first = saved;
  } else
    sl_render_page_editor(impl, &render);
  if (sl_render_paint_editor(self, prompt, &render) != 0) {
    sl_render_free(&render);
    sl_set_error(self, "failed to format prompt viewport");
    return -1;
  }
  /* Wrap content at the configured width, then paint every visible dialog
   * row to the physical terminal margin, including the editor. */
  if (render.dialog) {
    for (i = 0; i < render.count; ++i)
      if (sl_dialog_fill(&render.rows[i], render.columns)) {
        sl_render_free(&render);
        sl_set_error(self, "failed to finish dialog row");
        return -1;
      }
  }
  if (impl->live_scroll_region && !sl_prompt_uses_absolute_rows(impl) &&
      impl->rendered_rows == 0 && isatty(impl->input_fd) &&
      isatty(impl->output_fd)) {
    int rows = sl_terminal_rows(impl);
    if (sl_terminal_anchor_bottom(impl, render.count < rows ? render.count
                                                            : rows) != 0) {
      sl_render_free(&render);
      sl_set_error(self, "failed to reserve rows for the live prompt");
      return -1;
    }
    impl->auto_scroll_pinned = 1;
    impl->native_cursor_valid = 0;
  }
  if (sl_prompt_uses_absolute_rows(impl)) {
    rc = sl_render_apply_absolute(self, &render);
    if (rc == 0)
      sl_frame_rendered(impl, &render);
    sl_render_free(&render);
    if (rc == 1)
      goto retry;
    if (rc != 0)
      sl_set_error(self, "failed to write prompt terminal output");
    return rc;
  }
  impl->native_cursor_valid = 0;
  /* The configured wrap width can stay fixed while the terminal reflows
   * the full-width cells of a relative dialog. Track the painted margin. */
  columns = render.columns;
  if (render.dialog && columns != sl_terminal_columns(impl)) {
    sl_render_free(&render);
    goto retry;
  }
  width = render.width;
  resizing_width = impl->rendered_rows > 0 && impl->rendered_width != columns;
  if (impl->rendered_rows > 0 &&
      (resizing_width || impl->rendered_height != sl_terminal_height(impl))) {
    int height = sl_terminal_height(impl);
    int span, offset, column, editor_offset;
    /* Locate the old frame after terminal reflow. The new layout's row count
     * says nothing about which old row contains the hardware cursor. */
    sl_render_reflow_geometry(impl, columns, &span, &offset, &column,
                              &editor_offset);
    if (sl_render_store_reflow(impl, columns, height, 0, span, offset, column,
                               editor_offset) != 0) {
      sl_render_free(&render);
      sl_set_error(self, "failed to reconcile readline prompt after resize");
      return -1;
    }
    impl->rendered_top_row = -1;
  }
  if (sl_render_visible_equal(impl, &render, 0, render.count, render.cursor_row,
                              render.cursor_col, -1)) {
    impl->rendered_width = columns;
    impl->rendered_height = sl_terminal_height(impl);
    sl_frame_rendered(impl, &render);
    sl_render_free(&render);
    return 0;
  }
  fd = impl->output_fd;
  rc = 0;
  old_rows = impl->rendered_rows;
  /* Return to the first owned prompt row, then let terminal scrolling make
   * room only when the replacement frame reaches the bottom. */
  if (old_rows > 0 && (sl_wchar(fd, '\r') != 0 ||
                       sl_write_cursor_up(fd, impl->rendered_cursor_row) != 0))
    rc = -1;
  max_rows = old_rows > render.count ? old_rows : render.count;
  for (i = 0; rc == 0 && i < max_rows; i++) {
    if (i >= render.count || !sl_row_equal(impl, &render, i, i)) {
      if (sl_wchar(fd, '\r') != 0)
        rc = -1;
      /* Break old soft wraps before painting independent full-width rows.
       * Otherwise the terminal can join them again on the next growth. */
      if (rc == 0 && resizing_width && impl->rendered_dialog && i < old_rows &&
          i < render.count && sl_clear_prompt_row(impl) != 0)
        rc = -1;
      if (rc == 0 && i < render.count && render.rows[i].len > 0 &&
          sl_write_all(fd, render.rows[i].text, render.rows[i].len) != 0)
        rc = -1;
      if (rc == 0 &&
          (i >= render.count ||
           (!render.dialog && render.rows[i].cols < columns &&
            (render.reset || (resizing_width && render.rows[i].cols < width) ||
             (i < old_rows &&
              (impl->rendered_dialog ||
               impl->rendered_cols[i] > render.rows[i].cols))))) &&
          sl_clear_prompt_tail(impl) != 0)
        rc = -1;
    }
    if (rc == 0 && i + 1 < max_rows) {
      if (sl_write_line_break(impl) != 0)
        rc = -1;
    }
  }
  if (rc == 0) {
    if (sl_write_cursor_up(fd, max_rows - 1 - render.cursor_row) != 0 ||
        sl_wchar(fd, '\r') != 0 ||
        sl_write_cursor_forward(fd, render.cursor_col) != 0)
      rc = -1;
  }
  if (rc == 0 &&
      sl_render_store_update(impl, &render, 0, render.count, render.cursor_row,
                             render.cursor_col, -1) != 0) {
    sl_set_error(self, "out of memory while storing terminal render state");
    rc = -1;
  }
  if (rc == 0) {
    impl->rendered_width = columns;
    impl->rendered_height = sl_terminal_height(impl);
    sl_frame_rendered(impl, &render);
  }
  sl_render_free(&render);
  if (rc != 0)
    sl_set_error(self, "failed to write terminal output");
  return rc;
}

static int sl_render_apply(sl_t *self, const char *prompt) {
  return sl_render_apply_frame(self, prompt, 0);
}

static int sl_same_dialog(const sl_impl_t *impl) {
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  if (!impl->rendered_dialog)
    return 0;
  if (impl->form)
    return impl->rendered_form_serial == impl->form->serial;
  return !impl->rendered_form_serial && sl_queue_reviewing(impl) &&
         queue->approval_rendered_epoch == queue->approval_epoch &&
         queue->rendered_focus_epoch == queue->focus_epoch;
}

/* Coalesce passive resizes before wrapping the dialog or rendering Markdown.
 * A live write can update the physical frame before the layout settles.
 * Only a completed paint ends the wait, even if the dimensions now match. */
static int sl_render_refresh(sl_t *self, const char *prompt) {
  enum { quiet_ms = 100 };
  sl_impl_t *impl = sl_impl(self);
  struct winsize size;
  int64_t now;
  if (!sl_same_dialog(impl) || sl_transcript_visible(self) ||
      ioctl(impl->output_fd, TIOCGWINSZ, &size) != 0 || !size.ws_col ||
      !size.ws_row ||
      (!impl->resize_deadline && size.ws_col == impl->rendered_width &&
       size.ws_row == impl->rendered_height))
    return sl_render_apply(self, prompt);

  now = sl_queue_display_now();
  if (now < 0)
    return sl_render_apply(self, prompt);
  if (!impl->resize_deadline || size.ws_col != impl->resize_width ||
      size.ws_row != impl->resize_height) {
    impl->resize_width = size.ws_col;
    impl->resize_height = size.ws_row;
    impl->resize_deadline = now + quiet_ms;
  }
  return now < impl->resize_deadline ? 0 : sl_render_apply(self, prompt);
}

static void sl_save_handoff_frame(sl_impl_t *impl) {
  impl->terminal_recovery_frame_top = impl->rendered_top_row;
  impl->terminal_recovery_frame_count = impl->rendered_rows;
  impl->terminal_recovery_frame_height = impl->rendered_height;
  impl->terminal_recovery_frame_width = impl->rendered_width;
}

static void sl_save_handoff_display(sl_impl_t *impl) {
  sl_surface_native_position(impl->output_surface, &impl->terminal_recovery_row,
                             &impl->terminal_recovery_col);
  sl_surface_geometry(impl->output_surface, &impl->terminal_recovery_width,
                      NULL, &impl->terminal_recovery_rows);
  impl->terminal_recovery_line_open =
      sl_surface_native_line_open(impl->output_surface);
  sl_save_handoff_frame(impl);
}

static int sl_native_session_close(sl_t *self, int for_handoff) {
  sl_impl_t *impl = sl_impl(self);
  int clear_frame = for_handoff || impl->clear_prompt_on_exit;
  int handoff = for_handoff || impl->terminal_active;
  int prompt_row = -1;
  int i, row;
  if (handoff)
    sl_save_handoff_display(impl);
  if (impl->rendered_rows > 0) {
    int result = 1;
    for (i = 0; i < 3 && result == 1; i++)
      result = sl_native_reconcile_rendered_frame(
          self, sl_terminal_columns(impl), sl_terminal_rows(impl), 0);
    if (result != 0)
      return -1;
  }
  if (impl->rendered_rows == 0 && sl_native_resize_pending(impl) &&
      sl_output_surface_reconcile(self, sl_terminal_rows(impl)) != 0)
    return -1;
  if (handoff)
    sl_save_handoff_display(impl);
  if (!clear_frame && impl->rendered_rows > 0) {
    prompt_row = impl->rendered_top_row + impl->rendered_cursor_row;
    /* The cached frame separates editor cells from queue and status rows.
     * Clear only visible input rows and leave the rest of the screen intact. */
    for (i = impl->rendered_editor_first; i < impl->rendered_rows; i++) {
      int row = impl->rendered_top_row + i;
      if (row < 0 || row >= sl_terminal_rows(impl))
        continue;
      if (sl_write_cursor_pos(impl->output_fd, row, 0) != 0 ||
          sl_clear_prompt_row(impl) != 0)
        return -1;
    }
  }
  if (clear_frame && sl_render_clear_active(self) != 0)
    return -1;
  if (handoff && clear_frame)
    impl->terminal_recovery_frame_count = 0;
  if (prompt_row >= sl_terminal_rows(impl))
    prompt_row = sl_terminal_rows(impl) - 1;
  sl_surface_native_position(impl->output_surface, &row, NULL);
  if (prompt_row >= 0)
    row = prompt_row;
  else if (sl_surface_native_exit_advances(impl->output_surface))
    row++;
  if (row >= sl_terminal_rows(impl))
    row = sl_terminal_rows(impl) - 1;
  if (row < 0)
    row = 0;
  if (sl_surface_native_finish(impl->output_surface, prompt_row) != 0)
    return -1;
  impl->terminal_recovery_rows = 0;
  impl->terminal_recovery_frame_count = 0;
  impl->native_cursor_row = row;
  impl->native_cursor_height = sl_terminal_rows(impl);
  impl->native_cursor_width = sl_terminal_columns(impl);
  impl->native_cursor_valid = !handoff;
  impl->native_history_rows =
      sl_surface_native_history_rows(impl->output_surface);
  impl->cursor_hidden = 0;
  sl_surface_destroy(impl->output_surface);
  impl->output_surface = NULL;
  sl_render_store_clear(impl);
  return sl_show_cursor(impl);
}

/* Release terminal input ownership when handoff cannot finish rendering.
 * Retire the UI state while keeping the draft, undo and queue continuation.
 * A later begin restores the saved frame and append point. */
void sl_terminal_abandon(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl)
    return;
  if (sl_surface_is_native(impl->output_surface) || impl->raw_active ||
      impl->terminal_active)
    impl->terminal_recovery_pending = 1;
  if (sl_surface_is_native(impl->output_surface)) {
    impl->terminal_recovery_display = 1;
    impl->native_cursor_valid = 0;
    if (!impl->terminal_recovery_rows)
      sl_save_handoff_display(impl);
    impl->native_history_rows =
        sl_surface_native_history_rows(impl->output_surface);
  }
  sl_output_discard_backlog(impl);
  sl_disable_raw(self);
  sl_surface_discard(impl->output_surface);
  impl->output_surface = NULL;
  impl->output_stream_active = 0;
  impl->auto_scroll_pinned = 0;
  sl_render_store_clear(impl);
  sl_set_error(self,
               "terminal handoff failed; reopen when the terminal is usable");
}

static int sl_render_finish(sl_t *self, int queue_dispatch) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  if (impl->prompt_theme != SL_PROMPT_THEME_PLAIN &&
      sl_wstr(impl->output_fd, "\033[0m") != 0)
    return -1;
  if (sl_surface_is_native(impl->output_surface)) {
    if (impl->clear_prompt_on_exit && sl_render_clear_active(self) != 0)
      return -1;
    if (!impl->output_stream_active)
      return sl_native_session_close(self, 0);
    return 0;
  }
  if (impl->auto_scroll_pinned) {
    int last = impl->rendered_top_row + impl->rendered_rows - 1;
    if (queue_dispatch && sl_prompt_queue_enabled(impl)) {
      int top;
      top = impl->rendered_top_row;
      if (sl_hide_cursor(impl) != 0 || sl_render_clear_active(self) != 0) {
        (void)sl_show_cursor(impl);
        return -1;
      }
      sl_release_auto_scroll_region(impl);
      if (sl_write_cursor_pos(impl->output_fd, top, 0) != 0 ||
          sl_show_cursor(impl) != 0)
        return -1;
      return 0;
    }
    sl_release_auto_scroll_region(impl);
    if (sl_write_cursor_pos(impl->output_fd, last, 0) != 0 ||
        sl_write_line_break(impl) != 0) {
      sl_set_error(self, "failed to advance below pinned prompt");
      return -1;
    }
    sl_render_store_clear(impl);
    return 0;
  }
  if (sl_prompt_uses_absolute_rows(impl)) {
    if (impl->output_stream_active ||
        (queue_dispatch && sl_prompt_queue_enabled(impl))) {
      if (sl_hide_cursor(impl) != 0 || sl_render_clear_active(self) != 0) {
        (void)sl_show_cursor(impl);
        return -1;
      }
    }
    if (sl_write_cursor_pos(impl->output_fd, sl_terminal_bottom(impl) + 1, 0) !=
        0)
      return -1;
    sl_render_store_clear(impl);
    return 0;
  }
  if (queue_dispatch && sl_prompt_queue_enabled(impl)) {
    if (sl_render_clear_active(self) != 0) {
      sl_set_error(self, "failed to clear queued prompt before dispatch");
      return -1;
    }
    return 0;
  }
  if (sl_write_line_break(impl) != 0) {
    sl_set_error(self, "failed to write final newline");
    return -1;
  }
  /* Ordinary readline advances the terminal outside the output region.
   * Its retained cells can no longer be safely replayed by a later stream. */
  sl_surface_destroy(impl->output_surface);
  impl->output_surface = NULL;
  sl_render_store_clear(impl);
  return 0;
}

static int sl_render_clear_active(sl_t *self) {
  sl_impl_t *impl;
  int i;
  int rows;
  impl = sl_impl(self);
  if (!impl || impl->rendered_rows <= 0)
    return 0;
  if (sl_native_resize_pending(impl)) {
    /* A physical resize invalidates cached prompt coordinates as well as
     * transcript coordinates. Never erase the screen using the old ones. */
    sl_render_store_clear(impl);
    return 0;
  }
  if (sl_prompt_uses_absolute_rows(impl)) {
    if (sl_hide_cursor(impl) != 0)
      return -1;
    for (i = 0; i < impl->rendered_rows; i++) {
      if (impl->rendered_top_row + i < 0 ||
          impl->rendered_top_row + i >= sl_terminal_rows(impl))
        continue;
      if (sl_write_cursor_pos(impl->output_fd, impl->rendered_top_row + i, 0) !=
              0 ||
          sl_clear_prompt_row(impl) != 0)
        return -1;
    }
    sl_render_store_clear(impl);
    if (impl->prompt_theme != SL_PROMPT_THEME_PLAIN &&
        sl_wstr(impl->output_fd, "\033[0m") != 0)
      return -1;
    return 0;
  }
  rows = impl->rendered_rows;
  if (sl_wchar(impl->output_fd, '\r') != 0 ||
      sl_write_cursor_up(impl->output_fd, impl->rendered_cursor_row) != 0 ||
      sl_clear_relative_rows(impl, rows) != 0)
    return -1;
  if (sl_write_cursor_up(impl->output_fd, rows - 1) != 0 ||
      sl_wchar(impl->output_fd, '\r') != 0)
    return -1;
  sl_render_store_clear(impl);
  if (impl->prompt_theme != SL_PROMPT_THEME_PLAIN &&
      sl_wstr(impl->output_fd, "\033[0m") != 0)
    return -1;
  return 0;
}

static int sl_write_stream_chunk(sl_impl_t *impl, const char *chunk,
                                 size_t len) {
  const char *p;
  const char *start;
  size_t n;
  int fd;
  if (!impl)
    return -1;
  fd = impl->output_fd;
  p = chunk;
  start = chunk;
  while ((size_t)(p - chunk) < len) {
    if (*p == '\n') {
      n = (size_t)(p - start);
      if (n > 0 && sl_write_all(fd, start, n) != 0)
        return -1;
      if (sl_write_line_break(impl) != 0)
        return -1;
      p++;
      start = p;
    } else {
      p++;
    }
  }
  n = (size_t)(p - start);
  if (n > 0 && sl_write_all(fd, start, n) != 0)
    return -1;
  return 0;
}

static int sl_write_stream(sl_t *self, sl_stream_callback_t callback,
                           void *userdata) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !callback)
    return SL_ERROR_INVALID;
  for (;;) {
    const char *chunk;
    size_t len;
    int rc;
    chunk = NULL;
    len = 0;
    rc = callback(self, userdata, &chunk, &len);
    if (rc != SL_OK)
      return rc;
    if (len == 0)
      return SL_OK;
    if (!chunk)
      return SL_ERROR_INVALID;
    if (sl_write_stream_chunk(impl, chunk, len) != 0)
      return SL_ERROR_IO;
    if (!isatty(impl->input_fd) || !isatty(impl->output_fd))
      sl_output_track_tail(impl, chunk, len);
  }
}

/* A live transcript owns the row immediately above the fixed prompt. Scroll
 * before its first byte and defer a trailing newline, so a complete message
 * remains on that bottom transcript row instead of being scrolled one row too
 * far upward. */
static int sl_write_scroll_stream_chunk(sl_impl_t *impl, const char *chunk,
                                        size_t len, int *pending_newline) {
  const char *p;
  const char *start;
  size_t n;
  if (!impl || !chunk || !pending_newline)
    return -1;
  p = chunk;
  start = chunk;
  while ((size_t)(p - chunk) < len) {
    if (*p == '\n') {
      n = (size_t)(p - start);
      if (*pending_newline && sl_write_line_break(impl) != 0)
        return -1;
      *pending_newline = 1;
      if (n > 0 && sl_write_all(impl->output_fd, start, n) != 0)
        return -1;
      p++;
      start = p;
    } else {
      if (*pending_newline) {
        if (sl_write_line_break(impl) != 0)
          return -1;
        *pending_newline = 0;
      }
      p++;
    }
  }
  n = (size_t)(p - start);
  if (*pending_newline && n > 0) {
    if (sl_write_line_break(impl) != 0)
      return -1;
    *pending_newline = 0;
  }
  if (n > 0 && sl_write_all(impl->output_fd, start, n) != 0)
    return -1;
  return 0;
}

static int sl_write_scroll_stream(sl_t *self, sl_stream_callback_t callback,
                                  void *userdata) {
  sl_impl_t *impl;
  int started;
  int pending_newline;
  impl = sl_impl(self);
  if (!impl || !callback)
    return SL_ERROR_INVALID;
  started = 0;
  pending_newline = 0;
  for (;;) {
    const char *chunk;
    size_t len;
    int rc;
    chunk = NULL;
    len = 0;
    rc = callback(self, userdata, &chunk, &len);
    if (rc != SL_OK)
      return rc;
    if (len == 0)
      return SL_OK;
    if (!chunk)
      return SL_ERROR_INVALID;
    if (!started) {
      if (sl_write_line_break(impl) != 0)
        return SL_ERROR_IO;
      started = 1;
    }
    if (sl_write_scroll_stream_chunk(impl, chunk, len, &pending_newline) != 0)
      return SL_ERROR_IO;
  }
}

/* Finite callbacks and live writes share native geometry reconciliation. */
static int sl_prepare_native_output(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  if (impl->active_prompt && sl_render_refresh(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  if (!impl->output_surface) {
    if (sl_output_surface_reconcile(
            self, sl_prompt_top(impl, sl_output_prompt_rows(impl))) != 0) {
      sl_set_error(self, "failed to resize native output surface");
      return SL_ERROR_IO;
    }
  } else if (!impl->active_prompt || impl->resize_deadline) {
    int old_width;
    int old_terminal_rows;
    sl_surface_geometry(impl->output_surface, &old_width, NULL,
                        &old_terminal_rows);
    if (old_width != sl_terminal_width(impl) ||
        old_terminal_rows != sl_terminal_rows(impl)) {
      if (impl->rendered_rows > 0) {
        int attempt, result = 1;
        for (attempt = 0; attempt < 3 && result == 1; attempt++)
          result = sl_native_reconcile_rendered_frame(
              self, sl_terminal_columns(impl), sl_terminal_rows(impl), 0);
        if (result != 0) {
          sl_set_error(self,
                       "failed to reconcile retained prompt after resize");
          return SL_ERROR_IO;
        }
        /* A clipped dialog cannot share either of the two minimum output
         * rows. Page it immediately before letting the producer write. */
        if (impl->active_prompt && impl->rendered_top_row < 2 &&
            sl_render_apply(self, impl->active_prompt) != 0)
          return SL_ERROR_IO;
      } else {
        /* No editor cells exist to reserve below the output cursor. */
        if (sl_output_surface_reconcile(self, sl_terminal_rows(impl)) != 0) {
          sl_set_error(self, "failed to resize native output surface");
          return SL_ERROR_IO;
        }
      }
    }
  }
  /* Margin changes home the cursor. A partial or rejected fragment may emit
   * no producer bytes, so restore the retained input cursor here rather than
   * depending on the suffix of a later native write. */
  if (impl->rendered_rows > 0 && !impl->rendered_cursor_valid) {
    if (sl_write_frame_cursor(impl, impl->rendered_height,
                              impl->rendered_top_row +
                                  impl->rendered_cursor_row,
                              impl->rendered_cursor_col) != 0) {
      sl_set_error(self, "failed to restore retained prompt cursor");
      return SL_ERROR_IO;
    }
    impl->rendered_cursor_valid = 1;
  }
  return SL_OK;
}

/* Finite output reuses the native cursor when a session is retained. */
static int sl_print_above_surface(sl_t *self, sl_stream_callback_t callback,
                                  void *userdata) {
  sl_impl_t *impl;
  int result;
  int prompt_top;
  impl = sl_impl(self);
  if (!impl || !callback)
    return SL_ERROR_INVALID;
  result = sl_prepare_native_output(self);
  if (result != SL_OK)
    return result;
  prompt_top = sl_prompt_top(impl, sl_output_prompt_rows(impl));
  result = SL_OK;
  for (;;) {
    const char *bytes;
    size_t length;
    int status;
    bytes = NULL;
    length = 0;
    status = callback(self, userdata, &bytes, &length);
    /* A producer callback may span another physical resize. */
    if (sl_prepare_native_output(self) != SL_OK) {
      result = SL_ERROR_IO;
      break;
    }
    prompt_top = sl_prompt_top(impl, sl_output_prompt_rows(impl));
    if (status != SL_OK) {
      result = status;
      break;
    }
    if (length == 0)
      break;
    if (!bytes) {
      sl_set_error(self, "output callback returned a NULL nonempty chunk");
      result = SL_ERROR_INVALID;
      break;
    }
    status = sl_output_write_validated(self, bytes, length);
    if (status != 0) {
      sl_set_error(self, status == -2 ? "invalid output byte sequence"
                                      : "failed to render output bytes");
      result = status == -2 ? SL_ERROR_INVALID : SL_ERROR_IO;
      break;
    }
  }
  if (result == SL_OK && !sl_surface_complete(impl->output_surface)) {
    sl_set_error(self, "output ends in an incomplete ANSI or UTF-8 sequence");
    result = SL_ERROR_INVALID;
  }
  if (result != SL_OK) {
    sl_surface_reset_partial(impl->output_surface);
    impl->output_pending_len = 0;
  }
  if (impl->active_prompt && impl->rendered_rows > 0 &&
      sl_write_frame_cursor(impl, impl->rendered_height,
                            impl->rendered_top_row + impl->rendered_cursor_row,
                            impl->rendered_cursor_col) != 0)
    result = SL_ERROR_IO;
  if (!impl->active_prompt &&
      sl_write_frame_cursor(impl, sl_terminal_rows(impl), prompt_top, 0) != 0) {
    sl_set_error(self, "failed to position cursor after finite output");
    result = SL_ERROR_IO;
  }
  if (sl_show_cursor(impl) != 0)
    result = SL_ERROR_IO;
  return result;
}

static int sl_print_above_method_impl(sl_t *self, sl_stream_callback_t callback,
                                      void *userdata) {
  sl_impl_t *impl;
  int prompt_rows;
  int prompt_top;
  int content_top;
  int content_bottom;
  int rc;
  impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  if (impl->output_stream_active) {
    sl_set_error(self, "print_above cannot overlap a live output stream");
    return SL_ERROR_INVALID;
  }
  if (!impl->active_prompt && !impl->output_surface &&
      impl->native_cursor_valid && isatty(impl->input_fd) &&
      isatty(impl->output_fd)) {
    prompt_top = sl_prompt_top(impl, sl_output_prompt_rows(impl));
    if (sl_output_surface_reconcile(self, prompt_top) != 0)
      return SL_ERROR_IO;
    rc = sl_print_above_surface(self, callback, userdata);
    if (sl_native_session_close(self, 0) != 0)
      rc = SL_ERROR_IO;
    sl_disable_raw(self);
    return rc;
  }
  if (sl_prompt_uses_absolute_rows(impl)) {
    prompt_rows = sl_surface_is_native(impl->output_surface)
                      ? sl_output_prompt_rows(impl)
                  : impl->rendered_rows > 0 ? impl->rendered_rows
                                            : 1;
    prompt_top = sl_prompt_top(impl, prompt_rows);
    content_top = 0;
    content_bottom = prompt_top - 1;
    if (content_bottom >= content_top) {
      if (!isatty(impl->input_fd) || !isatty(impl->output_fd))
        return sl_write_stream(self, callback, userdata);
      if (impl->output_surface)
        return sl_print_above_surface(self, callback, userdata);
      if (impl->auto_scroll_pinned && impl->active_prompt &&
          impl->rendered_rows > 0 && impl->rendered_top_row < 0) {
        impl->rendered_top_row = prompt_top;
        impl->rendered_width = sl_terminal_width(impl);
        impl->rendered_height = sl_terminal_height(impl);
      }
      if ((impl->active_prompt || impl->cursor_hidden) &&
          sl_hide_cursor(impl) != 0)
        return SL_ERROR_IO;
      if (sl_set_scroll_region(impl->output_fd, content_top, content_bottom) !=
              0 ||
          sl_write_cursor_pos(impl->output_fd, content_bottom, 0) != 0) {
        (void)sl_show_cursor(impl);
        return SL_ERROR_IO;
      }
      rc = impl->auto_scroll_pinned
               ? sl_write_scroll_stream(self, callback, userdata)
               : sl_write_stream(self, callback, userdata);
      if (sl_reset_scroll_region(impl->output_fd) != 0) {
        (void)sl_show_cursor(impl);
        return SL_ERROR_IO;
      }
      if (rc != SL_OK) {
        if (impl->active_prompt && impl->rendered_rows > 0 &&
            sl_write_cursor_pos(impl->output_fd,
                                impl->rendered_top_row +
                                    impl->rendered_cursor_row,
                                impl->rendered_cursor_col) != 0)
          sl_render_store_clear(impl);
        (void)sl_show_cursor(impl);
        return rc;
      }
      if (impl->active_prompt && impl->rendered_rows > 0) {
        if (impl->rendered_top_row < 0) {
          impl->rendered_top_row = prompt_top;
          impl->rendered_width = sl_terminal_width(impl);
          impl->rendered_height = sl_terminal_height(impl);
        }
        if (sl_write_cursor_pos(impl->output_fd,
                                impl->rendered_top_row +
                                    impl->rendered_cursor_row,
                                impl->rendered_cursor_col) != 0 ||
            sl_show_cursor(impl) != 0)
          return SL_ERROR_IO;
      } else if (impl->active_prompt &&
                 sl_render_apply(self, impl->active_prompt) != 0) {
        (void)sl_show_cursor(impl);
        return SL_ERROR_IO;
      }
      return SL_OK;
    }
    sl_set_error(self, "prompt has no space above it");
    (void)sl_show_cursor(impl);
    return SL_ERROR_INVALID;
  }
  if (impl->active_prompt) {
    if (sl_render_clear_active(self) != 0) {
      sl_set_error(self, "failed to clear active prompt before printing");
      return SL_ERROR_IO;
    }
  }
  rc = sl_write_stream(self, callback, userdata);
  if (rc != SL_OK)
    return rc;
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

/* Finite producer callbacks share the zero-wait feed contract, including
 * surface setup, retained-frame resize and session teardown. */
static int sl_print_above_method(sl_t *self, sl_stream_callback_t callback,
                                 void *userdata) {
  sl_impl_t *impl = sl_impl(self);
  int previous, result;
  if (!impl)
    return SL_ERROR_INVALID;
  previous = impl->output_write_active;
  impl->output_write_active = 1;
  result = sl_transcript_visible(self)
               ? sl_print_above_backlog(self, callback, userdata)
               : sl_print_above_method_impl(self, callback, userdata);
  impl->output_write_active = previous;
  if (result == SL_OK && impl->active_prompt && impl->live_scroll_region &&
      !sl_prompt_uses_absolute_rows(impl))
    impl->scroll_region_pin_pending = 1;
  return result;
}

static struct sl_output_backlog *sl_output_get_backlog(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl->output_backlog) {
    impl->output_backlog = calloc(1, sizeof(*impl->output_backlog));
    if (!impl->output_backlog) {
      sl_set_error(self, "failed to allocate deferred chat output");
      return NULL;
    }
    impl->output_backlog->initial_newlines = impl->output_trailing_newlines;
  }
  return impl->output_backlog;
}

static sl_surface_t *sl_output_validator(sl_impl_t *impl) {
  if (!impl->output_surface && impl->output_backlog)
    return impl->output_backlog->validator;
  return impl->output_surface;
}

static void sl_output_discard_backlog(sl_impl_t *impl) {
  struct sl_output_backlog *backlog = impl->output_backlog;
  if (!backlog)
    return;
  impl->output_trailing_newlines = backlog->initial_newlines;
  impl->output_pending_len = 0;
  sl_surface_reset_native_validation(impl->output_surface);
  sl_surface_destroy(backlog->validator);
  free(backlog);
  impl->output_backlog = NULL;
}

static int sl_output_stream_begin_impl(sl_t *self) {
  sl_impl_t *impl;
  sl_surface_t *previous_surface;
  impl = sl_impl(self);
  if (!impl || impl->output_stream_active) {
    sl_set_error(self, "live output stream is already open");
    return SL_ERROR_INVALID;
  }
  if (impl->terminal_recovery_pending &&
      (!isatty(impl->input_fd) || !isatty(impl->output_fd))) {
    sl_set_error(self, "cannot reopen disconnected native output session");
    return SL_ERROR_IO;
  }
  if (sl_transcript_visible(self)) {
    if (!sl_output_get_backlog(self))
      return SL_ERROR_NOMEM;
    impl->output_stream_active = 1;
    impl->output_ansi_state = 0;
    impl->output_pending_len = 0;
    return SL_OK;
  }
  previous_surface = impl->output_surface;
  if (!sl_surface_is_native(impl->output_surface) && impl->active_prompt &&
      impl->rendered_rows > 0 && sl_render_clear_active(self) != 0) {
    sl_set_error(self, "failed to clear prompt for live output");
    return SL_ERROR_IO;
  }
  sl_release_auto_scroll_region(impl);
  impl->output_stream_active = 1;
  impl->output_ansi_state = 0;
  impl->output_pending_len = 0;
  if (isatty(impl->input_fd) && isatty(impl->output_fd) &&
      impl->native_prompt_rows == 0) {
    sl_render_t initial;
    if (sl_render_build(self, "> ", &initial) != 0) {
      sl_render_free(&initial);
      goto failed;
    }
    sl_render_page_editor(impl, &initial);
    impl->native_prompt_rows = sl_native_prompt_height(impl, &initial);
    sl_render_free(&initial);
  }

  if (!isatty(impl->input_fd) || !isatty(impl->output_fd)) {
    sl_surface_destroy(previous_surface);
    impl->output_surface = NULL;
    previous_surface = NULL;
    impl->output_surface = sl_surface_create_validator(impl->output_fd);
    sl_surface_set_osc8(impl->output_surface, impl->osc8.enabled);
    if (!impl->output_surface) {
      sl_set_error(self, "failed to create live output validator");
      goto failed;
    }
  } else if (impl->active_prompt) {
    if (sl_render_apply(self, impl->active_prompt) != 0)
      goto failed;
  } else if (sl_output_surface_reconcile(
                 self, sl_prompt_top(impl, sl_output_prompt_rows(impl))) != 0) {
    sl_set_error(self, "failed to create live output surface");
    goto failed;
  }
  return SL_OK;

failed:
  if (!previous_surface) {
    sl_surface_destroy(impl->output_surface);
    impl->output_surface = NULL;
  }
  impl->output_stream_active = 0;
  return SL_ERROR_IO;
}

static int sl_output_stream_reconcile_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  int result;
  if (!impl || !impl->output_stream_active || impl->output_write_active ||
      impl->output_reconcile_active) {
    sl_set_error(self, "reconciliation requires an open stream outside a feed");
    return SL_ERROR_INVALID;
  }
  if (sl_transcript_visible(self) || !isatty(impl->input_fd) ||
      !isatty(impl->output_fd))
    return SL_OK;
  impl->output_reconcile_active = 1;
  if (impl->rendered_rows > 0)
    result = sl_render_apply(self, impl->active_prompt ? impl->active_prompt
                                                       : impl->retained_prompt);
  else
    result = sl_prepare_native_output(self) == SL_OK ? 0 : -1;
  impl->output_reconcile_active = 0;
  return result == 0 ? SL_OK : SL_ERROR_IO;
}

static void sl_output_track_tail(sl_impl_t *impl, const char *bytes,
                                 size_t length) {
  size_t i;
  for (i = 0; i < length; i++) {
    unsigned char byte = (unsigned char)bytes[i];
    if (impl->output_ansi_state == 1) {
      impl->output_ansi_state = byte == '[' ? 2 : byte == ']' ? 3 : 0;
      continue;
    }
    if (impl->output_ansi_state == 2) {
      if (byte >= 0x40 && byte <= 0x7e)
        impl->output_ansi_state = 0;
      continue;
    }
    if (impl->output_ansi_state >= 3) {
      if (byte == 7 || (impl->output_ansi_state == 4 && byte == '\\'))
        impl->output_ansi_state = 0;
      else
        impl->output_ansi_state = byte == 0x1b ? 4 : 3;
      continue;
    }
    if (byte == 0x1b)
      impl->output_ansi_state = 1;
    else if (byte == '\n') {
      if (impl->output_trailing_newlines < 2)
        impl->output_trailing_newlines++;
    } else if (byte != '\r')
      impl->output_trailing_newlines = 0;
  }
}

/* SIGINT/EOF can restore raw mode while retaining a native stream. Borrow
 * only its output flags for this write, including when input and output share
 * a TTY whose modes it does not own. Never flush queued input. */
static int sl_output_write_native(sl_t *self, const char *bytes, size_t length,
                                  int row) {
  sl_impl_t *impl = sl_impl(self);
  struct termios output;
  tcflag_t original_flags = 0;
  int changed = 0, result;
  if (!impl->raw_active) {
    if (tcgetattr(impl->output_fd, &output) != 0) {
      sl_set_error(self, "failed to read native output terminal attributes");
      return -1;
    }
    original_flags = output.c_oflag;
    output.c_oflag = sl_native_output_flags(output.c_oflag);
    changed = output.c_oflag != original_flags;
    if (changed && tcsetattr(impl->output_fd, TCSANOW, &output) != 0) {
      sl_set_error(self, "failed to disable output kernel tab expansion");
      return -1;
    }
  }
  result = sl_surface_native_write(impl->output_surface, bytes, length, row,
                                   impl->rendered_cursor_col);
  if (changed) {
    output.c_oflag = original_flags;
    if (tcsetattr(impl->output_fd, TCSANOW, &output) != 0) {
      sl_set_error(self, "failed to restore native output terminal attributes");
      return -1;
    }
  }
  if (result != 0)
    sl_set_error(self, "failed to write native output");
  return result;
}

static void sl_backlog_drop_line(struct sl_output_backlog *backlog) {
  size_t first = SL_BACKLOG_BYTES - backlog->head, length;
  const char *end;
  if (first > backlog->used)
    first = backlog->used;
  end = memchr(backlog->bytes + backlog->head, '\n', first);
  if (end)
    length = (size_t)(end - (backlog->bytes + backlog->head)) + 1;
  else {
    end = memchr(backlog->bytes, '\n', backlog->used - first);
    length = first + (size_t)(end - backlog->bytes) + 1;
  }
  backlog->head = (backlog->head + length) % SL_BACKLOG_BYTES;
  backlog->used -= length;
  --backlog->lines;
}

/* The validator hands us complete units. LF cannot occur inside a supported
 * control, so evicting at LF also preserves ANSI and UTF-8 boundaries. */
static void sl_backlog_append(struct sl_output_backlog *backlog,
                              const char *bytes, size_t length) {
  while (length) {
    const char *end = memchr(bytes, '\n', length);
    size_t count = end ? (size_t)(end - bytes) + 1 : length;
    if (!backlog->dropping_line) {
      size_t tail, first;
      while (backlog->lines == SL_BACKLOG_LINES ||
             count > SL_BACKLOG_BYTES - backlog->used) {
        backlog->truncated = 1;
        if (!backlog->lines) {
          backlog->used = 0;
          backlog->dropping_line = 1;
          break;
        }
        sl_backlog_drop_line(backlog);
      }
      if (!backlog->dropping_line) {
        tail = (backlog->head + backlog->used) % SL_BACKLOG_BYTES;
        first = SL_BACKLOG_BYTES - tail;
        if (first > count)
          first = count;
        memcpy(backlog->bytes + tail, bytes, first);
        memcpy(backlog->bytes, bytes + first, count - first);
        backlog->used += count;
        if (end)
          ++backlog->lines;
      }
    }
    if (end)
      backlog->dropping_line = 0;
    length -= count;
    bytes += count;
  }
}

static int sl_output_flush_redirected(sl_t *self, const char *bytes,
                                      size_t length) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (length == 0)
    return SL_OK;
  if (sl_transcript_visible(self)) {
    sl_backlog_append(impl->output_backlog, bytes, length);
  } else if (sl_surface_is_native(impl->output_surface)) {
    int row;
    int written;
    /* Validation may span a resize after the session was prepared. Use the
     * current native geometry before addressing either output or input.
     * A physical resize can still race the subsequent VT write; this is an
     * accepted limitation, including ASCII. See the concurrent physical
     * resize exception in docs/softline-mdf-stream-design.md. */
    if (sl_native_resize_pending(impl) &&
        sl_prepare_native_output(self) != SL_OK)
      return SL_ERROR_IO;
    row = impl->rendered_rows > 0
              ? impl->rendered_top_row + impl->rendered_cursor_row
              : -1;
    /* Feed writes have no terminal round trip, including Unicode chunks. */
    written = sl_output_write_native(self, bytes, length, row);
    if (written != 0)
      return SL_ERROR_IO;
    impl->rendered_cursor_valid = row >= 0;
  } else if (sl_write_all(impl->output_fd, bytes, length) != 0) {
    sl_set_error(self, "failed to write live output");
    return SL_ERROR_IO;
  }
  sl_output_track_tail(impl, bytes, length);
  return SL_OK;
}

static int sl_output_write_validated(sl_t *self, const char *bytes,
                                     size_t length) {
  sl_impl_t *impl;
  sl_surface_t *validator;
  int result;
  char ready[4096];
  size_t ready_len;
  size_t i;
  impl = sl_impl(self);
  validator = sl_output_validator(impl);
  if (sl_transcript_visible(self)) {
    struct sl_output_backlog *backlog = sl_output_get_backlog(self);
    if (!backlog)
      return SL_ERROR_NOMEM;
    if (!validator) {
      if (!backlog->validator)
        backlog->validator = sl_surface_create_validator(-1);
      validator = backlog->validator;
      if (!validator) {
        sl_set_error(self, "failed to allocate deferred output validator");
        return SL_ERROR_NOMEM;
      }
    }
    sl_surface_set_osc8(validator, impl->osc8.enabled);
    backlog->osc8 |= impl->osc8.enabled;
  }
  ready_len = 0;
  for (i = 0; i < length; i++) {
    size_t accepted;
    result = sl_surface_validate(validator, bytes + i, 1, &accepted);
    if (result != 0) {
      impl->output_pending_len = 0;
      sl_surface_reset_partial(validator);
      if (sl_output_flush_redirected(self, ready, ready_len) != SL_OK)
        return SL_ERROR_IO;
      sl_set_error(
          self, "live output contains an unsupported or invalid byte sequence");
      return SL_ERROR_INVALID;
    }
    if (impl->output_pending_len > 0 || !sl_surface_complete(validator)) {
      if (impl->output_pending_len >= sizeof(impl->output_pending)) {
        impl->output_pending_len = 0;
        sl_surface_reset_partial(validator);
        if (sl_output_flush_redirected(self, ready, ready_len) != SL_OK)
          return SL_ERROR_IO;
        sl_set_error(self, "live output escape sequence is too long");
        return SL_ERROR_INVALID;
      }
      impl->output_pending[impl->output_pending_len++] = bytes[i];
      if (!sl_surface_complete(validator))
        continue;
      if (impl->output_pending_len > sizeof(ready) - ready_len) {
        if (sl_output_flush_redirected(self, ready, ready_len) != SL_OK)
          return SL_ERROR_IO;
        ready_len = 0;
      }
      if (impl->output_pending_len > sizeof(ready)) {
        result = sl_output_flush_redirected(self, impl->output_pending,
                                            impl->output_pending_len);
        impl->output_pending_len = 0;
        if (result != SL_OK)
          return result;
        continue;
      }
      memcpy(ready + ready_len, impl->output_pending, impl->output_pending_len);
      ready_len += impl->output_pending_len;
      impl->output_pending_len = 0;
    } else {
      if (ready_len == sizeof(ready)) {
        if (sl_output_flush_redirected(self, ready, ready_len) != SL_OK)
          return SL_ERROR_IO;
        ready_len = 0;
      }
      ready[ready_len++] = bytes[i];
    }
  }
  return sl_output_flush_redirected(self, ready, ready_len);
}

static int sl_output_stream_write_method(sl_t *self, const char *bytes,
                                         size_t length) {
  sl_impl_t *impl;
  int result, previous;
  impl = sl_impl(self);
  if (!impl || !impl->output_stream_active || (!bytes && length > 0)) {
    sl_set_error(self, "live output write requires an open stream and bytes");
    return SL_ERROR_INVALID;
  }
  if (length == 0)
    return SL_OK;
  previous = impl->output_write_active;
  impl->output_write_active = 1;
  result = !sl_transcript_visible(self) && isatty(impl->input_fd) &&
                   isatty(impl->output_fd)
               ? sl_prepare_native_output(self)
               : SL_OK;
  if (result == SL_OK)
    result = sl_output_write_validated(self, bytes, length);
  impl->output_write_active = previous;
  return result;
}

static int sl_quoted_prompt_styles(sl_impl_t *impl, char *prefix_style,
                                   size_t prefix_cap, char *text_style,
                                   size_t text_cap) {
  const sl_theme_palette_t *palette;
  sl_rgb_t prefix_color;
  sl_rgb_t text_color;
  char prefix_rgb[32];
  char text_rgb[32];
  int n;
  if (!isatty(impl->input_fd) || !isatty(impl->output_fd)) {
    prefix_style[0] = '\0';
    text_style[0] = '\0';
    return 0;
  }
  if (!impl->quoted_prompt_style_custom &&
      impl->prompt_theme == SL_PROMPT_THEME_PLAIN) {
    strcpy(prefix_style, "\033[2;90m");
    strcpy(text_style, "\033[3;97m");
    return 0;
  }
  if (!impl->quoted_prompt_style_custom &&
      impl->prompt_theme == SL_PROMPT_THEME_DEFAULT) {
    strcpy(prefix_style, "\033[2;90m");
    strcpy(text_style, "\033[3;96m");
    return 0;
  }
  palette = sl_theme_palette(impl->prompt_theme);
  if (!palette)
    return -1;
  if (impl->quoted_prompt_style_custom) {
    prefix_color.red = impl->quoted_prompt_style.prefix.red;
    prefix_color.green = impl->quoted_prompt_style.prefix.green;
    prefix_color.blue = impl->quoted_prompt_style.prefix.blue;
    text_color.red = impl->quoted_prompt_style.text.red;
    text_color.green = impl->quoted_prompt_style.text.green;
    text_color.blue = impl->quoted_prompt_style.text.blue;
  } else {
    prefix_color = palette->separator;
    text_color = palette->elements[0];
  }
  if (sl_rgb_style(prefix_rgb, sizeof(prefix_rgb), prefix_color, 0) != 0 ||
      sl_rgb_style(text_rgb, sizeof(text_rgb), text_color, 0) != 0)
    return -1;
  n = snprintf(prefix_style, prefix_cap, "\033[2m%s", prefix_rgb);
  if (n < 0 || (size_t)n >= prefix_cap)
    return -1;
  n = snprintf(text_style, text_cap, "\033[3m%s", text_rgb);
  return n >= 0 && (size_t)n < text_cap ? 0 : -1;
}

typedef struct sl_quote_output {
  sl_t *owner;
  int crlf;
  char bytes[4096];
  size_t len;
} sl_quote_output_t;

static int sl_quote_output_flush(sl_quote_output_t *output) {
  int result;
  if (output->len == 0)
    return SL_OK;
  result =
      sl_output_stream_write_method(output->owner, output->bytes, output->len);
  if (result == SL_OK)
    output->len = 0;
  return result;
}

static int sl_quote_output_append(sl_quote_output_t *output, const char *bytes,
                                  size_t len) {
  while (len > 0) {
    size_t available = sizeof(output->bytes) - output->len;
    size_t count = len < available ? len : available;
    int result;
    memcpy(output->bytes + output->len, bytes, count);
    output->len += count;
    bytes += count;
    len -= count;
    if (output->len == sizeof(output->bytes)) {
      result = sl_quote_output_flush(output);
      if (result != SL_OK)
        return result;
    }
  }
  return SL_OK;
}

static int sl_quoted_prompt_begin_row(sl_quote_output_t *output,
                                      const char *prefix,
                                      const char *prefix_style,
                                      const char *text_style) {
  const char *reset;
  int result;
  reset = prefix_style[0] ? "\033[0m" : "";
  result = sl_quote_output_append(output, reset, strlen(reset));
  if (result != SL_OK)
    return result;
  result = sl_quote_output_append(output, prefix_style, strlen(prefix_style));
  if (result != SL_OK)
    return result;
  result = sl_quote_output_append(output, prefix, strlen(prefix));
  if (result != SL_OK)
    return result;
  result = sl_quote_output_append(output, reset, strlen(reset));
  if (result != SL_OK)
    return result;
  return sl_quote_output_append(output, text_style, strlen(text_style));
}

static int sl_quoted_prompt_end_row(sl_quote_output_t *output,
                                    const char *text_style) {
  int result = sl_quote_output_append(output, "\033[0m", text_style[0] ? 4 : 0);
  if (result != SL_OK)
    return result;
  return sl_quote_output_append(output, output->crlf ? "\r\n" : "\n",
                                output->crlf ? 2 : 1);
}

static int sl_quoted_prompt_next_row(sl_quote_output_t *output,
                                     const char *prefix,
                                     const char *prefix_style,
                                     const char *text_style) {
  int result = sl_quoted_prompt_end_row(output, text_style);
  if (result != SL_OK)
    return result;
  return sl_quoted_prompt_begin_row(output, prefix, prefix_style, text_style);
}

static int sl_output_stream_write_quoted_prompt_impl(sl_t *self,
                                                     const char *text) {
  sl_impl_t *impl = sl_impl(self);
  const char *prefix;
  char prefix_style[64];
  char text_style[64];
  sl_quote_output_t output;
  size_t len;
  size_t pos;
  size_t space_run_end;
  size_t space_word_len;
  int space_word_width;
  int preceding_breaks;
  int width;
  int indent;
  int col;
  int result;
  if (!impl || !impl->output_stream_active ||
      !sl_quoted_prompt_text_valid(text)) {
    sl_set_error(
        self, "quoted prompt requires an open stream and printable UTF-8 text");
    return SL_ERROR_INVALID;
  }
  if (impl->output_pending_len ||
      (impl->output_surface && !sl_surface_complete(impl->output_surface))) {
    sl_set_error(self,
                 "quoted prompt requires complete preceding output bytes");
    return SL_ERROR_INVALID;
  }
  prefix = impl->quoted_prompt_prefix ? impl->quoted_prompt_prefix : "> ";
  indent = sl_text_width(prefix, strlen(prefix));
  width = sl_terminal_width(impl);
  if (indent >= width) {
    sl_set_error(
        self,
        "quoted prompt prefix leaves no room at the current output width");
    return SL_ERROR_INVALID;
  }
  for (pos = 0, len = strlen(text); pos < len;) {
    int cells;
    size_t n;
    n = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (n == 0)
      break;
    if (text[pos] != '\n' && text[pos] != '\t' && cells > width - indent) {
      sl_set_error(self,
                   "quoted prompt glyph is wider than space after prefix");
      return SL_ERROR_INVALID;
    }
    pos += n;
  }
  if (sl_quoted_prompt_styles(impl, prefix_style, sizeof(prefix_style),
                              text_style, sizeof(text_style)) != 0) {
    sl_set_error(self, "failed to style quoted prompt");
    return SL_ERROR;
  }
  /* A quoted user prompt is a distinct output record, never a producer link. */
  if (sl_transcript_visible(self)
          ? sl_surface_validated_hyperlink_active(sl_output_validator(impl))
          : sl_surface_hyperlink_active(impl->output_surface)) {
    result = sl_output_stream_write_method(self, "\033]8;;\033\\", 7);
    if (result != SL_OK)
      return result;
  }
  memset(&output, 0, sizeof(output));
  output.owner = self;
  output.crlf = sl_output_line_break(impl->output_fd)[0] == '\r';
  preceding_breaks = impl->output_trailing_newlines;
  if (preceding_breaks < 2) {
    result = sl_quote_output_append(&output, output.crlf ? "\r\n\r\n" : "\n\n",
                                    (size_t)(2 - preceding_breaks) *
                                        (output.crlf ? 2 : 1));
  } else if (output.crlf)
    result = sl_quote_output_append(&output, "\r", 1);
  else
    result = SL_OK;
  if (result != SL_OK)
    return result;
  result =
      sl_quoted_prompt_begin_row(&output, prefix, prefix_style, text_style);
  if (result != SL_OK)
    return result;
  len = strlen(text);
  col = indent;
  space_run_end = 0;
  space_word_len = 0;
  space_word_width = 0;
  for (pos = 0; pos < len;) {
    size_t n;
    int cells;
    if (text[pos] == '\n') {
      result =
          sl_quoted_prompt_next_row(&output, prefix, prefix_style, text_style);
      if (result != SL_OK)
        return result;
      col = indent;
      pos++;
      continue;
    }
    if (text[pos] == ' ' && col > indent) {
      size_t spaces;
      if (space_run_end <= pos) {
        space_run_end = pos;
        while (space_run_end < len && text[space_run_end] == ' ')
          space_run_end++;
        space_word_len = sl_next_word_len(text, len, space_run_end);
        space_word_width =
            sl_word_width(text, len, space_run_end, space_word_len);
      }
      spaces = space_run_end - pos;
      if (space_word_len > 0 && space_word_width <= width - indent &&
          (spaces > (size_t)width ||
           col + (int)spaces + space_word_width > width)) {
        result = sl_quoted_prompt_next_row(&output, prefix, prefix_style,
                                           text_style);
        if (result != SL_OK)
          return result;
        col = indent;
        pos += spaces;
        continue;
      }
    }
    if (sl_word_byte(text[pos]) && (pos == 0 || !sl_word_byte(text[pos - 1])) &&
        col > indent) {
      size_t word_len = sl_next_word_len(text, len, pos);
      int word_width = sl_word_width(text, len, pos, word_len);
      if (word_width <= width - indent && col + word_width > width) {
        result = sl_quoted_prompt_next_row(&output, prefix, prefix_style,
                                           text_style);
        if (result != SL_OK)
          return result;
        col = indent;
      }
    }
    n = sl_utf8_cluster_len_width(text, len, pos, &cells);
    if (n == 0)
      break;
    if (col >= width || (cells > 0 && col + cells > width)) {
      result =
          sl_quoted_prompt_next_row(&output, prefix, prefix_style, text_style);
      if (result != SL_OK)
        return result;
      col = indent;
    }
    if (text[pos] == '\t') {
      int spaces = 8 - col % 8;
      while (spaces-- > 0) {
        if (col >= width) {
          result = sl_quoted_prompt_next_row(&output, prefix, prefix_style,
                                             text_style);
          if (result != SL_OK)
            return result;
          col = indent;
        }
        result = sl_quote_output_append(&output, " ", 1);
        if (result != SL_OK)
          return result;
        col++;
      }
    } else {
      result = sl_quote_output_append(&output, text + pos, n);
      if (result != SL_OK)
        return result;
      col += cells;
    }
    pos += n;
  }
  result = sl_quoted_prompt_end_row(&output, text_style);
  if (result != SL_OK)
    return result;
  result = sl_quoted_prompt_end_row(&output, "");
  if (result != SL_OK)
    return result;
  return sl_quote_output_flush(&output);
}

static int sl_output_stream_write_quoted_prompt_method(sl_t *self,
                                                       const char *text) {
  sl_impl_t *impl = sl_impl(self);
  int previous, result;
  if (!impl)
    return SL_ERROR_INVALID;
  previous = impl->output_write_active;
  impl->output_write_active = 1;
  result = sl_output_stream_write_quoted_prompt_impl(self, text);
  impl->output_write_active = previous;
  return result;
}

static int sl_output_stream_end_impl(sl_t *self, int for_handoff) {
  sl_impl_t *impl;
  int prompt_origin, tty_pair;
  impl = sl_impl(self);
  if (!impl || !impl->output_stream_active) {
    sl_set_error(self, "no live output stream is open");
    return SL_ERROR_INVALID;
  }
  if (for_handoff &&
      (impl->active_readline || impl->terminal_active || impl->history_busy ||
       impl->watch_callback_depth || sl_backend_callback_active(impl) ||
       sl_transcript_visible(self))) {
    sl_set_error(self, "output handoff requires an idle editor");
    return SL_ERROR_INVALID;
  }
  tty_pair = isatty(impl->input_fd) && isatty(impl->output_fd);
  if (sl_surface_is_native(impl->output_surface) && !tty_pair) {
    if (!for_handoff)
      sl_terminal_abandon(self);
    return SL_ERROR_IO;
  }
  if (impl->output_pending_len ||
      (impl->output_surface && !sl_surface_complete(impl->output_surface))) {
    sl_set_error(self,
                 "live output ends in an incomplete ANSI or UTF-8 sequence");
    return SL_ERROR_INVALID;
  }
  if (sl_transcript_visible(self)) {
    impl->output_stream_active = 0;
    return SL_OK;
  }
  prompt_origin = impl->active_prompt && impl->rendered_rows > 0
                      ? impl->rendered_top_row
                      : -1;
  if (!sl_surface_is_native(impl->output_surface) && impl->active_prompt &&
      impl->rendered_rows > 0 && sl_render_clear_active(self) != 0) {
    sl_set_error(self, "failed to clear prompt when ending live output");
    return SL_ERROR_IO;
  }
  if (!tty_pair) {
    if (sl_surface_hyperlink_active(impl->output_surface) &&
        sl_output_stream_write_method(self, "\033]8;;\033\\", 7) != SL_OK)
      return SL_ERROR_IO;
    sl_surface_destroy(impl->output_surface);
    impl->output_surface = NULL;
  }
  impl->output_stream_active = 0;
  if (!impl->active_prompt && sl_surface_is_native(impl->output_surface)) {
    int flags = -1, result;
    int advances = sl_surface_native_exit_advances(impl->output_surface);
    if (for_handoff && (flags = sl_output_nonblocking(impl->output_fd)) < 0)
      return SL_ERROR_IO;
    result = sl_native_session_close(self, for_handoff);
    if (result == 0 && advances && impl->output_trailing_newlines < 2)
      impl->output_trailing_newlines++;
    if (flags >= 0 && fcntl(impl->output_fd, F_SETFL, flags) != 0)
      result = -1;
    if (result != 0)
      return SL_ERROR_IO;
    if (sl_disable_raw(self) != 0 && for_handoff) {
      impl->terminal_recovery_pending = 1;
      return SL_ERROR_IO;
    }
    return sl_show_cursor(impl) == 0 ? SL_OK : SL_ERROR_IO;
  }
  if (impl->active_prompt && prompt_origin >= 0 &&
      !sl_prompt_uses_absolute_rows(impl) &&
      sl_write_cursor_pos(impl->output_fd, prompt_origin, 0) != 0) {
    sl_set_error(self, "failed to position cursor before restoring prompt");
    (void)sl_show_cursor(impl);
    return SL_ERROR_IO;
  }
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0) {
    (void)sl_show_cursor(impl);
    return SL_ERROR_IO;
  }
  if (!impl->active_prompt && !sl_prompt_uses_absolute_rows(impl) &&
      isatty(impl->input_fd) && isatty(impl->output_fd) &&
      sl_write_cursor_pos(impl->output_fd,
                          sl_prompt_top(impl, sl_output_prompt_rows(impl)),
                          0) != 0) {
    sl_set_error(self, "failed to position cursor after live output");
    (void)sl_show_cursor(impl);
    return SL_ERROR_IO;
  }
  if (sl_show_cursor(impl) != 0) {
    sl_set_error(self, "failed to restore cursor after live output");
    return SL_ERROR_IO;
  }
  return SL_OK;
}

static int sl_output_stream_end_method(sl_t *self) {
  return sl_output_stream_end_impl(self, 0);
}

static int sl_output_stream_end_for_handoff_method(sl_t *self) {
  int result = sl_output_stream_end_impl(self, 1);
  if (result == SL_ERROR_IO)
    sl_terminal_abandon(self);
  return result;
}

static int sl_output_stream_begin_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  const char *banner;
  int result = sl_output_stream_begin_impl(self);

  if (result != SL_OK || !impl->startup_banner || !isatty(impl->input_fd) ||
      !isatty(impl->output_fd))
    return result;
  banner = impl->startup_banner;
  impl->startup_banner = NULL;
  if (!*banner)
    return SL_OK;

  result = sl_output_stream_write_method(self, banner, strlen(banner));
  if (result == SL_OK && impl->output_pending_len) {
    sl_set_error(self, "startup banner ends in an incomplete output sequence");
    result = SL_ERROR_INVALID;
  }
  if (result == SL_OK && !impl->output_trailing_newlines) {
    const char *line_break = sl_output_line_break(impl->output_fd);
    result =
        sl_output_stream_write_method(self, line_break, strlen(line_break));
  }
  if (result != SL_OK) {
    char error[SL_ERROR_LEN];
    memcpy(error, impl->error, sizeof(error));
    impl->output_pending_len = 0;
    sl_surface_reset_native_validation(sl_output_validator(impl));
    if (sl_output_stream_end_method(self) != SL_OK)
      sl_terminal_abandon(self);
    sl_set_error(self, error);
  }
  return result;
}

static int sl_print_above_backlog(sl_t *self, sl_stream_callback_t callback,
                                  void *userdata) {
  sl_impl_t *impl = sl_impl(self);
  int result, ended;
  if (!callback)
    return SL_ERROR_INVALID;
  result = sl_output_stream_begin_impl(self);
  if (result != SL_OK)
    return result;
  for (;;) {
    const char *bytes = NULL;
    size_t length = 0;
    result = callback(self, userdata, &bytes, &length);
    if (result != SL_OK || !length)
      break;
    result = sl_output_stream_write_method(self, bytes, length);
    if (result != SL_OK)
      break;
  }
  if (impl->output_pending_len) {
    if (result == SL_OK) {
      sl_set_error(self, "output ends in an incomplete ANSI or UTF-8 sequence");
      result = SL_ERROR_INVALID;
    }
    impl->output_pending_len = 0;
    sl_surface_reset_partial(sl_output_validator(impl));
  }
  ended = sl_output_stream_end_method(self);
  return result == SL_OK ? ended : result;
}

int sl_output_replay_transcript(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  struct sl_output_backlog *backlog = impl->output_backlog;
  int active, previous, display, result = SL_OK;
  size_t partial, first;
  if (!backlog)
    return SL_OK;
  impl->output_backlog = NULL;
  active = impl->output_stream_active;
  previous = impl->output_write_active;
  display = backlog->used || backlog->truncated;
  /* Restart validation for replay across the ring's wrap, then restore the
   * producer's trailing partial unit for the next live feed. */
  partial = impl->output_pending_len;
  memcpy(backlog->partial, impl->output_pending, partial);
  impl->output_pending_len = 0;
  impl->output_ansi_state = 0;
  impl->output_trailing_newlines = backlog->initial_newlines;
  sl_surface_reset_native_validation(impl->output_surface);
  if (!sl_surface_is_native(impl->output_surface) && (display || active)) {
    impl->output_stream_active = 0;
    result = sl_output_stream_begin_impl(self);
  }
  if (result == SL_OK && display)
    result = sl_prepare_native_output(self);
  impl->output_write_active = 1;
  sl_surface_set_osc8(impl->output_surface,
                      backlog->osc8 || impl->osc8.enabled);
  if (result == SL_OK && backlog->truncated) {
    if (sl_surface_hyperlink_active(impl->output_surface))
      result = sl_output_write_validated(self, "\033]8;;\033\\", 7);
    if (result == SL_OK) {
      const char *boundary =
          impl->output_trailing_newlines ? "\033[0m\r" : "\033[0m\r\n";
      result = sl_output_write_validated(self, boundary, strlen(boundary));
    }
  }
  if (result == SL_OK && backlog->used) {
    first = SL_BACKLOG_BYTES - backlog->head;
    if (first > backlog->used)
      first = backlog->used;
    result =
        sl_output_write_validated(self, backlog->bytes + backlog->head, first);
    if (result == SL_OK && first < backlog->used)
      result = sl_output_write_validated(self, backlog->bytes,
                                         backlog->used - first);
  }
  sl_surface_set_osc8(impl->output_surface, impl->osc8.enabled);
  if (result == SL_OK && partial)
    result = sl_output_write_validated(self, backlog->partial, partial);
  if (result == SL_OK && !active && impl->output_stream_active)
    result = sl_output_stream_end_method(self);
  impl->output_stream_active = active;
  impl->output_write_active = previous;
  sl_surface_destroy(backlog->validator);
  free(backlog);
  return result;
}

static ssize_t sl_read_terminal_byte(sl_impl_t *impl, char *ch,
                                     int timeout_ms) {
  fd_set readfds;
  struct timeval tv;
  int ready;
  if (!impl || !ch)
    return -1;
  if (timeout_ms < 0)
    return read(impl->input_fd, ch, 1);
  FD_ZERO(&readfds);
  FD_SET(impl->input_fd, &readfds);
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  ready = select(impl->input_fd + 1, &readfds, NULL, NULL, &tv);
  if (ready <= 0)
    return ready;
  return read(impl->input_fd, ch, 1);
}

static unsigned int sl_watch_poll_events(short revents) {
  unsigned int events;
  events = 0;
  if (revents & POLLIN)
    events |= SL_WATCH_READ;
  if (revents & POLLOUT)
    events |= SL_WATCH_WRITE;
  if (revents & (POLLERR | POLLNVAL))
    events |= SL_WATCH_ERROR;
  if (revents & POLLHUP)
    events |= SL_WATCH_HANGUP;
  return events;
}

static short sl_watch_requested_poll_events(unsigned int events) {
  short requested;
  requested = 0;
  if (events & SL_WATCH_READ)
    requested |= POLLIN;
  if (events & SL_WATCH_WRITE)
    requested |= POLLOUT;
  return requested;
}

static sl_watch_t *sl_watch_find(sl_impl_t *impl, sl_watch_id_t id) {
  int i;
  if (!impl || id == 0)
    return NULL;
  for (i = 0; i < SL_MAX_WATCHES; i++) {
    if (impl->watches[i].id == id)
      return &impl->watches[i];
  }
  return NULL;
}

static int sl_pending_input_take(sl_impl_t *impl, char *ch) {
  if (impl->input_lookahead) {
    *ch = (char)(impl->input_lookahead - 1);
    impl->input_lookahead = 0;
    return 1;
  }
  if (impl->pending_input_len == 0)
    return 0;
  *ch = impl->pending_input[0];
  impl->pending_input_len--;
  memmove(impl->pending_input, impl->pending_input + 1,
          impl->pending_input_len);
  return 1;
}

/* Wait for input and application-owned descriptors together. Watch callbacks
 * are always dispatched on this readline owner's thread. */
static int sl_form_focus_ready(const sl_impl_t *impl) {
  return impl->form_focus_pending && !sl_paste_in_progress(impl) &&
         !sl_backend_has_keys(impl);
}

static ssize_t sl_read_input_byte(sl_t *self, char *ch, int timeout_ms) {
  enum { SL_WATCH_DISPATCH_BUDGET = 8, SL_UI_TICK_CADENCE_MS = 100 };
  struct pollfd fds[SL_MAX_WATCHES + SL_IMAGE_PASTE_MAX_FDS + 1];
  sl_watch_id_t ids[SL_MAX_WATCHES + SL_IMAGE_PASTE_MAX_FDS + 1];
  unsigned int slots[SL_MAX_WATCHES + SL_IMAGE_PASTE_MAX_FDS + 1];
  sl_image_paste_wait_t image_wait;
  sl_impl_t *impl;
  int count;
  int i;
  int slot;
  int ready;
  int dispatched;
  int poll_timeout_ms;
  int64_t ui_deadline;
  int deadline_valid;
  int image_was_pending;
  struct timespec deadline_started;
  if (!self || !ch)
    return -1;
  impl = sl_impl(self);
  if (!impl)
    return -1;
  deadline_valid =
      timeout_ms > 0 && clock_gettime(CLOCK_MONOTONIC, &deadline_started) == 0;
retry:
  image_was_pending = sl_image_pending(impl);
  (void)sl_image_pump(self);
  /* Completion can retire the last deadline. Paint its edit before a
   * watch-only owner enters the next unbounded input wait. */
  if (image_was_pending && !sl_image_pending(impl) && impl->active_prompt &&
      sl_render_apply(self, impl->active_prompt) != 0) {
    errno = EIO;
    return -1;
  }
  if (sl_image_prepare(self, &image_wait) != SL_OK)
    return -1;
  errno = 0;
  if (sl_pending_input_take(impl, ch))
    return 1;
  sl_terminal_reap(impl);
  count = 1;
  fds[0].fd = impl->input_fd;
  fds[0].events = POLLIN;
  fds[0].revents = 0;
  ids[0] = 0;
  slots[0] = 0;
  for (i = 0; i < SL_MAX_WATCHES; i++) {
    sl_watch_t *watch;
    slot =
        (int)((impl->watch_dispatch_cursor + (unsigned int)i) % SL_MAX_WATCHES);
    watch = &impl->watches[slot];
    if (watch->id == 0)
      continue;
    fds[count].fd = watch->fd;
    fds[count].events = sl_watch_requested_poll_events(watch->events);
    fds[count].revents = 0;
    ids[count] = watch->id;
    slots[count] = (unsigned int)slot;
    count++;
  }
  for (i = 0; i < (int)image_wait.count; ++i) {
    fds[count].fd = image_wait.fds[i].fd;
    fds[count].events =
        sl_watch_requested_poll_events(image_wait.fds[i].events);
    fds[count].revents = 0;
    ids[count] = 0;
    slots[count++] = 0;
  }
  poll_timeout_ms = timeout_ms;
  if (deadline_valid) {
    struct timespec now;
    int64_t elapsed_ms;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
      elapsed_ms = (int64_t)(now.tv_sec - deadline_started.tv_sec) * 1000 +
                   (now.tv_nsec - deadline_started.tv_nsec) / 1000000;
      if (elapsed_ms >= timeout_ms)
        return sl_read_terminal_byte(impl, ch, 0);
      poll_timeout_ms = timeout_ms - (int)elapsed_ms;
    } else
      deadline_valid = 0;
  }
  /* Acquisition deadlines wake internal work, not the input continuation's
   * caller. If the clock is unavailable, retain a bounded terminal wait. */
  if ((timeout_ms <= 0 || deadline_valid) && image_wait.timeout_ms >= 0 &&
      (poll_timeout_ms < 0 || image_wait.timeout_ms < poll_timeout_ms))
    poll_timeout_ms = image_wait.timeout_ms;
  if (poll_timeout_ms < 0 && ((impl->request_queue_dispatch && !impl->len &&
                               !impl->history_search_active &&
                               sl_prompt_queue_dispatch_index(impl) >= 0) ||
                              (!impl->prompt_queue.approval_id &&
                               sl_prompt_approval_index(impl, 0) >= 0)))
    poll_timeout_ms = 0;
  if ((poll_timeout_ms < 0 || poll_timeout_ms > SL_UI_TICK_CADENCE_MS) &&
      (impl->terminal_children || impl->idle_callback ||
       impl->rendered_dialog || sl_transcript_visible(self) ||
       sl_surface_is_native(impl->output_surface) ||
       (impl->statusline.enabled && impl->statusline.spinner &&
        impl->statusline.busy)))
    poll_timeout_ms = SL_UI_TICK_CADENCE_MS;
  /* UI deadlines may wake the main read, but must not shorten an escape/UTF-8
   * sequence's own bounded read. */
  ui_deadline = impl->prompt_queue.display_deadline;
  if (impl->resize_deadline &&
      (!ui_deadline || impl->resize_deadline < ui_deadline))
    ui_deadline = impl->resize_deadline;
  if (timeout_ms < 0 && ui_deadline) {
    int64_t now = sl_queue_display_now();
    int64_t remaining = ui_deadline - now;
    int delay = now < 0 || remaining <= 0 ? 0
                : remaining > INT_MAX     ? INT_MAX
                                          : (int)remaining;
    if (poll_timeout_ms < 0 || delay < poll_timeout_ms)
      poll_timeout_ms = delay;
  }
  if (timeout_ms < 0 && impl->prompt_simulation.text) {
    int64_t now = sl_queue_display_now();
    int64_t remaining = impl->prompt_simulation.deadline - now;
    int delay = now < 0               ? 100
                : remaining <= 0      ? 0
                : remaining > INT_MAX ? INT_MAX
                                      : (int)remaining;
    if (poll_timeout_ms < 0 || delay < poll_timeout_ms)
      poll_timeout_ms = delay;
  }
  if (timeout_ms < 0 && sl_form_focus_ready(impl))
    poll_timeout_ms = 0;
  if (count == 1) {
    ssize_t input_ready;
    input_ready = sl_read_terminal_byte(impl, ch, poll_timeout_ms);
    if (input_ready == 0 && deadline_valid)
      goto retry;
    return input_ready;
  }
  ready = poll(fds, (nfds_t)count, poll_timeout_ms);
  if (ready == 0 && deadline_valid)
    goto retry;
  if (ready <= 0)
    return ready;
  /* A watch may have no output. An actual feed always reconciles any
   * outstanding resize before writing to the terminal. */
  if (impl->active_prompt && impl->rendered_rows > 0 &&
      sl_native_resize_pending(impl) &&
      sl_render_refresh(self, impl->active_prompt) != 0) {
    errno = EIO;
    return -1;
  }
  dispatched = 0;
  for (i = 1; i < count && dispatched < SL_WATCH_DISPATCH_BUDGET; i++) {
    sl_watch_t *watch;
    sl_watch_callback_t callback;
    sl_watch_event_t event;
    void *userdata;
    int rc;
    event.events = sl_watch_poll_events(fds[i].revents);
    if (event.events == 0)
      continue;
    watch = sl_watch_find(impl, ids[i]);
    if (!watch)
      continue;
    sl_refresh_scroll_region(self);
    callback = watch->callback;
    userdata = watch->userdata;
    event.id = watch->id;
    event.fd = watch->fd;
    impl->watch_callback_depth++;
    rc = callback(self, &event, userdata);
    impl->watch_callback_depth--;
    dispatched++;
    impl->watch_dispatch_cursor =
        (slots[i] + 1u) % (unsigned int)SL_MAX_WATCHES;
    if (rc != SL_OK) {
      if (impl->error[0] == '\0')
        sl_set_error(self, "external event callback failed");
      errno = EIO;
      return -1;
    }
  }
  /* A callback that completes this prompt leaves all concurrently received
   * input for the next prompt. */
  if (impl->request_submit || impl->request_cancel || impl->request_suspend) {
    errno = 0;
    return 0;
  }
  if (sl_pending_input_take(impl, ch))
    return 1;
  /* The terminal may also become ready while a watch callback runs. The poll
   * snapshot predates that callback, so refresh terminal readiness before an
   * idle completion can release a queued turn. */
  if (dispatched > 0) {
    ssize_t input_ready;
    input_ready = sl_read_terminal_byte(impl, ch, 0);
    if (input_ready != 0)
      return input_ready;
  }
  if (fds[0].revents != 0)
    return read(impl->input_fd, ch, 1);
  /* Continue servicing watches and acquisition during a bounded sequence,
   * retaining the original deadline across every internal wakeup. */
  if (timeout_ms > 0) {
    ssize_t input_ready;
    if (deadline_valid)
      goto retry;
    input_ready = sl_read_terminal_byte(impl, ch, timeout_ms);
    if (input_ready == 0)
      errno = 0;
    return input_ready;
  }
  errno = 0;
  return 0;
}

static ssize_t sl_read_escape_byte(sl_t *self, char *ch) {
  return sl_read_input_byte(self, ch, 100);
}

static int sl_decimal_append_int(int *value, char ch) {
  int digit;
  if (!value || ch < '0' || ch > '9')
    return -1;
  digit = ch - '0';
  if (*value > (INT_MAX - digit) / 10)
    return -1;
  *value = *value * 10 + digit;
  return 0;
}

static int sl_try_pin_scroll_region(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || !impl->live_scroll_region || impl->auto_scroll_pinned ||
      !impl->active_prompt || impl->rendered_rows < 1 ||
      !isatty(impl->input_fd) || !isatty(impl->output_fd))
    return 0;
  /* Clearing our relative frame lets the next paint reserve known rows. */
  if (sl_render_clear_active(self) != 0)
    return -1;
  return sl_render_apply(self, impl->active_prompt);
}

/* Late ordinary-readline ownership is acquired between producer callbacks,
 * never within a feed call. Multiple writes in one callback stay immediate. */
static void sl_refresh_scroll_region(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || impl->output_write_active || !impl->scroll_region_pin_pending ||
      sl_transcript_visible(self))
    return;
  impl->scroll_region_pin_pending = 0;
  if (impl->live_scroll_region && !sl_prompt_uses_absolute_rows(impl))
    (void)sl_try_pin_scroll_region(self);
}

static int sl_read_utf8_input(sl_t *self, char first, char *buf, size_t *len) {
  unsigned char c;
  size_t need;
  size_t i;
  if (!buf || !len)
    return -1;
  buf[0] = first;
  *len = 0;
  c = (unsigned char)first;
  if (c < 0x80) {
    *len = 1;
    return 0;
  }
  if (c >= 0xc2 && c <= 0xdf)
    need = 2;
  else if (c >= 0xe0 && c <= 0xef)
    need = 3;
  else if (c >= 0xf0 && c <= 0xf4)
    need = 4;
  else
    return 0;
  for (i = 1; i < need; i++) {
    char next;
    ssize_t n;
    n = sl_read_escape_byte(self, &next);
    if (n != 1)
      return 0;
    if (((unsigned char)next & 0xc0) != 0x80) {
      /* Decode it as the next key (or paste byte), including Escape/Enter. */
      sl_impl(self)->input_lookahead = (unsigned char)next + 1;
      return 0;
    }
    buf[i] = next;
  }
  if (sl_utf8_decode(buf, need, 0, NULL) == need)
    *len = need;
  return 0;
}

/* Both keys and paste bytes can straddle the deferred queue and the TTY.
 * A quiet terminal ends the drain, but only the paste delimiter ends paste. */
static ssize_t sl_read_key_start(sl_t *self, char *ch, int *idle_read) {
  sl_impl_t *impl = sl_impl(self);
  int draining = impl->draining_dialog || impl->prompt_queue.draining_inline;
  ssize_t n = sl_read_input_byte(self, ch, draining ? 0 : -1);
  /* A watch can end this read before checking the terminal for input. */
  *idle_read = n == 0 && !impl->request_submit && !impl->request_cancel &&
               !impl->request_suspend;
  if (*idle_read)
    impl->prompt_queue.draining_inline = 0;
  return n;
}

/* Replay an interrupted paste opener through the ordinary key decoder.
 * Its length identifies every consumed byte. A different suffix (for
 * example F9 after ESC[20) still follows the normal escape rules. */
static ssize_t sl_read_key_part(sl_t *self, char *ch, size_t *prefix) {
  static const char opener[] = "\033[200";
  sl_impl_t *impl = sl_impl(self);
  int resumed = impl->paste_begin_prefix > 1;
  ssize_t n;
  if (*prefix < impl->paste_begin_prefix) {
    *ch = opener[(*prefix)++];
    return 1;
  }
  /* A watch can enqueue the draft inside either read. Publish the bytes
   * already consumed, even when the sequence has never timed out. */
  impl->paste_begin_prefix = *prefix;
  n = resumed ? sl_read_input_byte(self, ch, -1)
              : sl_read_escape_byte(self, ch);
  /* These bytes invalidate the current sequence even after just Escape.
   * Decode them again as a new key, possibly the start of a paste. */
  if (n == 1 && (*ch == '\033' || *ch == SL_KEY_CTRL_C))
    impl->input_lookahead = (unsigned char)*ch + 1;
  if (n == 1)
    *prefix = *prefix && *prefix < sizeof(opener) - 1 && *ch == opener[*prefix]
                  ? *prefix + 1
                  : 0;
  /* Only a real timeout can resolve a lone Escape. A watch ending the
   * read leaves even that first byte for the decoder to finish. */
  impl->paste_begin_prefix =
      n != 1 && (*prefix > 1 || impl->request_suspend || impl->request_cancel ||
                 impl->request_submit)
          ? *prefix
          : 0;
  return n;
}

static int sl_read_key(sl_t *self, int *idle_read) {
  sl_impl_t *impl = sl_impl(self);
  size_t prefix = 1;
  int resumed = impl->paste_begin_prefix != 0;
  char ch;
  if (!resumed) {
    if (sl_read_key_start(self, &ch, idle_read) <= 0)
      return SL_KEY_NONE;
    if (ch != '\033')
      return (int)(unsigned char)ch;
  }
  if (sl_read_key_part(self, &ch, &prefix) <= 0)
    return impl->paste_begin_prefix ? SL_KEY_NONE : SL_KEY_ESCAPE;
  if (ch == '\033') {
    /* A fresh sequence supersedes an Escape left over from suspension.
     * Within one read, deliver Escape and leave the next key in lookahead. */
    return resumed ? SL_KEY_UNKNOWN : SL_KEY_ESCAPE;
  }
  if (ch == 'b')
    return SL_KEY_ALT_B;
  if (ch == 'f')
    return SL_KEY_ALT_F;
  if (ch == '\r')
    return SL_KEY_ALT_ENTER;
  if (ch == 127 || ch == 8)
    return SL_KEY_ALT_BACKSPACE;
  if (ch != '[' && ch != 'O') {
    if (ch >= 'a' && ch <= 'z')
      return SL_KEY_ALT_BASE + (unsigned char)ch;
    if (ch >= 'A' && ch <= 'Z')
      return SL_KEY_ALT_BASE + (unsigned char)ch;
    return SL_KEY_UNKNOWN;
  }
  if (sl_read_key_part(self, &ch, &prefix) <= 0)
    return impl->paste_begin_prefix ? SL_KEY_NONE : SL_KEY_UNKNOWN;
  switch (ch) {
  case 'Z':
    return SL_KEY_BACKTAB;
  case 'A':
    return SL_KEY_UP;
  case 'B':
    return SL_KEY_DOWN;
  case 'C':
    return SL_KEY_RIGHT;
  case 'D':
    return SL_KEY_LEFT;
  case 'H':
    return SL_KEY_HOME;
  case 'F':
    return SL_KEY_END;
  case 'P':
    return SL_KEY_F1;
  case 'Q':
    return SL_KEY_F2;
  case 'R':
    return SL_KEY_F3;
  case 'S':
    return SL_KEY_F4;
  }
  if (ch >= '0' && ch <= '9') {
    int code;
    int modifier;
    int overflow;
    code = ch - '0';
    modifier = 0;
    overflow = 0;
    while (sl_read_key_part(self, &ch, &prefix) == 1) {
      if (ch == '~')
        break;
      if (ch == ';') {
        while (sl_read_key_part(self, &ch, &prefix) == 1) {
          if (ch < '0' || ch > '9')
            break;
          if (!overflow && sl_decimal_append_int(&modifier, ch) != 0)
            overflow = 1;
        }
        break;
      }
      if (ch < '0' || ch > '9')
        break;
      if (!overflow && sl_decimal_append_int(&code, ch) != 0)
        overflow = 1;
    }
    if (impl->paste_begin_prefix)
      return SL_KEY_NONE;
    if (overflow)
      return SL_KEY_UNKNOWN;
    if (ch == 'u') {
      if (code == 13 && modifier == 5)
        return SL_KEY_CTRL_ENTER;
      return SL_KEY_UNKNOWN;
    }
    if (ch == '~') {
      if (code == 3)
        return SL_KEY_DELETE;
      if (code == 5)
        return SL_KEY_PAGE_UP;
      if (code == 6)
        return SL_KEY_PAGE_DOWN;
      if (code == 11)
        return SL_KEY_F1;
      if (code == 12)
        return SL_KEY_F2;
      if (code == 13)
        return SL_KEY_F3;
      if (code == 14)
        return SL_KEY_F4;
      if (code == 15)
        return SL_KEY_F5;
      if (code == 17)
        return SL_KEY_F6;
      if (code == 18)
        return SL_KEY_F7;
      if (code == 19)
        return SL_KEY_F8;
      if (code == 20)
        return SL_KEY_F9;
      if (code == 21)
        return SL_KEY_F10;
      if (code == 1 || code == 7)
        return SL_KEY_HOME;
      if (code == 4 || code == 8)
        return SL_KEY_END;
      if (code == 200)
        return SL_KEY_PASTE_BEGIN;
      if (code == 201)
        return SL_KEY_PASTE_END;
    }
  }
  return SL_KEY_UNKNOWN;
}

static int sl_read_paste_input(sl_t *self, char *buf, size_t *len,
                               int *idle_read) {
  static const char paste_end[] = "\033[201~";
  sl_impl_t *impl = sl_impl(self);
  char ch;
  ssize_t n;
  size_t i;
  *len = 0;
  n = sl_read_key_start(self, &ch, idle_read);
  if (n <= 0)
    return SL_KEY_NONE;
  i = impl->paste_end_prefix;
  if (i) {
    /* A watch or timeout interrupted a delimiter. Only bytes matching
     * paste_end were consumed, so the length identifies them exactly. */
    impl->paste_end_prefix = 0;
    memcpy(buf, paste_end, i);
    *len = i;
  } else if (ch != '\033') {
    if (ch)
      (void)sl_read_utf8_input(self, ch == '\r' ? '\n' : ch, buf, len);
    return SL_KEY_UNKNOWN;
  }
  for (;;) {
    if (!ch)
      return SL_KEY_UNKNOWN;
    if (ch != paste_end[i]) {
      /* Return the literal prefix first. The next byte may start a
       * character or another delimiter. */
      impl->input_lookahead = (unsigned char)ch + 1;
      return SL_KEY_UNKNOWN;
    }
    buf[i] = ch;
    *len = i + 1;
    if (++i == sizeof(paste_end) - 1)
      break;
    n = sl_read_escape_byte(self, &ch);
    if (n != 1) {
      impl->paste_end_prefix = i;
      *len = 0;
      return SL_KEY_NONE;
    }
  }
  *len = 0;
  return SL_KEY_PASTE_END;
}

static char *sl_readline_plain(sl_t *self, const char *prompt) {
  sl_impl_t *impl;
  char *result;
  char ch;
  int got;
  (void)prompt;
  impl = sl_impl(self);
  if (!impl)
    return NULL;
  sl_set_readline_status(self, SL_READLINE_NONE);
  if (sl_buf_set(self, "") != 0) {
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  got = 0;
  for (;;) {
    ssize_t nread = read(impl->input_fd, &ch, 1);
    if (nread == 0)
      break;
    if (nread < 0) {
      if (errno == EINTR)
        continue;
      sl_set_error(self, "failed to read input");
      sl_set_readline_status(self, SL_READLINE_ERROR);
      return NULL;
    }
    if (impl->plain_skip_lf) {
      impl->plain_skip_lf = 0;
      if (ch == '\n')
        continue;
    }
    got = 1;
    if (ch == '\r' || ch == '\n') {
      impl->plain_skip_lf = ch == '\r';
      break;
    }
    if (ch == 4 && impl->len == 0) {
      sl_set_readline_status(self, SL_READLINE_EOF);
      return NULL;
    }
    if (sl_buf_insert(self, impl->len, &ch, 1) != 0 &&
        impl->len < impl->line_max_len) {
      sl_set_readline_status(self, SL_READLINE_ERROR);
      return NULL;
    }
  }
  if (!got && impl->len == 0) {
    sl_set_readline_status(self, SL_READLINE_EOF);
    return NULL;
  }
  result = sl_prepare_prompt_method(self, impl->buf);
  if (!result) {
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  if (impl->history_auto_add && sl_history_add_impl(self, result) != SL_OK) {
    free(result);
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  sl_set_readline_status(self, SL_READLINE_SUBMITTED);
  return result;
}

static void sl_history_nav_start(sl_t *self) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return;
  if (impl->history_index == -1) {
    free(impl->history_edit);
    impl->history_edit = sl_strdup(impl->buf);
    impl->history_index = impl->history.len;
  }
}

void sl_history_nav_reset(sl_impl_t *impl) {
  if (!impl)
    return;
  free(impl->history_edit);
  impl->history_edit = NULL;
  impl->history_index = -1;
}

static void sl_history_nav(sl_t *self, int dir) {
  sl_impl_t *impl;
  int next;
  impl = sl_impl(self);
  if (!impl || impl->history.len == 0)
    return;
  sl_history_nav_start(self);
  next = impl->history_index + dir;
  if (next < 0)
    next = 0;
  if (next > impl->history.len)
    next = impl->history.len;
  if (next == impl->history.len) {
    if (sl_buf_set(self, impl->history_edit ? impl->history_edit : "") == 0)
      sl_history_nav_reset(impl);
  } else if (sl_buf_set(self, impl->history.items[next]) == 0)
    impl->history_index = next;
}

static void sl_history_search_cleanup(sl_t *self, sl_history_search_t *search) {
  sl_impl_t *impl = sl_impl(self);
  if (impl)
    impl->history_search_active = 0;
  if (!search)
    return;
  free(search->saved);
  free(search->query);
  free(search->prompt);
  memset(search, 0, sizeof(*search));
  search->match_index = -1;
}

static int sl_history_search_reserve(sl_history_search_t *search, size_t need) {
  size_t cap;
  char *next;
  if (need <= search->query_cap)
    return 0;
  cap = search->query_cap ? search->query_cap : 32;
  while (cap < need) {
    if (cap > ((size_t)-1) / 2)
      return -1;
    cap *= 2;
  }
  next = (char *)realloc(search->query, cap);
  if (!next)
    return -1;
  search->query = next;
  search->query_cap = cap;
  return 0;
}

static int sl_history_search_append(sl_history_search_t *search,
                                    const char *bytes, size_t len) {
  if (!search || !bytes)
    return -1;
  if (sl_history_search_reserve(search, search->query_len + len + 1) != 0)
    return -1;
  memcpy(search->query + search->query_len, bytes, len);
  search->query_len += len;
  search->query[search->query_len] = '\0';
  return 0;
}

/* A search prompt occupies one line. Keep printable text from the decoded
 * paste chunk and ignore control bytes, including literal escape prefixes. */
static int sl_history_search_paste(sl_history_search_t *search, char *bytes,
                                   size_t len, size_t limit) {
  size_t i, length = 0;
  for (i = 0; i < len; ++i)
    if ((unsigned char)bytes[i] >= 32 && bytes[i] != 127)
      bytes[length++] = bytes[i];
  if (!length || length > limit - search->query_len)
    return 0;
  if (sl_history_search_append(search, bytes, length) != 0)
    return -1;
  return (int)length;
}

static void sl_history_search_backspace(sl_history_search_t *search) {
  size_t prev_len;
  if (!search || search->query_len == 0)
    return;
  prev_len = sl_utf8_prev_cluster_len(search->query, search->query_len);
  search->query_len -= prev_len;
  search->query[search->query_len] = '\0';
}

static int sl_history_search_item_matches(const char *item, const char *query) {
  if (!item || !query)
    return 0;
  if (query[0] == '\0')
    return 1;
  return strstr(item, query) != NULL;
}

static int sl_history_search_find_from(sl_history_t *history, const char *query,
                                       int start, int stop) {
  int i;
  if (!history || history->len <= 0)
    return -1;
  if (start >= history->len)
    start = history->len - 1;
  if (stop < 0)
    stop = 0;
  for (i = start; i >= stop; i--) {
    if (sl_history_search_item_matches(history->items[i], query))
      return i;
  }
  return -1;
}

static int sl_history_search_find(sl_impl_t *impl, sl_history_search_t *search,
                                  int repeat) {
  int found;
  if (!impl || !search)
    return -1;
  if (impl->history.len <= 0)
    return -1;
  if (repeat && search->has_match && search->match_index >= 0 &&
      search->match_index < impl->history.len) {
    found = sl_history_search_find_from(&impl->history, search->query,
                                        search->match_index - 1, 0);
    if (found >= 0)
      return found;
    found = sl_history_search_find_from(&impl->history, search->query,
                                        impl->history.len - 1,
                                        search->match_index + 1);
    if (found >= 0)
      return found;
    if (sl_history_search_item_matches(impl->history.items[search->match_index],
                                       search->query))
      return search->match_index;
    return -1;
  }
  return sl_history_search_find_from(&impl->history, search->query,
                                     impl->history.len - 1, 0);
}

static int sl_history_search_update_prompt(sl_history_search_t *search) {
  const char *prefix;
  const char *suffix;
  size_t len;
  char *prompt;
  if (!search)
    return -1;
  prefix = search->has_match ? "(r-search)`" : "(failed)`";
  suffix = "': ";
  len = strlen(prefix) + search->query_len + strlen(suffix) + 1;
  prompt = (char *)malloc(len);
  if (!prompt)
    return -1;
  memcpy(prompt, prefix, strlen(prefix));
  memcpy(prompt + strlen(prefix), search->query, search->query_len);
  memcpy(prompt + strlen(prefix) + search->query_len, suffix,
         strlen(suffix) + 1);
  free(search->prompt);
  search->prompt = prompt;
  return 0;
}

static int sl_history_search_refresh(sl_t *self, sl_history_search_t *search,
                                     int repeat) {
  sl_impl_t *impl;
  int found;
  impl = sl_impl(self);
  if (!impl || !search || !impl->history_search_active)
    return -1;
  found = sl_history_search_find(impl, search, repeat);
  if (found >= 0) {
    search->has_match = 1;
    search->match_index = found;
    if (sl_buf_set(self, impl->history.items[found]) != 0)
      return -1;
  } else {
    search->has_match = 0;
    search->match_index = -1;
    if (sl_buf_set(self, search->saved ? search->saved : "") != 0)
      return -1;
  }
  return sl_history_search_update_prompt(search);
}

static int sl_history_search_start(sl_t *self, sl_history_search_t *search) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !search)
    return -1;
  if (!impl->history_search_active) {
    sl_history_search_cleanup(self, search);
    search->saved = sl_strdup(impl->buf);
    if (!search->saved)
      return -1;
    if (sl_history_search_reserve(search, 1) != 0)
      return -1;
    search->query[0] = '\0';
    search->query_len = 0;
    search->match_index = -1;
    impl->history_search_active = 1;
  }
  return sl_history_search_refresh(self, search, search->has_match);
}

static int sl_history_search_cancel(sl_t *self, sl_history_search_t *search) {
  int rc;
  rc = 0;
  if (search && sl_history_search_active_impl(self))
    rc = sl_buf_set(self, search->saved ? search->saved : "");
  sl_history_search_cleanup(self, search);
  return rc;
}

static int sl_history_search_accept(sl_t *self, sl_history_search_t *search) {
  sl_impl_t *impl = sl_impl(self);
  if (impl && impl->history_search_active)
    sl_edit_clear_undo(&impl->edit);
  sl_history_search_cleanup(self, search);
  return 0;
}

static int sl_dispatch_key_binding(sl_t *self, int key,
                                   sl_key_action_t *action) {
  sl_impl_t *impl;
  sl_key_binding_t *binding;
  impl = sl_impl(self);
  if (!impl || !action)
    return SL_ERROR_INVALID;
  binding = sl_find_key_binding(impl, (sl_key_t)key);
  if (!binding)
    return SL_OK;
  *action = SL_KEY_ACTION_HANDLED;
  return binding->callback(self, (sl_key_t)key, binding->userdata, action);
}

static int sl_prompt_queue_enqueue_draft_method(sl_t *self);

static int sl_prompt_queue_draft_adds_history(const sl_impl_t *impl) {
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  return impl->history_auto_add &&
         (!queue->editing.history_recorded ||
          (!queue->policy_callback && !queue->editing.info.policy.enqueue));
}

/* Deliberate submissions and replacements share host policy validation. */
static int sl_prompt_queue_classify(sl_t *self, const char *text,
                                    sl_prompt_queue_mode_t mode,
                                    sl_prompt_queue_policy_t *policy) {
  sl_prompt_queue_t *queue = &sl_impl(self)->prompt_queue;
  int managed = policy->enqueue;
  int rc =
      queue->policy_callback(self, text, mode, policy, queue->policy_userdata);
  if (rc != SL_OK) {
    sl_set_error(self, "prompt queue policy rejected submission");
    return rc;
  }
  if ((policy->enqueue != 0 && policy->enqueue != 1) ||
      (policy->independent != 0 && policy->independent != 1) ||
      (policy->executable != 0 && policy->executable != 1) ||
      (!policy->enqueue && policy->independent)) {
    sl_set_error(self, "prompt queue policy fields must be valid booleans");
    return SL_ERROR_INVALID;
  }
  /* Editing a managed entry retains admission through the queue. */
  if (managed)
    policy->enqueue = 1;
  return SL_OK;
}

/* Passive enqueue preserves the cancellation stop. A requeued edit keeps
 * its reserved identity and position. */
static int sl_prompt_queue_admit(sl_t *self, sl_prompt_queue_mode_t mode,
                                 int queue_dispatch, int key, int *admitted,
                                 char **delivered) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_t *queue = &impl->prompt_queue;
  sl_prompt_queue_policy_t policy = {0, 0, 1};
  int rc, editing = queue->editing.info.id != 0;
  int promote = mode == SL_PROMPT_QUEUE_MODE_STEER;
  int approve = editing && promote && queue->editing.info.held;
  int busy_turn = queue->profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS &&
                  impl->statusline.busy &&
                  (promote || (key == SL_KEY_ENTER &&
                               queue->keys.enqueue_draft == SL_KEY_ENTER));
  int index = editing ? queue->editing_index : queue->len;
  *admitted = 0;
  if (sl_image_pending(impl))
    return SL_ERROR_NOT_READY;
  if (!queue->enabled || sl_prompt_is_empty(impl))
    return SL_OK;
  if (approve &&
      sl_prompt_queue_require_fifo(self, impl, &queue->editing.info) != SL_OK)
    return SL_ERROR_INVALID;
  if (editing) {
    policy = queue->editing.info.policy;
    if (mode == SL_PROMPT_QUEUE_MODE_QUEUED)
      mode = queue->editing.info.mode;
  }
  if (queue->policy_callback) {
    char *text = sl_prepare_prompt_method(self, impl->buf);
    if (!text) {
      sl_set_error(self, "failed to prepare prompt for queue policy");
      return SL_ERROR_NOMEM;
    }
    rc = sl_prompt_queue_classify(self, text, mode, &policy);
    free(text);
    if (rc != SL_OK)
      return rc;
  }
  if (!policy.enqueue && !editing && !busy_turn)
    return SL_OK;
  /* Ordinary submission in the default editor returns eligible recalled
   * edits directly when the automatic dispatcher cannot deliver them. */
  if ((!queue_dispatch ||
       !sl_prompt_queue_dispatches(queue, &queue->editing.info)) &&
      !policy.enqueue && queue->profile == SL_PROMPT_QUEUE_PROFILE_DEFAULT &&
      !promote && !queue->policy_callback && policy.executable &&
      !queue->editing.info.held && !queue->editing.info.stopped &&
      !sl_prompt_queue_blocked_before(queue, &queue->editing.info, index))
    return SL_OK;
  if (editing && promote &&
      (!impl->statusline.busy ||
       (queue->profile == SL_PROMPT_QUEUE_PROFILE_DEFAULT &&
        !policy.enqueue))) {
    sl_prompt_queue_entry_info_t pending = queue->editing.info;
    pending.mode = mode;
    pending.policy = policy;
    pending.stopped = 0;
    if (approve)
      pending.held = 0;
    if (sl_prompt_queue_entry_eligible(queue, &pending, index)) {
      char *text = sl_prepare_prompt_method(self, impl->buf);
      if (!text) {
        sl_set_error(self, "failed to prepare promoted draft");
        return SL_ERROR_NOMEM;
      }
      if (sl_buf_set(self, "") != 0) {
        free(text);
        sl_set_error(self, "failed to clear promoted draft");
        return SL_ERROR;
      }
      /* Keep the original in its reserved slot until readline succeeds. */
      *delivered = text;
      *admitted = 1;
      return SL_OK;
    }
  }
  rc = sl_prompt_queue_enqueue_draft_method(self);
  if (rc != SL_OK)
    return rc;
  /* The committed entry occupies its original reserved position after edit. */
  queue->items[index].info.policy = policy;
  queue->items[index].info.mode = mode;
  if (approve) {
    queue->items[index].info.held = 0;
    if (queue->approval_id == queue->items[index].info.id)
      queue->approval_id = 0;
  }
  if (!editing || promote)
    queue->items[index].info.stopped = 0;
  sl_prompt_queue_schedule(impl);
  *admitted = 1;
  return SL_OK;
}

static void sl_prompt_queue_bell(sl_impl_t *impl) {
  if (impl)
    (void)write(impl->output_fd, "\a", 1);
}

static int sl_prompt_queue_steer_key(const sl_prompt_queue_keys_t *keys,
                                     int key) {
  return keys->submit_or_promote_newest != SL_KEY_NONE &&
         key == (int)keys->submit_or_promote_newest;
}

/* A submitted steer edit can be delivered immediately, regardless of whether
 * the submit came from a built-in key action or a binding. */
static void sl_prompt_queue_submit_draft(sl_t *self, int key,
                                         int queue_dispatch, int *handled,
                                         char **delivered) {
  int steer = sl_prompt_queue_steer_key(&sl_impl(self)->prompt_queue.keys, key);
  if (sl_prompt_queue_admit(self,
                            steer ? SL_PROMPT_QUEUE_MODE_STEER
                                  : SL_PROMPT_QUEUE_MODE_QUEUED,
                            queue_dispatch, key, handled, delivered) != SL_OK) {
    *handled = 1;
    sl_prompt_queue_bell(sl_impl(self));
  }
}

int sl_queue_cached_edit_begin(sl_t *self, int index) {
  sl_impl_t *impl = sl_impl(self);
  if (sl_prompt_queue_require_fifo(
          self, impl, &impl->prompt_queue.items[index].info) != SL_OK) {
    sl_prompt_queue_bell(impl);
    return SL_OK;
  }
  if (sl_buf_set(self, impl->prompt_queue.items[index].text) != 0) {
    sl_set_error(self, "failed to restore queued draft into editor");
    return SL_ERROR_NOMEM;
  }
  impl->prompt_queue.editing = impl->prompt_queue.items[index];
  impl->prompt_queue.editing_index = index;
  (void)sl_prompt_queue_take_raw(&impl->prompt_queue, index);
  impl->prompt_queue.approval_id = 0;
  sl_history_nav_reset(impl);
  return SL_OK;
}

static int sl_prompt_queue_edit_at(sl_t *self, int index) {
  sl_impl_t *impl = sl_impl(self);
  if (impl->backend)
    return sl_backend_action(self, impl->prompt_queue.items[index].info.id,
                             SL_QUEUE_BEGIN_EDIT);
  return sl_queue_cached_edit_begin(self, index);
}

static int sl_handle_prompt_queue_key(sl_t *self, int key, int queue_dispatch,
                                      int *handled, int *submit,
                                      char **promoted, int *edit_promoted) {
  sl_impl_t *impl;
  sl_prompt_queue_keys_t *keys;
  int rc, enqueue_key, steer_key, submit_key;
  if (handled)
    *handled = 0;
  if (submit)
    *submit = 0;
  if (!self || !handled || !submit || !promoted)
    return SL_ERROR_INVALID;
  impl = sl_impl(self);
  if (!sl_prompt_queue_enabled(impl))
    return SL_OK;
  keys = &impl->prompt_queue.keys;
  enqueue_key =
      keys->enqueue_draft != SL_KEY_NONE && key == (int)keys->enqueue_draft;
  steer_key = sl_prompt_queue_steer_key(keys, key);
  submit_key = key == SL_KEY_ENTER || enqueue_key || steer_key;
  if (sl_image_pending(impl) && submit_key) {
    *handled = 1;
    sl_set_error(self, "image upload is pending");
    sl_prompt_queue_bell(impl);
    return SL_OK;
  }
  if (enqueue_key || steer_key ||
      (keys->edit_newest != SL_KEY_NONE && key == (int)keys->edit_newest)) {
    if (sl_completion_finish(self) != SL_OK)
      return SL_ERROR;
  }
  /* A whitespace-only draft participates in the same intentional keyboard
   * actions as an empty draft, including promotion and edit deletion. */
  if (submit_key && impl->len && sl_prompt_is_empty(impl) &&
      sl_buf_set(self, "") != 0) {
    sl_set_error(self, "failed to clear whitespace-only submission");
    return SL_ERROR_NOMEM;
  }
  if (impl->backend) {
    if (submit_key) {
      *handled = 1;
      if (!impl->len && !impl->prompt_queue.editing.info.id && steer_key)
        rc = sl_backend_promote_newest(self);
      else
        rc = sl_backend_submit(self, steer_key ? SL_PROMPT_QUEUE_MODE_STEER
                                               : SL_PROMPT_QUEUE_MODE_QUEUED);
      if (rc != SL_OK)
        sl_prompt_queue_bell(impl);
    } else if (keys->edit_newest != SL_KEY_NONE &&
               key == (int)keys->edit_newest) {
      *handled = 1;
      if (sl_backend_edit_newest(self) != SL_OK)
        sl_prompt_queue_bell(impl);
    }
    return SL_OK;
  }
  /* Empty edits still own a queue entry. Route every keyboard submission
   * or requeue through the same deletion gate as sl_submit().
   */
  if (impl->len == 0 && impl->prompt_queue.editing.info.id && submit_key) {
    *handled = 1;
    *submit = 1;
    return SL_OK;
  }
  if (impl->len && (key == SL_KEY_ENTER || steer_key)) {
    sl_prompt_queue_submit_draft(self, key, queue_dispatch, handled, promoted);
    if (*promoted)
      *edit_promoted = 1;
    if (*handled)
      return SL_OK;
  }
  if (enqueue_key) {
    if (impl->prompt_queue.profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS &&
        !impl->statusline.busy) {
      if (impl->len == 0) {
        *handled = 1;
        sl_prompt_queue_bell(impl);
      }
      return SL_OK;
    }
    *handled = 1;
    if (impl->len == 0) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    rc = sl_prompt_queue_enqueue_draft_method(self);
    if (rc == SL_ERROR_FULL) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    return rc;
  }
  if (keys->edit_newest != SL_KEY_NONE && (sl_key_t)key == keys->edit_newest) {
    *handled = 1;
    if (impl->len != 0 || impl->prompt_queue.editing.info.id) {
      sl_set_error(self,
                   "active draft is not empty; queued draft was not replaced");
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    if (impl->prompt_queue.len == 0) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    return sl_prompt_queue_edit_at(self, impl->prompt_queue.len - 1);
  }
  if (steer_key) {
    *handled = 1;
    if (impl->len == 0 && impl->prompt_queue.len &&
        impl->prompt_queue.items[impl->prompt_queue.len - 1]
            .info.policy.enqueue) {
      return sl_prompt_queue_promote(self, (size_t)impl->prompt_queue.len - 1);
    }
    if (impl->prompt_queue.profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS &&
        impl->statusline.busy) {
      if (impl->prompt_queue.len == 0) {
        sl_prompt_queue_bell(impl);
        return SL_OK;
      }
      return sl_prompt_queue_promote(self, (size_t)impl->prompt_queue.len - 1);
    }
    if (impl->len != 0) {
      *submit = 1;
      return SL_OK;
    }
    if (impl->prompt_queue.len == 0) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    if (impl->prompt_queue.items[impl->prompt_queue.len - 1].info.held) {
      sl_set_error(self, "queued prompt requires explicit approval");
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    /* Promotion is explicit, but never waives execution readiness. A managed
     * entry resumes only itself; legacy promotion keeps new-turn behavior. */
    if (!impl->prompt_queue.items[impl->prompt_queue.len - 1]
             .info.policy.executable) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    rc = sl_prompt_queue_take_promoted(
        self, (size_t)(impl->prompt_queue.len - 1), promoted);
    if (rc == SL_ERROR_INVALID) {
      sl_prompt_queue_bell(impl);
      return SL_OK;
    }
    return rc;
  }
  return SL_OK;
}

static int sl_kill_draft(sl_t *self, size_t start, size_t end, int backward) {
  sl_impl_t *impl = sl_impl(self);
  char *text;
  size_t len;
  if (start == end) {
    impl->edit.command = SL_EDIT_OTHER;
    return 0;
  }
  text = sl_edit_prepare_kill(&impl->edit, impl->buf + start, end - start,
                              backward, &len);
  if (!text || sl_buf_delete(self, start, end - start) != 0) {
    free(text);
    impl->edit.command = SL_EDIT_OTHER;
    sl_set_error(self, "failed to retain killed draft text");
    return -1;
  }
  sl_edit_commit_kill(&impl->edit, text, len);
  impl->cursor = start;
  return 0;
}

static int sl_clear_draft(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (impl->prompt_queue.editing.info.id) {
    sl_edit_t recovery;
    int status;
    /* Prepare the text-only undo before retiring the queued context. Never
     * carry its earlier edits or identity into the new ordinary draft. */
    memset(&recovery, 0, sizeof(recovery));
    recovery.enabled = 1;
    if (sl_edit_record(&recovery, 0, impl->buf, impl->len, 0, impl->cursor) !=
        0) {
      sl_set_error(self, "failed to retain discarded draft text for undo");
      return -1;
    }
    status = sl_prompt_queue_reject(self, impl->prompt_queue.editing.info.id);
    if (status != SL_OK) {
      sl_edit_clear_undo(&recovery);
      return -1;
    }
    impl->edit.undo = recovery.undo;
    impl->edit.group = recovery.group;
    return 0;
  }
  if (sl_buf_delete(self, 0, impl->len) != 0)
    return -1;
  impl->cursor = 0;
  return 0;
}

static int sl_stash_draft(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  char *saved;
  size_t i;
  for (i = 0; i < impl->len; ++i)
    if (!isspace((unsigned char)impl->buf[i]))
      break;
  if (i == impl->len)
    return 0;
  saved = sl_strdup(impl->buf);
  if (!saved || sl_buf_delete(self, 0, impl->len) != 0) {
    free(saved);
    sl_set_error(self, "failed to stash draft text");
    return -1;
  }
  free(impl->edit.stash);
  impl->edit.stash = saved;
  impl->cursor = 0;
  return 0;
}

static int sl_append_stash(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl->edit.stash)
    return 0;
  if (sl_buf_insert(self, impl->len, impl->edit.stash,
                    strlen(impl->edit.stash)) != 0)
    return -1;
  impl->cursor = impl->len;
  return 0;
}

static int sl_yank_draft(sl_t *self, int rotate) {
  sl_impl_t *impl = sl_impl(self);
  sl_edit_t *edit = &impl->edit;
  int index = 0;
  size_t at = impl->cursor, removed = 0;
  if (!edit->kill_count)
    return -1;
  if (rotate) {
    if (!edit->yank_valid || (edit->last_command != SL_EDIT_YANK &&
                              edit->last_command != SL_EDIT_YANK_POP))
      return -1;
    index = (edit->yank_index + 1) % edit->kill_count;
    at = edit->yank_at;
    removed = edit->yank_len;
  }
  if (sl_buf_replace(self, at, removed, edit->kills[index].text,
                     edit->kills[index].len) != 0)
    return -1;
  impl->cursor = at + edit->kills[index].len;
  edit->yank_valid = 1;
  edit->yank_at = at;
  edit->yank_len = edit->kills[index].len;
  edit->yank_index = index;
  return 0;
}

static int sl_transpose_draft(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  size_t end, right, left;
  char *text;
  int status;
  if (!impl->cursor)
    return 0;
  end = impl->cursor;
  if (end < impl->len && impl->buf[end] != '\n')
    end += sl_utf8_next_cluster_len(impl->buf, impl->len, end);
  right = end - sl_utf8_prev_cluster_len(impl->buf, end);
  if (!right)
    return 0;
  left = right - sl_utf8_prev_cluster_len(impl->buf, right);
  text = malloc(end - left);
  if (!text)
    return -1;
  memcpy(text, impl->buf + right, end - right);
  memcpy(text + end - right, impl->buf + left, right - left);
  status = sl_buf_replace(self, left, end - left, text, end - left);
  free(text);
  if (!status)
    impl->cursor = end;
  return status;
}

static size_t sl_completion_end(const char *buf, size_t len, size_t cursor,
                                size_t start,
                                const sl_completion_item_t *item) {
  size_t end = cursor, prefix = cursor - start;
  size_t extension = item->length - prefix;
  while (end < len && !sl_completion_space((unsigned char)buf[end]))
    end += sl_utf8_next_cluster_len(buf, len, end);
  /* Reuse an already present phrase suffix, including internal spaces. */
  if (extension <= len - cursor &&
      !memcmp(buf + cursor, item->text + prefix, extension) &&
      end < cursor + extension)
    end = cursor + extension;
  return end;
}

static int sl_expand_completion(sl_t *self, int commit) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_state_t *state = &impl->completion;
  sl_completion_level_t *level;
  sl_completion_match_t match;
  size_t length, previous = 0;
  if (impl->history_search_active || impl->bracketed_paste ||
      state->cycle.original)
    return 0;
  if (!state->provider.expand) {
    if (!commit)
      state->committed = 0;
    return 0;
  }
  /* First accept the offered candidate. An overlapping shorter candidate is
   * not a reason to divert Tab into another context. Unique complete matches
   * have no offer and can continue immediately. */
  if (!commit && sl_current_completion(impl, &match))
    return 0;
  state->committed = 0;
  /* Commit resolves only the selected candidate. Typed suffixes resolve known
   * ancestors lazily; neither path accepts any returned candidate. */
  while ((length = commit ? impl->cursor - state->start
                          : sl_completion_expand_prefix(
                                state, impl->buf, impl->cursor)) > previous) {
    previous = length;
    for (level = state->levels; level; level = level->next)
      if (level->length == length &&
          !memcmp(level->prefix, impl->buf + state->start, length))
        break;
    if (!level) {
      sl_completion_sink_t sink;
      int status;
      level = calloc(1, sizeof(*level));
      if (!level)
        return -1;
      level->prefix = malloc(length + 1);
      if (!level->prefix) {
        free(level);
        return -1;
      }
      memcpy(level->prefix, impl->buf + state->start, length);
      level->prefix[length] = '\0';
      level->length = length;
      memset(&sink, 0, sizeof(sink));
      sink.state = state;
      sink.list = &level->list;
      sink.prefix = level->prefix;
      sink.length = length;
      state->resolving = 1;
      status = state->provider.expand(self, level->prefix, sl_completion_emit,
                                      &sink, state->provider.userdata);
      state->resolving = 0;
      level->status = status != SL_OK ? status : sink.failed;
      level->next = state->levels;
      state->levels = level;
      if (level->status != SL_OK) {
        sl_completion_clear(&level->list);
        sl_set_error(
            self,
            "completion continuation failed or emitted an invalid candidate");
        return -1;
      }
    }
    if (level->list.count) {
      if (sl_current_completion(impl, &match))
        return 0;
    }
  }
  if (commit)
    state->committed = 1;
  return 0;
}

static int sl_complete_draft(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_cycle_t *cycle = &impl->completion.cycle;
  const sl_completion_item_t *item;
  size_t selected, end, removed, restore, i;
  const char *text;
  char *replacement = NULL;
  if (sl_expand_completion(self, 0) < 0) {
    sl_prompt_queue_bell(impl);
    return -1;
  }
  if (!cycle->original) {
    sl_completion_match_t match;
    size_t prefix;
    if (!sl_current_completion(impl, &match))
      return 0;
    cycle->original = sl_strdup(impl->buf);
    cycle->list = match.list;
    cycle->items = malloc(match.count * sizeof(*cycle->items));
    if (!cycle->original || !cycle->items)
      goto failed;
    cycle->start = match.start;
    cycle->cursor = cycle->end = impl->cursor;
    cycle->inserted = prefix = impl->cursor - match.start;
    for (i = 0; i < match.list->count; ++i) {
      item = &match.list->items[i];
      if (item->length >= prefix &&
          !memcmp(item->text, impl->buf + match.start, prefix))
        cycle->items[cycle->count++] = i;
    }
    selected = 0;
  } else
    selected = (cycle->selected + 1) % cycle->count;
  item = &cycle->list->items[cycle->items[selected]];
  end = sl_completion_end(cycle->original, strlen(cycle->original),
                          cycle->cursor, cycle->start, item);
  removed = cycle->inserted + (end > cycle->end ? end - cycle->end : 0);
  restore = cycle->end > end ? cycle->end - end : 0;
  text = item->text;
  if (restore) {
    replacement = malloc(item->length + restore);
    if (!replacement)
      goto failed;
    memcpy(replacement, text, item->length);
    memcpy(replacement + item->length, cycle->original + end, restore);
    text = replacement;
  }
  cycle->updating = 1;
  i = sl_buf_replace(self, cycle->start, removed, text,
                     item->length + restore) != 0;
  cycle->updating = 0;
  free(replacement);
  if (i)
    goto failed;
  cycle->selected = selected;
  cycle->end = end;
  cycle->inserted = item->length;
  /* Reused bytes can end before a combining mark or ZWJ continuation already
   * in the draft. Place the cursor after the resulting whole cluster, not at
   * the standalone candidate's byte endpoint. */
  end = cycle->start + item->length;
  impl->cursor = sl_utf8_clamp_cluster_boundary(impl->buf, impl->len, end);
  if (impl->cursor < end)
    impl->cursor +=
        sl_utf8_next_cluster_len(impl->buf, impl->len, impl->cursor);
  impl->completion.end = impl->cursor;
  impl->preferred_column_valid = 0;
  impl->edit.yank_valid = 0;
  if (cycle->count == 1 && !impl->completion.provider.expand)
    sl_completion_cycle_clear(cycle);
  return 1;
failed:
  sl_completion_cycle_clear(cycle);
  sl_prompt_queue_bell(impl);
  return -1;
}

static void sl_commit_completion(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_cycle_clear(&impl->completion.cycle);
  impl->completion.committed = 1;
  if (sl_expand_completion(self, 1) < 0) {
    impl->completion.committed = 1;
    sl_prompt_queue_bell(impl);
  }
}

static int sl_approval_answer_key(int key) {
  return key == SL_KEY_ALT_Y || key == SL_KEY_ALT_BASE + 'Y' ||
         key == SL_KEY_ALT_BASE + 'n' || key == SL_KEY_ALT_BASE + 'N';
}

/* The editor owns shortcut precedence. The backend only reports whether
 * the preceding item operation has finished. */
static int sl_wait_for_queue_key(const sl_impl_t *impl, int key,
                                 int approval_edit) {
  const sl_prompt_queue_keys_t *keys = &impl->prompt_queue.keys;
  return sl_backend_item_pending(impl) &&
         (approval_edit || key == SL_KEY_ALT_A || sl_approval_answer_key(key) ||
          key == (int)keys->edit_newest ||
          (key == (int)keys->submit_or_promote_newest &&
           sl_prompt_is_empty(impl)));
}

/* Alt-E can edit the FIFO head before the idle callback assigns its inline
 * ID. Resolve it at key start so zero always means there was no offer. */
static sl_prompt_id_t sl_approval_edit_target(const sl_impl_t *impl) {
  int index = sl_prompt_approval_index(impl, impl->prompt_queue.approval_id);
  return index < 0 ? 0 : impl->prompt_queue.items[index].info.id;
}

static int sl_approval_edit_changed(const sl_impl_t *impl,
                                    sl_review_target_t review) {
  return review.id != sl_approval_edit_target(impl) ||
         (review.id && review.epoch != impl->prompt_queue.approval_epoch);
}

static sl_review_input_t sl_capture_review_input(sl_t *self, int enabled,
                                                 sl_prompt_id_t owner) {
  sl_impl_t *impl = sl_impl(self);
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  sl_review_input_t input = {0};
  input.target.epoch = queue->approval_rendered_epoch;
  input.target.focus_epoch = queue->rendered_focus_epoch;
  if (!enabled)
    return input;
  if (!impl->form) {
    if (queue->approval_focused)
      input.target.id = queue->approval_id;
    if (!impl->len && !impl->history_search_active && !queue->editing.info.id) {
      input.target.recovery = sl_backend_required_recovery(impl);
      if (input.target.recovery && sl_prompt_held_index(impl, 0) < 0)
        input.target.recovery = 0;
      if (!input.target.recovery)
        input.offered = sl_approval_edit_target(impl);
    }
  }
  input.cycle_epoch = queue->approval_epoch;
  input.target.next_form = sl_form_cycle_id(self);
  if (!owner) {
    if (impl->form || impl->len)
      input.modal = sl_next_review_approval(impl);
    else if (!impl->forms)
      input.target.inline_id =
          input.target.recovery ? sl_next_review_approval(impl) : input.offered;
  }
  return input;
}

static int sl_same_approval(const sl_impl_t *impl, sl_review_target_t review) {
  const sl_prompt_queue_t *queue = &impl->prompt_queue;
  return review.id && review.id == queue->approval_id &&
         review.epoch == queue->approval_epoch &&
         sl_prompt_approval_index(impl, review.id) >= 0;
}

/* A change of review target invalidates all input reserved for the old
 * dialog. A paste may still have bytes in the terminal after replay. */
void sl_discard_review_input(sl_impl_t *impl) {
  if (sl_backend_reading_paste(impl))
    impl->form_paste = SL_FORM_PASTE_DISCARD;
  if (impl->backend)
    sl_backend_discard_keys(impl);
  impl->draining_dialog = 1;
}

static int sl_route_review_key(sl_t *self, int *key, char *bytes, size_t length,
                               int replayed, sl_review_target_t review) {
  sl_impl_t *impl = sl_impl(self);
  int result = SL_OK;
  if (*key == SL_KEY_NONE ||
      (replayed && !sl_queue_reviewing(impl) && !impl->form_paste))
    return SL_OK;
  /* Finish a withdrawn form's paste before deferring edit typeahead.
   * Replay itself waits for this terminator, so it cannot be deferred. */
  if (impl->form_paste) {
    if (impl->form && impl->form_paste == SL_FORM_PASTE_EDIT)
      result = sl_form_key(self, *key, bytes, length);
    else if (*key == SL_KEY_PASTE_END)
      impl->form_paste = SL_FORM_PASTE_NONE;
  } else if ((impl->approval_edit && !impl->form) || impl->bracketed_paste ||
             (!replayed && sl_backend_reading_paste(impl)) ||
             sl_transcript_visible(self))
    return SL_OK;
  else if (*key == SL_KEY_ALT_A && (impl->forms || sl_queue_reviewing(impl))) {
    int queue_index =
        impl->form && review.id ? sl_prompt_review_index(impl, review.id) : -1;
    /* A form announced during the read cannot intercept a shortcut that
     * targeted the queue from chat. Keep its normal deferral and bindings. */
    if (!replayed && ((!impl->form && (review.id || review.inline_id)) ||
                      sl_backend_review_pending(impl)))
      return SL_OK;
    if (replayed)
      sl_discard_review_input(impl);
    if ((replayed && !review.next_form && impl->forms) ||
        !sl_form_cycle(self, queue_index >= 0 ? 0 : review.next_form))
      impl->draining_dialog = 1;
    else {
      impl->prompt_queue.approval_focused = 0;
      impl->prompt_queue.approval_review = 0;
      if (queue_index >= 0)
        sl_focus_approval(&impl->prompt_queue, queue_index, 1);
    }
  } else if (sl_queue_reviewing(impl)) {
    if (*key == 'x' || sl_approval_answer_key(*key)) {
      sl_prompt_id_t id = impl->prompt_queue.approval_id;
      int reject = *key == 'x' ? impl->prompt_queue.approval_reject
                               : *key == SL_KEY_ALT_BASE + 'n' ||
                                     *key == SL_KEY_ALT_BASE + 'N';
      if (!impl->prompt_queue.approval_overflow ||
          impl->prompt_queue.approval_preview_id == id) {
        /* Freeze the selected button while the preceding mutation completes.
         * Replay validates the original target before routing this answer. */
        int answer = reject ? SL_KEY_ALT_BASE + 'n' : SL_KEY_ALT_Y;
        /* A watch can acknowledge the operation during this read. A live
         * decision still belongs behind any keys awaiting replay. */
        if ((!replayed && sl_backend_has_keys(impl)) ||
            sl_backend_item_pending(impl))
          result = sl_backend_push_key(self, answer, NULL, 0, 0, review);
        else {
          impl->prompt_queue.approval_id = 0;
          impl->prompt_queue.approval_focused = 0;
          result = reject ? sl_prompt_queue_reject(self, id)
                          : sl_prompt_queue_approve(self, id);
          if (impl->backend && result != SL_OK) {
            sl_prompt_queue_bell(impl);
            result = SL_OK;
          }
        }
      }
    } else if (*key == 'h' || *key == 'l' || *key == SL_KEY_LEFT ||
               *key == SL_KEY_RIGHT)
      impl->prompt_queue.approval_reject = !impl->prompt_queue.approval_reject;
    else if (*key == SL_KEY_ESCAPE)
      impl->prompt_queue.approval_focused = 0;
    else if (*key == SL_KEY_PASTE_BEGIN)
      impl->form_paste = SL_FORM_PASTE_DISCARD;
    else if (*key == SL_KEY_CTRL_C || *key == SL_KEY_CTRL_T ||
             (*key == SL_KEY_ALT_E && !impl->len))
      return SL_OK;
  } else if (impl->form && *key != SL_KEY_CTRL_C && *key != SL_KEY_CTRL_T)
    result = sl_form_key(self, *key, bytes, length);
  else if (*key == SL_KEY_ESCAPE && sl_backend_dismiss_review(impl)) {
    /* The queued Alt-A may have been leaving inline focus. Removing it
     * must not make a later deferred answer valid again. */
    impl->prompt_queue.approval_focused = 0;
  } else
    return SL_OK;
  *key = SL_KEY_NONE;
  errno = 0;
  return result;
}

static char *sl_readline_impl(sl_t *self, const char *prompt,
                              int queue_dispatch, sl_prompt_source_t *source) {
  sl_impl_t *impl;
  sl_history_search_t search;
  char *result;
  int done;
  int eof;
  int cancelled;
  int interrupted;
  int suspended;
  int failed;
  int edit_promoted = 0;
  char *promoted;
  char *queued;
  size_t pasted_since_render = 0;
  unsigned int deferred_since_render = 0;
  int replaying_review_paste = 0;
  impl = sl_impl(self);
  if (!impl || (impl->form && impl->form->callback_active))
    return NULL;
  impl->prompt_queue.last_id = 0;
  if (!impl->readline_suspended) {
    impl->prompt_queue.approval_id = 0;
    impl->bracketed_paste = 0;
    if (!impl->form_paste)
      impl->paste_end_prefix = 0;
    impl->approval_edit = SL_APPROVAL_EDIT_NONE;
  }
  if (source)
    *source = SL_PROMPT_SOURCE_NONE;
  sl_set_readline_status(self, SL_READLINE_NONE);
  if (!prompt)
    prompt = SL_DEFAULT_PROMPT;
  if (!isatty(impl->input_fd) || !isatty(impl->output_fd)) {
    if (impl->backend) {
      sl_set_error(self, "backend queue editing requires a TTY; use "
                         "queue_backend_request for plain input");
      sl_set_readline_status(self, SL_READLINE_ERROR);
      return NULL;
    }
    result = sl_readline_plain(self, prompt);
    if (result && source)
      *source = SL_PROMPT_SOURCE_DIRECT;
    return result;
  }
  if (sl_enable_raw(self) != 0) {
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  if (!impl->readline_suspended &&
      !(impl->backend && impl->prompt_queue.editing.info.id) &&
      sl_buf_set(self, "") != 0) {
    sl_disable_raw(self);
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  if (sl_enable_bracketed_paste(impl) != 0) {
    sl_disable_raw(self);
    sl_set_error(self, "failed to enable bracketed paste");
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  if (impl->readline_suspended) {
    search = impl->suspended_search;
  } else {
    memset(&search, 0, sizeof(search));
    search.match_index = -1;
    impl->history_search_active = 0;
    impl->history_index = -1;
    free(impl->history_edit);
    impl->history_edit = NULL;
  }
  impl->request_submit = 0;
  impl->request_cancel = 0;
  impl->request_suspend = 0;
  impl->request_queue_dispatch = 0;
  impl->control_x_pending = 0;
  impl->active_readline = 1;
  /* Resume can repaint the new revision before reading a single byte.
   * Validate the previous dialog first, just as after a watch callback. */
  if (impl->readline_suspended)
    sl_check_review_owner(impl, impl->suspended_review_id,
                          impl->suspended_review_epoch);
  sl_prompt_queue_schedule(impl);
  if (!sl_surface_is_native(impl->output_surface))
    sl_render_store_clear(impl);
  impl->active_prompt =
      impl->history_search_active && search.prompt ? search.prompt : prompt;
  sl_completion_prepare(self);
  if (sl_render_apply(self, impl->active_prompt) != 0) {
    impl->active_prompt = NULL;
    impl->active_readline = 0;
    sl_disable_bracketed_paste(impl);
    sl_disable_raw(self);
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  impl->readline_suspended = 0;
  memset(&impl->suspended_search, 0, sizeof(impl->suspended_search));
  impl->scroll_region_pin_pending = 0;
  done = 0;
  eof = 0;
  cancelled = 0;
  interrupted = 0;
  suspended = 0;
  failed = 0;
  promoted = NULL;
  queued = NULL;
  impl->edit.enabled = 1;
  while (!done) {
    const char *render_prompt;
    char paste_bytes[8];
    size_t paste_len;
    int key;
    int queue_key_checked = 0, dispatch_index;
    int replayed = 0, waiting_edit;
    int deferred_input = 0;
    int binding_done = 0;
    int completion_committed = 0;
    int idle_read = 0;
    int review_key, approval_edit;
    sl_review_target_t review = {0};
    sl_prompt_id_t review_owner;
    int was_in_form, in_transcript, review_enabled;
    sl_completion_match_t completion;
    sl_key_action_t action;
    int redraw_backend = sl_backend_pump(self);
    sl_edit_end(&impl->edit);
    if (!queue_dispatch)
      impl->request_queue_dispatch = 0;
    if (impl->prompt_queue.approval_id &&
        sl_prompt_held_index(impl, impl->prompt_queue.approval_id) < 0)
      impl->prompt_queue.approval_id = 0;
    /* Alt-E transfers input to the edit. A refused or lost hold must
     * never turn a following discard into rejection of the old approval. */
    if (impl->approval_edit == SL_APPROVAL_EDIT_ACQUIRING &&
        !sl_backend_wait_edit(impl)) {
      impl->approval_edit = SL_APPROVAL_EDIT_NONE;
      if (impl->prompt_queue.approval_focused && impl->prompt_queue.approval_id)
        redraw_backend = 1;
      impl->prompt_queue.approval_focused = 0;
    }
    if (!impl->prompt_queue.approval_id ||
        sl_prompt_approval_index(impl, impl->prompt_queue.approval_id) < 0)
      impl->prompt_queue.approval_focused = 0;
    render_prompt =
        impl->history_search_active && search.prompt ? search.prompt : prompt;
    impl->active_prompt = render_prompt;
    if (redraw_backend && sl_render_refresh(self, render_prompt) != 0) {
      failed = 1;
      break;
    }
    sl_refresh_scroll_region(self);
    paste_len = 0;
    waiting_edit = sl_backend_wait_keys(impl);
    /* Replay the original shortcuts in order, including Alt-E's revision
     * check, before the edit can advance to an actual hold request. */
    if (impl->approval_edit == SL_APPROVAL_EDIT_QUEUED && !waiting_edit)
      impl->approval_edit = SL_APPROVAL_EDIT_NONE;
    in_transcript = sl_transcript_visible(self);
    /* While acquiring a hold the old row is still painted, but typeahead
     * belongs to the edit, not to the formerly focused approval. */
    review.epoch = impl->prompt_queue.approval_rendered_epoch;
    review.focus_epoch = impl->prompt_queue.rendered_focus_epoch;
    review_owner = sl_review_input_owner(impl, in_transcript);
    was_in_form = !in_transcript && impl->form;
    /* A pending hold reserves chat typeahead, but a focused form still
     * owns its navigation. Capture and validate the same destination. */
    review_enabled = !in_transcript && (was_in_form || !impl->approval_edit);
    if (!impl->draining_dialog &&
        (!impl->form_paste || replaying_review_paste) && !waiting_edit &&
        sl_backend_pop_key(impl, &key, paste_bytes, &paste_len, &binding_done,
                           &review))
      replayed = 1;
    else if (!impl->paste_begin_prefix &&
             (impl->form_paste || impl->bracketed_paste ||
              (waiting_edit && sl_backend_reading_paste(impl))))
      key = sl_read_paste_input(self, paste_bytes, &paste_len, &idle_read);
    else {
      /* A watch can suspend the decoder between Escape and the letter.
       * Resuming the same key must not adopt a newly painted approval. */
      const sl_review_input_t *input = &impl->review_input;
      if (!impl->paste_begin_prefix)
        impl->review_input =
            sl_capture_review_input(self, review_enabled, review_owner);
      review = input->target;
      key = sl_read_key(self, &idle_read);
      /* Enqueue can retire a draft while this key is being decoded.
       * Only a confirmed paste owns subsequent input. F9 shares ESC[20. */
      if (!impl->paste_begin_prefix && key != SL_KEY_PASTE_BEGIN)
        impl->form_paste = SL_FORM_PASTE_NONE;
      if (key == SL_KEY_ALT_E && input->offered)
        review.id = input->offered;
      /* Neither an inline offer nor a form cycle may redirect typeahead
       * to a new approval, even if it has the same item ID. */
      if (key == SL_KEY_ALT_A && review_enabled) {
        sl_prompt_id_t target = input->modal ? input->modal : review.inline_id;
        review.id = input->modal;
        if (target) {
          if (sl_review_target_changed(impl, target, input->cycle_epoch))
            impl->draining_dialog = 1;
        } else if (!!review.next_form != !!impl->forms ||
                   (was_in_form && sl_next_review_approval(impl)))
          impl->draining_dialog = 1;
      }
      /* Continuation-byte reads can dispatch watches too. */
      if ((was_in_form || review_owner || impl->draining_dialog) &&
          key >= 128 && key < 256)
        (void)sl_read_utf8_input(self, (char)key, paste_bytes, &paste_len);
    }
    /* A host may withdraw a dialog in the middle of a burst of input.
     * Poll without waiting until its typeahead is exhausted. Decode whole
     * keys and pastes, keeping Ctrl-C available outside pasted text. */
    if (!replayed)
      sl_check_review_owner(impl, review_owner, review.epoch);
    if (!replayed && impl->prompt_queue.draining_inline && !in_transcript &&
        !was_in_form && !impl->approval_edit && !impl->bracketed_paste) {
      /* Keep ordinary typing with chat. Only shortcuts that would transfer
       * the following input to a different editor need a full drain. */
      if (key == SL_KEY_ALT_A || key == SL_KEY_ALT_E)
        impl->draining_dialog = 1;
      else if (sl_approval_answer_key(key))
        continue;
    }
    if (impl->draining_dialog) {
      /* Only an exhausted input poll ends the drain. A live stream can
       * keep dialog typeahead buffered across separate readline calls. */
      if (idle_read)
        impl->draining_dialog = 0;
      else if (impl->form_paste || key != SL_KEY_CTRL_C) {
        if (key == SL_KEY_PASTE_END)
          impl->form_paste = SL_FORM_PASTE_NONE;
        else if (key == SL_KEY_PASTE_BEGIN)
          impl->form_paste = SL_FORM_PASTE_DISCARD;
        /* A timeout inside an opener must service idle work without
         * ending the drain. A consumed NUL also reads as SL_KEY_NONE. */
        if (key != SL_KEY_NONE ||
            (!impl->paste_begin_prefix && !errno && !impl->request_submit &&
             !impl->request_cancel && !impl->request_suspend))
          continue;
      }
    }
    /* A host can request focus while reading a key. Finish processing the
     * available input, including a bracketed paste, in the old view. */
    if (idle_read && errno == 0 && sl_form_focus_ready(impl)) {
      if (sl_transcript_visible(self) && sl_transcript_leave(self)) {
        sl_set_error(self, "failed to leave terminal transcript");
        failed = 1;
        break;
      }
      sl_form_apply_pending_focus(self);
    }
    review_key = key != SL_KEY_NONE;
    /* Modal and inline Alt-A both reserve the original FIFO revision.
     * The head can keep its ID across a replacement. */
    if (replayed && key == SL_KEY_ALT_A) {
      sl_prompt_id_t target = review.id ? review.id : review.inline_id;
      if (sl_review_target_changed(impl, target, review.epoch)) {
        sl_discard_review_input(impl);
        key = SL_KEY_NONE;
        errno = 0;
      }
    }
    /* The inline Alt-E hint is actionable even without Alt-A. Never let a
     * stale edit or its typeahead fall through to a different prompt. */
    if (key == SL_KEY_ALT_E && !review.recovery && !in_transcript &&
        !impl->form && !impl->approval_edit &&
        sl_approval_edit_changed(impl, review)) {
      if (replayed)
        sl_discard_review_input(impl);
      else
        impl->draining_dialog = 1;
      key = SL_KEY_NONE;
      errno = 0;
    }
    /* A deferred Alt-A cannot accept an answer before it establishes
     * focus. Consume that answer now so dismissing the opener cannot
     * replay it as a chat binding. Alt-E transfers input to the edit. */
    if ((sl_approval_answer_key(key) || (key == 'x' && review_owner)) &&
        (review.id || (replayed && impl->prompt_queue.approval_focused) ||
         (!replayed && !impl->approval_edit &&
          sl_backend_review_pending(impl))) &&
        (!sl_same_approval(impl, review) ||
         review.focus_epoch != impl->prompt_queue.focus_epoch ||
         !impl->prompt_queue.approval_focused)) {
      key = SL_KEY_NONE;
      errno = 0;
    }
    /* A deferred paste has its own queued terminator. Keep consuming it
     * from the same source when review discards the paste. */
    if (key == SL_KEY_PASTE_BEGIN)
      replaying_review_paste = replayed && review_owner;
    else if (key == SL_KEY_PASTE_END)
      replaying_review_paste = 0;
    if (sl_route_review_key(self, &key, paste_bytes, paste_len, replayed,
                            review) != SL_OK) {
      sl_set_error(self, "failed to handle interactive form");
      failed = 1;
      break;
    }
    review_key = review_key && key == SL_KEY_NONE;
    if (waiting_edit && impl->prompt_simulation.text)
      (void)sl_cancel_prompt_simulation_method(self);
    else
      key = sl_prompt_simulation_key(self, key);
    if ((key != SL_KEY_NONE && sl_transcript_visible(self)) ||
        (key == SL_KEY_CTRL_T && !impl->bracketed_paste && !waiting_edit &&
         !impl->control_x_pending &&
         !sl_find_key_binding(impl, SL_KEY_CTRL_T))) {
      int view_key = 0;
      if (impl->bracketed_paste) {
        if (key == SL_KEY_PASTE_END)
          impl->bracketed_paste = 0;
        view_key =
            sl_transcript_key(self, SL_KEY_UNKNOWN, paste_bytes, paste_len);
      } else if (key == SL_KEY_PASTE_BEGIN) {
        impl->bracketed_paste = 1;
        view_key = 1;
      } else {
        if (key >= 128 && key < 256 && !replayed)
          (void)sl_read_utf8_input(self, (char)key, paste_bytes, &paste_len);
        view_key = sl_transcript_key(self, key, paste_bytes, paste_len);
      }
      if (view_key < 0 ||
          (view_key && sl_render_apply(self, render_prompt) != 0)) {
        sl_set_error(self, "failed to render terminal transcript");
        failed = 1;
        break;
      }
      if (view_key)
        continue;
    }
    if (key == SL_KEY_CTRL_T && (impl->form || sl_queue_reviewing(impl)) &&
        !sl_find_key_binding(impl, SL_KEY_CTRL_T))
      continue;
    if (!impl->bracketed_paste && sl_image_pending(impl)) {
      if (key == SL_KEY_CTRL_C) {
        sl_image_invalidate(self, "image upload cancelled");
        key = SL_KEY_UNKNOWN;
      } else if (key == SL_KEY_ENTER || key == SL_KEY_ALT_ENTER) {
        sl_set_error(self, "image upload is pending");
        sl_prompt_queue_bell(impl);
        key = SL_KEY_UNKNOWN;
      }
    }
    /* Both inline and modal approval edits take precedence over bindings. */
    approval_edit = key == SL_KEY_ALT_E && review.id && !review.recovery;
    /* A pending modal owns dialog keys even when chat binds them. Preserve
     * global controls and defer Tab until the draft is available. */
    if ((waiting_edit || sl_wait_for_queue_key(impl, key, approval_edit)) &&
        key != SL_KEY_NONE && key != SL_KEY_CTRL_C && key != SL_KEY_CTRL_L &&
        key != SL_KEY_ESCAPE &&
        (impl->bracketed_paste || sl_backend_reading_paste(impl) ||
         !sl_find_key_binding(impl, (sl_key_t)key) || key == SL_KEY_ENTER ||
         approval_edit ||
         (key != SL_KEY_CTRL_T && sl_backend_review_pending(impl)) ||
         (key == SL_KEY_TAB && impl->completion.provider_count) ||
         key == (int)impl->prompt_queue.keys.enqueue_draft ||
         key == (int)impl->prompt_queue.keys.submit_or_promote_newest)) {
      if (!paste_len && key >= 128 && key < 256)
        (void)sl_read_utf8_input(self, (char)key, paste_bytes, &paste_len);
      /* Continuation reads can dispatch a watch that withdraws this edit. */
      if (impl->draining_dialog)
        continue;
      if (sl_backend_push_key(self, key, paste_bytes, paste_len, binding_done,
                              review) != SL_OK) {
        failed = done = 1;
        break;
      }
      /* While Alt-E waits behind another mutation, the visible dialog
       * no longer owns live input. Keep typeahead with the queued edit. */
      if (approval_edit)
        impl->approval_edit = SL_APPROVAL_EDIT_QUEUED;
      key = SL_KEY_NONE;
      deferred_input = 1;
      ++deferred_since_render;
      paste_len = 0;
      errno = 0;
    }
    if (key != SL_KEY_NONE && impl->control_x_pending) {
      int approval_key =
          key == SL_KEY_ALT_A || key == SL_KEY_ALT_E ||
          (impl->prompt_queue.approval_focused &&
           sl_approval_answer_key(key)) ||
          (impl->prompt_queue.editing.info.id &&
           (key == SL_KEY_ALT_BASE + 'n' || key == SL_KEY_ALT_BASE + 'N'));
      impl->control_x_pending = 0;
      if (key == SL_KEY_CTRL_U)
        key = SL_KEY_CTRL_UNDERSCORE;
      else if (!approval_key && key != SL_KEY_PASTE_BEGIN &&
               key != SL_KEY_CTRL_C && key != SL_KEY_CTRL_L &&
               key != SL_KEY_ESCAPE) {
        if (key >= 128 && key < 256) {
          char bytes[4];
          size_t byte_len;
          if (!replayed)
            (void)sl_read_utf8_input(self, (char)key, bytes, &byte_len);
        }
        key = SL_KEY_UNKNOWN;
      }
    }
    if (key == SL_KEY_TAB) {
      impl->image_literal = 0;
      sl_completion_prepare(self);
    }
    if (key != SL_KEY_NONE &&
        (key != SL_KEY_CTRL_L || sl_find_key_binding(impl, (sl_key_t)key))) {
      int command = SL_EDIT_OTHER;
      if (impl->bracketed_paste && key != SL_KEY_PASTE_END)
        command = SL_EDIT_PASTE;
      else if (key == SL_KEY_TAB &&
               (impl->completion.cycle.original ||
                sl_current_completion(impl, &completion) ||
                (!impl->history_search_active && !impl->bracketed_paste &&
                 sl_completion_expand_prefix(&impl->completion, impl->buf,
                                             impl->cursor)))) {
        command = SL_EDIT_COMPLETE;
        if (!impl->completion.cycle.original)
          impl->edit.last_command = SL_EDIT_OTHER;
      } else if (sl_find_key_binding(impl, (sl_key_t)key))
        command = SL_EDIT_OTHER;
      else if (key == SL_KEY_CTRL_U || key == SL_KEY_CTRL_K ||
               key == SL_KEY_CTRL_W || key == SL_KEY_ALT_D ||
               key == SL_KEY_ALT_BACKSPACE)
        command = SL_EDIT_KILL;
      else if (key == SL_KEY_CTRL_Y)
        command = SL_EDIT_YANK;
      else if (key == SL_KEY_ALT_Y)
        command = SL_EDIT_YANK_POP;
      else if (key >= 32 && key < 256 && key != 127)
        command = SL_EDIT_INSERT;
      sl_edit_begin(&impl->edit, command);
    }
    /* A consumed key can read as NONE, including a discarded paste closer.
     * Deliver only after the terminal poll has exhausted buffered input. */
    if (idle_read && key == SL_KEY_NONE && queue_dispatch &&
        impl->request_queue_dispatch && !sl_image_pending(impl) &&
        impl->len == 0 && !impl->history_search_active &&
        !impl->control_x_pending &&
        (dispatch_index = sl_prompt_queue_dispatch_index(impl)) >= 0) {
      queued = sl_prompt_queue_deliver_raw(&impl->prompt_queue, dispatch_index);
      if (!queued) {
        sl_set_error(self, "failed to dispatch queued prompt");
        failed = 1;
      }
      impl->request_queue_dispatch = 0;
      done = 1;
      continue;
    }
    if (impl->bracketed_paste && impl->history_search_active) {
      if (key != SL_KEY_NONE && key != SL_KEY_PASTE_END) {
        int added = sl_history_search_paste(&search, paste_bytes, paste_len,
                                            impl->line_max_len);
        if (added < 0) {
          sl_set_error(self, "failed to extend reverse history search");
          failed = done = 1;
          break;
        }
        pasted_since_render += (size_t)added;
        continue;
      }
      /* Refresh once per burst, before an idle callback can suspend or
       * submit the match. The paste still owns input until its terminator. */
      if (pasted_since_render) {
        if (sl_history_search_refresh(self, &search, 0) != 0) {
          sl_set_error(self, "failed to update reverse history search");
          failed = done = 1;
          break;
        }
        impl->active_prompt = render_prompt = search.prompt;
        pasted_since_render = 0;
      }
    }
    if (impl->bracketed_paste && key != SL_KEY_NONE) {
      if (key == SL_KEY_PASTE_END) {
        impl->bracketed_paste = 0;
      } else if (paste_len > 0 && paste_len <= impl->line_max_len - impl->len) {
        if (sl_buf_insert(self, impl->cursor, paste_bytes, paste_len) == 0) {
          impl->cursor += paste_len;
          pasted_since_render += paste_len;
          if (impl->completion.active && impl->cursor > impl->completion.end &&
              sl_completion_finish(self) != SL_OK)
            failed = done = 1;
        } else {
          failed = 1;
          done = 1;
        }
      }
      render_prompt =
          impl->history_search_active && search.prompt ? search.prompt : prompt;
      impl->active_prompt = render_prompt;
      if (!done && (!impl->bracketed_paste || pasted_since_render >= 4096) &&
          sl_render_apply(self, render_prompt) != 0) {
        failed = 1;
        done = 1;
      }
      if (!impl->bracketed_paste || pasted_since_render >= 4096)
        pasted_since_render = 0;
      continue;
    }
    action = SL_KEY_ACTION_PASS;
    switch (key) {
    case SL_KEY_NONE:
      if (errno == EINTR) {
        errno = 0;
      } else if (errno != 0) {
        failed = 1;
        done = 1;
      } else {
        if (!review_key && impl->idle_callback) {
          sl_prompt_id_t owner =
              sl_review_input_owner(impl, sl_transcript_visible(self));
          unsigned long epoch = impl->prompt_queue.approval_epoch;
          impl->idle_callback(self, impl->idle_userdata);
          sl_check_review_owner(impl, owner, epoch);
        }
        if (impl->request_submit) {
          sl_history_search_accept(self, &search);
          done = 1;
          break;
        }
        if (impl->request_cancel) {
          cancelled = 1;
          done = 1;
          break;
        }
        if (impl->request_suspend) {
          suspended = 1;
          done = 1;
          break;
        }
        if (!impl->prompt_queue.approval_id) {
          int index = sl_prompt_approval_index(impl, 0);
          if (index >= 0) {
            impl->prompt_queue.approval_id =
                impl->prompt_queue.items[index].info.id;
            impl->prompt_queue.approval_focused = 0;
          }
        }
        render_prompt = impl->history_search_active && search.prompt
                            ? search.prompt
                            : prompt;
        impl->active_prompt = render_prompt;
      }
      break;
    default:
      /* Pin recovery to the rejection seen before the read, even if a
       * watch frees another slot or a deferred key changes focus. */
      if (key == SL_KEY_ALT_E && review.recovery) {
        if (impl->prompt_queue.approval_focused ||
            sl_queue_backend_recover_impl(self, review.recovery) != SL_OK)
          sl_prompt_queue_bell(impl);
        break;
      }
      /* Alt-Y/N answers require explicit focus. Alt-E edits an offered approval
       * in either focus state; all other keys retain ordinary editing. */
      if (approval_edit || impl->prompt_queue.approval_id) {
        sl_prompt_queue_t *queue = &impl->prompt_queue;
        sl_prompt_id_t id = approval_edit ? review.id : queue->approval_id;
        int index = sl_prompt_approval_index(impl, id);
        if (index >= 0 && queue->approval_focused &&
            (key == SL_KEY_ESCAPE || key == SL_KEY_ALT_A)) {
          queue->approval_focused = 0;
          break;
        }
        if (index >= 0 &&
            ((approval_edit && !impl->len) ||
             (queue->approval_focused && sl_approval_answer_key(key)))) {
          int rc;
          if (approval_edit && sl_completion_finish(self) != SL_OK) {
            failed = done = 1;
            break;
          }
          /* Alt-E reserves input for the edit with or without prior focus.
           * Keep the offered row painted until the remote hold opens. */
          if (approval_edit && impl->backend)
            impl->approval_edit = SL_APPROVAL_EDIT_ACQUIRING;
          else {
            queue->approval_id = 0;
            queue->approval_focused = 0;
          }
          rc = approval_edit ? sl_prompt_queue_edit_at(self, index)
               : key == SL_KEY_ALT_BASE + 'y' || key == SL_KEY_ALT_BASE + 'Y'
                   ? sl_prompt_queue_approve(self, id)
                   : sl_prompt_queue_reject(self, id);
          if (rc != SL_OK) {
            if (impl->backend) {
              if (approval_edit)
                sl_discard_review_input(impl);
              sl_prompt_queue_bell(impl);
            } else {
              failed = 1;
              done = 1;
            }
          }
          break;
        }
      }
      if (key == SL_KEY_TAB && sl_complete_draft(self)) {
        impl->prompt_queue.approval_focused = 0;
        break;
      }
      if (!binding_done &&
          sl_dispatch_key_binding(self, key, &action) != SL_OK) {
        sl_set_error(self, "key callback failed");
        failed = 1;
        done = 1;
        break;
      }
      /* A passing Alt-E binding can create the first offer. Recheck even
       * a zero target before edit-newest can consume the rest of the burst. */
      if (review_owner || key == SL_KEY_ALT_A ||
          (key == SL_KEY_ALT_E && action == SL_KEY_ACTION_PASS)) {
        sl_prompt_id_t target = review.id ? review.id : review.inline_id;
        sl_check_review_owner(impl, review_owner, review.epoch);
        if (impl->draining_dialog ||
            (key == SL_KEY_ALT_A &&
             sl_review_target_changed(impl, target, review.epoch)) ||
            (key == SL_KEY_ALT_E && sl_approval_edit_changed(impl, review))) {
          sl_discard_review_input(impl);
          if (action == SL_KEY_ACTION_PASS &&
              (key == SL_KEY_ALT_A || key == SL_KEY_ALT_E))
            action = SL_KEY_ACTION_HANDLED;
        }
      }
      if (impl->request_submit)
        action = SL_KEY_ACTION_SUBMIT;
      else if (impl->request_cancel)
        action = SL_KEY_ACTION_CANCEL;
      else if (impl->request_suspend)
        action = SL_KEY_ACTION_SUSPEND;
      if (action != SL_KEY_ACTION_PASS)
        impl->edit.command = SL_EDIT_OTHER;
      if (action == SL_KEY_ACTION_HANDLED) {
        impl->preferred_column_valid = 0;
        break;
      }
      if (action == SL_KEY_ACTION_SUBMIT) {
        if (sl_image_pending(impl)) {
          impl->request_submit = 0;
          sl_set_error(self, "image upload is pending");
          break;
        }
        sl_history_search_accept(self, &search);
        done = 1;
        break;
      }
      if (action == SL_KEY_ACTION_CANCEL) {
        (void)sl_history_search_cancel(self, &search);
        cancelled = 1;
        done = 1;
        break;
      }
      if (action == SL_KEY_ACTION_INTERRUPT) {
        interrupted = 1;
        done = 1;
        break;
      }
      if (action == SL_KEY_ACTION_SUSPEND) {
        if (!impl->edit.changed)
          impl->edit.command = impl->edit.last_command;
        suspended = 1;
        done = 1;
        break;
      }
      if (action == SL_KEY_ACTION_RESET || key == SL_KEY_CTRL_L) {
        render_prompt = impl->history_search_active && search.prompt
                            ? search.prompt
                            : prompt;
        impl->active_prompt = render_prompt;
        if (sl_render_apply_frame(self, render_prompt, 1) != 0) {
          sl_set_error(self, "failed to reset prompt layout");
          failed = 1;
          done = 1;
        }
        break;
      }
      /* Owner control bindings remain responsive while an edit hold is
       * pending. PASS defers only the native action; replay must not invoke
       * the callback twice. Submission keys retain their draft context above.
       */
      if (!replayed && key != SL_KEY_CTRL_C && key != SL_KEY_ESCAPE &&
          (sl_backend_wait_keys(impl) ||
           sl_wait_for_queue_key(impl, key, approval_edit))) {
        if (!paste_len && key >= 128 && key < 256)
          (void)sl_read_utf8_input(self, (char)key, paste_bytes, &paste_len);
        if (impl->draining_dialog)
          continue;
        if (sl_backend_push_key(self, key, paste_bytes, paste_len, 1, review) !=
            SL_OK) {
          failed = done = 1;
          break;
        }
        deferred_input = 1;
        ++deferred_since_render;
        break;
      }
      if (key == SL_KEY_CTRL_X && !impl->history_search_active) {
        impl->control_x_pending = 1;
        break;
      }
      /* Only the native action exits completion here. A custom suspension
       * must preserve the draft, cursor, provider cache and Tab cycle. */
      if (((key == ' ' || key == SL_KEY_CTRL_J) &&
           !sl_completion_space_continues(impl, impl->cursor,
                                          key == ' ' ? ' ' : '\n')) ||
          key == SL_KEY_ENTER || key == SL_KEY_ALT_ENTER ||
          key == SL_KEY_ALT_E) {
        if ((key == ' ' || key == SL_KEY_CTRL_J) &&
            impl->cursor < impl->completion.end)
          impl->completion.end = impl->cursor;
        if (sl_completion_finish(self) != SL_OK) {
          failed = done = 1;
          break;
        }
      }
      if (key != SL_KEY_UP && key != SL_KEY_DOWN)
        impl->preferred_column_valid = 0;
      /* A callback owns a fresh undo group. PASS still retains the built-in
       * kill/yank command identity used for coalescing and yank rotation. */
      if (action == SL_KEY_ACTION_PASS) {
        if (key == SL_KEY_CTRL_U || key == SL_KEY_CTRL_K ||
            key == SL_KEY_CTRL_W || key == SL_KEY_ALT_D ||
            key == SL_KEY_ALT_BACKSPACE)
          impl->edit.command = SL_EDIT_KILL;
        else if (key == SL_KEY_CTRL_Y)
          impl->edit.command = SL_EDIT_YANK;
        else if (key == SL_KEY_ALT_Y)
          impl->edit.command = SL_EDIT_YANK_POP;
      }
      /* Configured queue keys remain reserved even when their action is a
       * no-op in the current profile/state. */
      if ((key == SL_KEY_ALT_BASE + 'k' || key == SL_KEY_ALT_BASE + 'K' ||
           key == SL_KEY_ALT_BASE + 'j' || key == SL_KEY_ALT_BASE + 'J' ||
           key == SL_KEY_ALT_BASE + 'n' || key == SL_KEY_ALT_BASE + 'N') &&
          (!sl_prompt_queue_enabled(impl) ||
           ((sl_key_t)key != impl->prompt_queue.keys.enqueue_draft &&
            (sl_key_t)key != impl->prompt_queue.keys.edit_newest &&
            (sl_key_t)key !=
                impl->prompt_queue.keys.submit_or_promote_newest))) {
        int status;
        impl->prompt_queue.approval_focused = 0;
        if (impl->history_search_active) {
          sl_history_search_accept(self, &search);
          impl->active_prompt = prompt;
        }
        status = key == SL_KEY_ALT_BASE + 'k' || key == SL_KEY_ALT_BASE + 'K'
                     ? sl_stash_draft(self)
                 : key == SL_KEY_ALT_BASE + 'j' || key == SL_KEY_ALT_BASE + 'J'
                     ? sl_append_stash(self)
                     : sl_clear_draft(self);
        if (status != 0)
          sl_prompt_queue_bell(impl);
        break;
      }
      /* Zero is an absent target, never permission to pick a later arrival.
       * An inline opener cannot take over a draft created during replay. */
      if (key == SL_KEY_ALT_A &&
          (review.id || (review.inline_id && (!replayed || !impl->len)))) {
        int index = sl_prompt_review_index(impl, review.id ? review.id
                                                           : review.inline_id);
        if (index >= 0) {
          /* A deferred opener reserves its dialog even if earlier queued
           * editing keys have since emptied the draft. */
          sl_focus_approval(&impl->prompt_queue, index,
                            impl->len != 0 || (replayed && review.id));
          break;
        }
      }
      impl->prompt_queue.approval_focused = 0;
      /* Let the common paste opener claim input even during Ctrl-R. */
      if (impl->history_search_active && key != SL_KEY_PASTE_BEGIN) {
        switch (key) {
        case SL_KEY_CTRL_C:
          interrupted = 1;
          done = 1;
          break;
        case SL_KEY_ENTER:
          sl_history_search_accept(self, &search);
          /* Return the match to normal editing; this Enter does not submit. */
          break;
        case SL_KEY_CTRL_R:
          if (sl_history_search_refresh(self, &search, 1) != 0) {
            sl_set_error(self, "failed to update reverse history search");
            failed = 1;
            done = 1;
          }
          break;
        case SL_KEY_ESCAPE:
        case 7:
          if (sl_history_search_cancel(self, &search) != 0) {
            sl_set_error(self, "failed to cancel reverse history search");
            failed = 1;
            done = 1;
          }
          break;
        case SL_KEY_BACKSPACE:
        case 8:
          sl_history_search_backspace(&search);
          if (sl_history_search_refresh(self, &search, 0) != 0) {
            sl_set_error(self, "failed to update reverse history search");
            failed = 1;
            done = 1;
          }
          break;
        case SL_KEY_CTRL_U:
          search.query_len = 0;
          if (search.query)
            search.query[0] = '\0';
          if (sl_history_search_refresh(self, &search, 0) != 0) {
            sl_set_error(self, "failed to update reverse history search");
            failed = 1;
            done = 1;
          }
          break;
        default:
          if (key >= 32 && key < 256 && key != 127) {
            char bytes[4];
            size_t byte_len;
            (void)sl_read_utf8_input(self, (char)key, bytes, &byte_len);
            if (search.query_len + byte_len > impl->line_max_len ||
                sl_history_search_append(&search, bytes, byte_len) != 0 ||
                sl_history_search_refresh(self, &search, 0) != 0) {
              sl_set_error(self, "failed to update reverse history search");
              failed = 1;
              done = 1;
            }
          }
          break;
        }
        break;
      }
      if (!impl->history_search_active) {
        int queue_handled;
        int queue_submit;
        queue_handled = 0;
        queue_submit = 0;
        queue_key_checked = 1;
        if (sl_handle_prompt_queue_key(self, key, queue_dispatch,
                                       &queue_handled, &queue_submit, &promoted,
                                       &edit_promoted) != SL_OK) {
          failed = 1;
          done = 1;
          break;
        }
        if (queue_handled) {
          if (queue_submit || promoted)
            done = 1;
          break;
        }
      }
      switch (key) {
      case SL_KEY_CTRL_C:
        interrupted = 1;
        done = 1;
        break;
      case SL_KEY_ENTER:
        done = 1;
        break;
      case SL_KEY_CTRL_J:
        if (sl_buf_insert(self, impl->cursor, "\n", 1) == 0)
          impl->cursor++;
        break;
      case SL_KEY_CTRL_UNDERSCORE: {
        sl_edit_change_t change;
        int undone = sl_edit_undo(&impl->edit, impl->buf, impl->cap, &impl->len,
                                  &impl->cursor, &change);
        if (undone < 0) {
          sl_set_error(self, "invalid draft undo state");
          failed = 1;
          done = 1;
        } else if (undone) {
          sl_image_changed(self, change.at, change.removed, change.inserted);
          sl_completion_changed(impl, change.at, change.removed,
                                change.inserted, 1);
        }
        break;
      }
      case SL_KEY_CTRL_Y:
      case SL_KEY_ALT_Y:
        if (sl_yank_draft(self, key == SL_KEY_ALT_Y) != 0) {
          impl->edit.command = SL_EDIT_OTHER;
          sl_prompt_queue_bell(impl);
        }
        break;
      case SL_KEY_CTRL_T:
        if (sl_transpose_draft(self) != 0)
          sl_prompt_queue_bell(impl);
        break;
      case SL_KEY_CTRL_R:
        if (sl_history_search_start(self, &search) != 0) {
          sl_set_error(self, "failed to start reverse history search");
          failed = 1;
          done = 1;
        }
        break;
      case SL_KEY_CTRL_V: {
        char *path = NULL;
        char error[SL_ERROR_LEN];
        if (impl->disable_image_paste) {
          sl_set_error(self, "clipboard image paste is disabled");
        } else if (impl->image_callback) {
          sl_image_paste_id_t id;
          if (sl_image_start(self, &id) != SL_OK)
            sl_prompt_queue_bell(impl);
        } else if (sl_clipboard_save_image(impl->image_paste_path_template,
                                           &path, error, sizeof(error)) != 0) {
          sl_set_error(self, error);
        } else {
          size_t path_len = strlen(path);
          if (path_len > impl->line_max_len - impl->len) {
            sl_set_error(self, "clipboard image path exceeds the line limit");
            sl_clipboard_discard_image(path, impl->image_paste_path_template);
          } else if (sl_buf_insert(self, impl->cursor, path, path_len) != 0) {
            sl_clipboard_discard_image(path, impl->image_paste_path_template);
            failed = 1;
            done = 1;
          } else {
            impl->cursor += path_len;
          }
          free(path);
        }
        break;
      }
      case SL_KEY_PASTE_BEGIN:
        impl->bracketed_paste = 1;
        pasted_since_render = 0;
        break;
      case SL_KEY_PASTE_END:
        impl->bracketed_paste = 0;
        break;
      case SL_KEY_LEFT:
      case SL_KEY_CTRL_B:
        if (impl->cursor > 0)
          impl->cursor -= sl_utf8_prev_cluster_len(impl->buf, impl->cursor);
        break;
      case SL_KEY_RIGHT:
      case SL_KEY_CTRL_F:
        if (!impl->history_search_active && !impl->bracketed_paste) {
          sl_completion_prepare(self);
          if (impl->completion.cycle.original) {
            sl_commit_completion(self);
            completion_committed = 1;
            break;
          }
          /* Accept a ghost at the token endpoint. Within existing text these
           * keys retain normal character movement. Resolve the selected
           * candidate's continuation for preview without inserting it. */
          if (impl->cursor == impl->completion.end &&
              sl_current_completion(impl, &completion)) {
            if (sl_complete_draft(self) > 0) {
              sl_commit_completion(self);
              completion_committed = 1;
            }
            break;
          }
          if (!impl->completion.committed &&
              impl->cursor == impl->completion.end &&
              sl_completion_expand_prefix(&impl->completion, impl->buf,
                                          impl->cursor) ==
                  impl->cursor - impl->completion.start &&
              impl->cursor > impl->completion.start) {
            sl_commit_completion(self);
            completion_committed = 1;
            break;
          }
        }
        if (impl->cursor < impl->len)
          impl->cursor +=
              sl_utf8_next_cluster_len(impl->buf, impl->len, impl->cursor);
        else
          completion_committed = impl->completion.committed;
        break;
      case SL_KEY_UP:
        if (!sl_move_visual(self, prompt, -1) && impl->cursor == impl->len)
          sl_history_nav(self, -1);
        break;
      case SL_KEY_CTRL_P:
        sl_history_nav(self, -1);
        break;
      case SL_KEY_DOWN:
        if (!sl_move_visual(self, prompt, 1) && impl->history_index != -1)
          sl_history_nav(self, 1);
        break;
      case SL_KEY_CTRL_N:
        if (impl->history_index != -1)
          sl_history_nav(self, 1);
        break;
      case SL_KEY_HOME:
      case SL_KEY_CTRL_A:
        impl->cursor = sl_line_start(impl->buf, impl->cursor);
        break;
      case SL_KEY_END:
      case SL_KEY_CTRL_E:
        impl->cursor = sl_line_end(impl->buf, impl->len, impl->cursor);
        break;
      case SL_KEY_CTRL_U: {
        size_t start;
        start = sl_line_start(impl->buf, impl->cursor);
        if (start == impl->cursor && start > 0)
          start--;
        if (sl_kill_draft(self, start, impl->cursor, 1) != 0)
          sl_prompt_queue_bell(impl);
        break;
      }
      case SL_KEY_CTRL_K: {
        size_t end;
        end = sl_line_end(impl->buf, impl->len, impl->cursor);
        /* At a line boundary, remove only the newline to join the lines. */
        if (end == impl->cursor && end < impl->len)
          end++;
        if (sl_kill_draft(self, impl->cursor, end, 0) != 0)
          sl_prompt_queue_bell(impl);
        break;
      }
      case SL_KEY_CTRL_W:
        if (impl->cursor > 0) {
          size_t start, wp;
          start = sl_line_start(impl->buf, impl->cursor);
          wp = start + sl_whitespace_word_backward(impl->buf + start,
                                                   impl->cursor - start);
          if (wp == impl->cursor)
            wp--;
          if (sl_kill_draft(self, wp, impl->cursor, 1) != 0)
            sl_prompt_queue_bell(impl);
        }
        break;
      case SL_KEY_BACKSPACE:
      case 8:
        if (impl->cursor > 0) {
          size_t prev_len;
          prev_len = sl_utf8_prev_cluster_len(impl->buf, impl->cursor);
          if (sl_buf_delete(self, impl->cursor - prev_len, prev_len) == 0)
            impl->cursor -= prev_len;
        }
        break;
      case SL_KEY_DELETE:
      case SL_KEY_CTRL_D:
        if (impl->cursor < impl->len)
          sl_buf_delete(
              self, impl->cursor,
              sl_utf8_next_cluster_len(impl->buf, impl->len, impl->cursor));
        else if (key == SL_KEY_CTRL_D && impl->len == 0) {
          eof = 1;
          done = 1;
        }
        break;
      case SL_KEY_ALT_B:
        impl->cursor = sl_word_backward(impl->buf, impl->cursor);
        break;
      case SL_KEY_ALT_F:
        impl->cursor = sl_word_forward(impl->buf, impl->len, impl->cursor);
        break;
      case SL_KEY_ALT_D:
        if (sl_kill_draft(self, impl->cursor,
                          sl_word_forward(impl->buf, impl->len, impl->cursor),
                          0) != 0)
          sl_prompt_queue_bell(impl);
        break;
      case SL_KEY_ALT_BACKSPACE:
        if (sl_kill_draft(self, sl_word_backward(impl->buf, impl->cursor),
                          impl->cursor, 1) != 0)
          sl_prompt_queue_bell(impl);
        break;
      case SL_KEY_UNKNOWN:
      case SL_KEY_ESCAPE:
        break;
      default:
        if (key >= 32 && key < 256 && key != 127) {
          char bytes[4];
          size_t byte_len;
          if (replayed && paste_len) {
            memcpy(bytes, paste_bytes, paste_len);
            byte_len = paste_len;
          } else
            (void)sl_read_utf8_input(self, (char)key, bytes, &byte_len);
          if (sl_buf_insert(self, impl->cursor, bytes, byte_len) == 0)
            impl->cursor += byte_len;
        }
        break;
      }
      break;
    }
    /* A nonmutating suspension preserves the Tab cycle as well as its cached
     * provider list. Wait for the binding outcome before ending the cycle;
     * buffer/cursor mutations already invalidate it at their mutation sites. */
    if (key != SL_KEY_NONE && key != SL_KEY_TAB && !suspended) {
      sl_completion_cycle_clear(&impl->completion.cycle);
      if (!completion_committed)
        impl->completion.committed = 0;
    }
    if (done && !failed && !cancelled && !interrupted && !suspended && !eof &&
        !promoted && !queued && sl_completion_finish(self) != SL_OK)
      failed = 1;
    /* Backend admission stays asynchronous for callback submits as well as
     * native keys. Accepted remote text is never returned as local delivery. */
    if (impl->backend && done && !failed && !cancelled && !interrupted &&
        !suspended && !eof && !promoted && !queued) {
      int steer = sl_prompt_queue_steer_key(&impl->prompt_queue.keys, key);
      if (sl_backend_submit(self, steer ? SL_PROMPT_QUEUE_MODE_STEER
                                        : SL_PROMPT_QUEUE_MODE_QUEUED) != SL_OK)
        sl_prompt_queue_bell(impl);
      else
        sl_finish_chat_paste(impl);
      impl->request_submit = 0;
      done = 0;
    }
    /* Custom submit actions obey the same admission policy as Enter. */
    if (done && !failed && !cancelled && !interrupted && !suspended && !eof &&
        !promoted && !queued && impl->len && !impl->history_search_active &&
        !queue_key_checked) {
      int handled = 0;
      sl_prompt_queue_submit_draft(self, key, queue_dispatch, &handled,
                                   &promoted);
      if (promoted)
        edit_promoted = 1;
      else if (handled) {
        impl->request_submit = 0;
        done = 0;
      }
    }
    /* Every submit route (Enter, key binding, idle/watch callback) shares the
     * hold gate. Editing never becomes implicit approval. */
    if (done && !failed && !cancelled && !interrupted && !suspended && !eof &&
        !promoted && !queued && impl->prompt_queue.editing.info.id &&
        (impl->prompt_queue.editing.info.held || sl_prompt_is_empty(impl))) {
      impl->request_submit = 0;
      done = 0;
      if (sl_prompt_queue_enqueue_draft_method(self) != SL_OK) {
        failed = 1;
        done = 1;
      }
    }
    render_prompt =
        impl->history_search_active && search.prompt ? search.prompt : prompt;
    impl->active_prompt = render_prompt;
    /* Deferred keys leave the draft unchanged. Keep callbacks live but
     * coalesce frame construction, as for a large bracketed paste. A real
     * idle tick still redraws even below this bounded batch. */
    if (!done && (!deferred_input || deferred_since_render >= 4096)) {
      sl_completion_prepare(self);
      if ((review_key || key != SL_KEY_NONE
               ? sl_render_apply(self, render_prompt)
               : sl_render_refresh(self, render_prompt)) != 0 ||
          (!impl->resize_deadline && sl_show_review_overflow(self) != SL_OK)) {
        failed = 1;
        done = 1;
      }
      deferred_since_render = 0;
    }
  }
  if (failed)
    sl_output_discard_backlog(impl);
  if (sl_transcript_leave(self))
    failed = 1;
  if (!failed && !suspended && sl_completion_finish(self) != SL_OK)
    failed = 1;
  sl_edit_end(&impl->edit);
  impl->edit.enabled = 0;
  impl->active_readline = 0;
  if (!suspended)
    sl_image_invalidate(self, "image upload cancelled: editor exited");
  if (suspended) {
    /* Only the editor continuation is retained. The owner closes the output
     * session before a child runs; producer bytes are never saved or replayed.
     */
    if (!impl->output_stream_active &&
        (sl_surface_is_native(impl->output_surface)
             ? sl_native_session_close(self, 0)
             : sl_render_clear_active(self)) != 0) {
      failed = 1;
    } else {
      impl->suspended_search = search;
      impl->suspended_review_id = sl_review_input_owner(impl, 0);
      impl->suspended_review_epoch = impl->prompt_queue.approval_epoch;
      impl->readline_suspended = 1;
      /* Public host edits remain part of this draft while the owner has
       * terminal control. Unjournaled mutations would invalidate undo ranges.
       */
      impl->edit.enabled = 1;
      impl->active_prompt = NULL;
      sl_disable_bracketed_paste(impl);
      if (!impl->output_stream_active) {
        sl_release_auto_scroll_region(impl);
        sl_disable_raw(self);
      }
      (void)sl_show_cursor(impl);
      sl_set_readline_status(self, SL_READLINE_SUSPENDED);
      return NULL;
    }
  }
  impl->active_prompt = prompt;
  if (interrupted) {
    int was_pinned = impl->auto_scroll_pinned;
    sl_backend_cancel_waiting(impl);
    /* Stop execution before releasing an owned edit hold. STOP has its own
     * bounded request slot, so cleanup cannot crowd it out. */
    sl_prompt_queue_stop_queued_turns(self);
    if (impl->backend && impl->prompt_queue.editing.info.id)
      (void)sl_backend_cancel_edit(self);
    sl_prompt_queue_restore_edit(self);
    free(promoted);
    free(queued);
    sl_history_search_cleanup(self, &search);
    sl_render_clear_active(self);
    sl_release_auto_scroll_region(impl);
    (void)sl_show_cursor(impl);
    impl->active_prompt = NULL;
    impl->bracketed_paste = 0;
    sl_disable_bracketed_paste(impl);
    sl_disable_raw(self);
    sl_set_readline_status(self, SL_READLINE_INTERRUPTED);
    /* Signal handlers and the shell must see unrestricted terminal rows. */
    if (sl_surface_is_native(impl->output_surface))
      sl_reset_scroll_region(impl->output_fd);
    if (was_pinned || sl_surface_is_native(impl->output_surface))
      (void)sl_write_frame_cursor(impl, sl_terminal_rows(impl),
                                  sl_terminal_rows(impl) - 1, 0);
    raise(SIGINT);
    if (sl_surface_is_native(impl->output_surface)) {
      /* A returning handler keeps the output session available. */
      (void)sl_output_surface_reconcile(
          self, sl_prompt_top(impl, sl_output_prompt_rows(impl)));
      (void)sl_write_frame_cursor(impl, sl_terminal_rows(impl),
                                  sl_terminal_rows(impl) - 1, 0);
    }
    return NULL;
  }
  if (failed) {
    sl_prompt_queue_restore_edit(self);
    free(promoted);
    free(queued);
    sl_history_search_cleanup(self, &search);
    sl_release_auto_scroll_region(impl);
    (void)sl_show_cursor(impl);
    impl->active_prompt = NULL;
    impl->bracketed_paste = 0;
    sl_disable_bracketed_paste(impl);
    sl_disable_raw(self);
    free(impl->history_edit);
    impl->history_edit = NULL;
    impl->history_index = -1;
    if (!(impl->backend && impl->prompt_queue.editing.info.id))
      sl_buf_set(self, "");
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  impl->cursor = impl->len;
  if (eof || cancelled) {
    if (cancelled)
      sl_prompt_queue_stop_queued_turns(self);
    if (sl_history_search_cancel(self, &search) != 0)
      failed = 1;
  } else {
    sl_history_search_accept(self, &search);
  }
  if (!failed && (sl_render_apply(self, prompt) != 0 ||
                  sl_render_finish(self, queue_dispatch) != 0))
    failed = 1;
  sl_finish_chat_paste(impl);
  /* Cancellation also drops deferred keys, including the paste opener. */
  if (cancelled && sl_backend_reading_paste(impl))
    impl->form_paste = SL_FORM_PASTE_DISCARD;
  sl_disable_bracketed_paste(impl);
  /* The native session keeps terminal input ownership between prompts. */
  if ((!queue_dispatch && !sl_surface_is_native(impl->output_surface)) || eof ||
      failed)
    sl_disable_raw(self);
  sl_release_auto_scroll_region(impl);
  (void)sl_show_cursor(impl);
  impl->active_prompt = NULL;
  if (failed) {
    sl_prompt_queue_restore_edit(self);
    free(promoted);
    free(queued);
    sl_history_search_cleanup(self, &search);
    free(impl->history_edit);
    impl->history_edit = NULL;
    impl->history_index = -1;
    if (!(impl->backend && impl->prompt_queue.editing.info.id))
      sl_buf_set(self, "");
    sl_set_readline_status(self, SL_READLINE_ERROR);
    return NULL;
  }
  if (eof || cancelled) {
    if (cancelled && impl->backend && impl->prompt_queue.editing.info.id)
      (void)sl_backend_cancel_edit(self);
    if (cancelled)
      sl_backend_cancel_waiting(impl);
    sl_prompt_queue_restore_edit(self);
    free(promoted);
    free(queued);
    sl_history_search_cleanup(self, &search);
    free(impl->history_edit);
    impl->history_edit = NULL;
    impl->history_index = -1;
    if (!(impl->backend && impl->prompt_queue.editing.info.id))
      sl_buf_set(self, "");
    sl_set_readline_status(self,
                           cancelled ? SL_READLINE_CANCELLED : SL_READLINE_EOF);
    return NULL;
  }
  result = promoted ? promoted
           : queued ? queued
                    : sl_prepare_prompt_method(self, impl->buf);
  if (!result) {
    sl_prompt_queue_restore_edit(self);
    sl_disable_raw(self);
    sl_set_readline_status(self, SL_READLINE_ERROR);
    sl_history_search_cleanup(self, &search);
    free(impl->history_edit);
    impl->history_edit = NULL;
    impl->history_index = -1;
    sl_buf_set(self, "");
    return NULL;
  }
  if (((!promoted && !queued && impl->history_auto_add) ||
       (edit_promoted && sl_prompt_queue_draft_adds_history(impl))) &&
      sl_history_add_impl(self, result) != SL_OK) {
    free(result);
    result = NULL;
    sl_disable_raw(self);
    sl_set_readline_status(self, SL_READLINE_ERROR);
  }
  {
    sl_prompt_source_t result_source;
    result_source = promoted || (queued && impl->prompt_queue.last_mode ==
                                               SL_PROMPT_QUEUE_MODE_STEER)
                        ? SL_PROMPT_SOURCE_PROMOTED
                    : queued ? SL_PROMPT_SOURCE_QUEUED
                             : SL_PROMPT_SOURCE_DIRECT;
    if (result) {
      if (edit_promoted || (!promoted && !queued)) {
        impl->prompt_queue.last_id = impl->prompt_queue.editing.info.id;
        if (edit_promoted)
          impl->prompt_queue.last_mode = SL_PROMPT_QUEUE_MODE_STEER;
        sl_prompt_queue_finish_edit(&impl->prompt_queue);
      }
      sl_set_readline_status(self, SL_READLINE_SUBMITTED);
      if (source)
        *source = result_source;
      if (!queued && (!promoted ||
                      (!edit_promoted && !impl->prompt_queue.policy_callback)))
        sl_prompt_queue_resume_on_user_turn(impl, result_source);
    }
  }
  sl_history_search_cleanup(self, &search);
  if (!result)
    sl_prompt_queue_restore_edit(self);
  free(impl->history_edit);
  impl->history_edit = NULL;
  impl->history_index = -1;
  sl_buf_set(self, "");
  return result;
}

static char *sl_readline_method(sl_t *self, const char *prompt) {
  return sl_readline_impl(self, prompt, 0, NULL);
}

static char *sl_next_prompt_method(sl_t *self, const char *prompt,
                                   sl_prompt_source_t *source) {
  sl_impl_t *impl;
  char *result;
  int index;
  if (source)
    *source = SL_PROMPT_SOURCE_NONE;
  impl = sl_impl(self);
  if (!impl)
    return NULL;
  impl->prompt_queue.last_id = 0;
  if (sl_prompt_queue_enabled(impl) && !impl->readline_suspended &&
      (index = sl_prompt_queue_dispatch_index(impl)) >= 0) {
    result = sl_prompt_queue_deliver_raw(&impl->prompt_queue, index);
    if (!result) {
      sl_set_error(self, "failed to dequeue prompt");
      sl_set_readline_status(self, SL_READLINE_ERROR);
      return NULL;
    }
    sl_set_readline_status(self, SL_READLINE_SUBMITTED);
    if (source)
      *source = impl->prompt_queue.last_mode == SL_PROMPT_QUEUE_MODE_STEER
                    ? SL_PROMPT_SOURCE_PROMOTED
                    : SL_PROMPT_SOURCE_QUEUED;
    return result;
  }
  result = sl_readline_impl(self, prompt, 1, source);
  return result;
}

static void sl_destroy_method(sl_t *self) {
  sl_impl_t *impl;
  if (self && self->impl && ((sl_impl_t *)self->impl)->image_callback_active)
    return;
  impl = sl_impl(self);
  if (!self)
    return;
  if (sl_backend_callback_active(impl)) {
    sl_set_error(self,
                 "cannot destroy softline handle from a backend callback");
    return;
  }
  if (impl &&
      (impl->terminal_active || impl->watch_callback_depth != 0 ||
       impl->history_busy || (impl->form && impl->form->callback_active))) {
    sl_set_error(self,
                 impl->terminal_active
                     ? "cannot destroy softline handle from a terminal callback"
                 : impl->history_busy
                     ? "cannot destroy softline handle from a history callback"
                 : impl->form && impl->form->callback_active
                     ? "cannot destroy softline handle from a form callback"
                     : "cannot destroy softline handle from a watch callback");
    return;
  }
  if (impl) {
    while (impl->forms)
      sl_form_detach(impl->forms);
    (void)sl_cancel_prompt_simulation_method(self);
    sl_output_discard_backlog(impl);
    sl_transcript_destroy(self);
    sl_image_destroy(self);
    sl_terminal_cleanup(impl);
    sl_backend_destroy(self);
    if (sl_surface_is_native(impl->output_surface))
      (void)sl_native_session_close(self, 0);
    sl_release_auto_scroll_region(impl);
    sl_disable_raw(self);
    if (impl->cursor_hidden || impl->terminal_recovery_display) {
      int flags = sl_output_nonblocking(impl->output_fd);
      if (flags >= 0) {
        if (impl->terminal_recovery_display) {
          if (impl->terminal_recovery_row >= 0 &&
              sl_handoff_geometry_matches(impl, sl_terminal_rows(impl),
                                          sl_terminal_columns(impl))) {
            if (sl_wstr(impl->output_fd, "\030\033[r") == 0)
              (void)sl_write_cursor_pos(impl->output_fd,
                                        impl->terminal_recovery_row,
                                        impl->terminal_recovery_col);
          } else {
            /* The editor is going away. Pair save and restore in this one
             * best-effort write so resetting margins keeps the cursor. */
            (void)sl_wstr(impl->output_fd, "\030\0337\033[r\0338");
          }
        }
        (void)sl_show_cursor(impl);
        (void)fcntl(impl->output_fd, F_SETFL, flags);
      }
    }
    (void)sl_history_close_impl(self);
    sl_history_clear(&impl->history);
    sl_prompt_queue_clear_raw(&impl->prompt_queue);
    sl_prompt_queue_finish_edit(&impl->prompt_queue);
    free(impl->prompt_queue.items);
    sl_statusline_clear(&impl->statusline);
    free(impl->quoted_prompt_prefix);
    free(impl->status_message);
    free(impl->status_message_prefix);
    free(impl->image_paste_path_template);
    sl_render_store_clear(impl);
    sl_surface_destroy(impl->output_surface);
    free(impl->history_edit);
    sl_history_search_cleanup(self, &impl->suspended_search);
    free(impl->retained_prompt);
    sl_edit_destroy(&impl->edit);
    sl_completion_reset(&impl->completion);
    free(impl->completion.providers);
    free(impl->buf);
    free(impl->pending_input);
    free(impl);
  }
  free(self);
}

static void sl_free_string_method(sl_t *self, char *ptr) {
  (void)self;
  free(ptr);
}

static int sl_osc8_detect(int fd) {
  const char *term = getenv("TERM"), *program = getenv("TERM_PROGRAM");
  const char *vte = getenv("VTE_VERSION"), *mux = getenv("TMUX");
  const char *screen = getenv("STY"), *windows = getenv("WT_SESSION");
  char *end;
  long version;
  if (!isatty(fd) || !term || !strcmp(term, "dumb") || (mux && *mux) ||
      (screen && *screen) || !strncmp(term, "screen", 6) ||
      !strncmp(term, "tmux", 4))
    return 0;
  if ((program &&
       (!strcmp(program, "iTerm.app") || !strcmp(program, "WezTerm") ||
        !strcmp(program, "vscode"))) ||
      !strcmp(term, "xterm-kitty") || (windows && *windows))
    return 1;
  if (!vte || *vte < '0' || *vte > '9')
    return 0;
  errno = 0;
  version = strtol(vte, &end, 10);
  return !errno && !*end && version >= 5000;
}

static int sl_set_osc8_mode_method(sl_t *self, sl_osc8_mode_t mode) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || mode < SL_OSC8_OFF || mode > SL_OSC8_AUTO) {
    sl_set_error(self, "OSC 8 mode must be OFF, ON or AUTO");
    return SL_ERROR_INVALID;
  }
  if (impl->output_stream_active ||
      (impl->output_backlog &&
       sl_surface_validated_hyperlink_active(sl_output_validator(impl))) ||
      (impl->output_surface &&
       (!sl_surface_complete(impl->output_surface) ||
        sl_surface_hyperlink_active(impl->output_surface)))) {
    sl_set_error(self, "change OSC 8 mode between streams with no partial "
                       "control or producer link");
    return SL_ERROR_NOT_READY;
  }
  impl->osc8.mode = mode;
  impl->osc8.detected = sl_osc8_detect(impl->output_fd);
  impl->osc8.enabled =
      mode == SL_OSC8_ON || (mode == SL_OSC8_AUTO && impl->osc8.detected);
  sl_surface_set_osc8(sl_output_validator(impl), impl->osc8.enabled);
  return SL_OK;
}

static int sl_get_osc8_info_method(const sl_t *self, sl_osc8_info_t *info) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (!impl || !info)
    return SL_ERROR_INVALID;
  *info = impl->osc8;
  return SL_OK;
}

static int sl_set_completion_providers_method(
    sl_t *self, const sl_completion_provider_t *providers, size_t count) {
  sl_impl_t *impl = sl_impl(self);
  sl_completion_provider_t *next = NULL;
  size_t i, j;
  if (!impl || impl->terminal_active || sl_backend_callback_active(impl) ||
      (!providers && count) || count > (size_t)-1 / sizeof(*next))
    return SL_ERROR_INVALID;
  if (impl->completion.resolving)
    return SL_ERROR_NOT_READY;
  for (i = 0; i < count; ++i) {
    if ((unsigned char)providers[i].trigger <= 32 ||
        (unsigned char)providers[i].trigger >= 127 || !providers[i].callback ||
        (providers[i].scope != SL_COMPLETION_START &&
         providers[i].scope != SL_COMPLETION_WORD) ||
        providers[i].strip_trigger < 0 || providers[i].strip_trigger > 1) {
      sl_set_error(self, "invalid completion trigger, scope or callback");
      return SL_ERROR_INVALID;
    }
    for (j = 0; j < i; ++j)
      if (providers[j].trigger == providers[i].trigger)
        return SL_ERROR_INVALID;
  }
  if (count) {
    next = malloc(count * sizeof(*next));
    if (!next)
      return SL_ERROR_NOMEM;
    memcpy(next, providers, count * sizeof(*next));
  }
  if (sl_completion_finish(self) != SL_OK) {
    free(next);
    return SL_ERROR;
  }
  free(impl->completion.providers);
  impl->completion.providers = next;
  impl->completion.provider_count = count;
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static int sl_set_completion_predicate_method(sl_t *self,
                                              sl_completion_predicate_t allow,
                                              void *userdata) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || impl->terminal_active || sl_backend_callback_active(impl))
    return SL_ERROR_INVALID;
  if (impl->completion.resolving)
    return SL_ERROR_NOT_READY;
  sl_completion_reset(&impl->completion);
  impl->completion.allow = allow;
  impl->completion.predicate_data = userdata;
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static int sl_set_screen_width_method(sl_t *self, int width) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || width < 0) {
    sl_set_error(self, "invalid screen width");
    return SL_ERROR_INVALID;
  }
  if (!sl_surface_is_native(impl->output_surface) && impl->active_prompt &&
      impl->rendered_rows > 0 && sl_render_clear_active(self) != 0) {
    sl_set_error(self, "failed to clear prompt before changing width");
    return SL_ERROR_IO;
  }
  impl->screen_width = width;
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0) {
    sl_set_error(self, "failed to redraw prompt after changing width");
    return SL_ERROR_IO;
  }
  return SL_OK;
}

static int sl_set_live_scroll_region_method(sl_t *self, int enabled) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || enabled < 0) {
    sl_set_error(self, "invalid live scroll region configuration");
    return SL_ERROR_INVALID;
  }
  if (!enabled)
    impl->scroll_region_pin_pending = 0;
  else if (!impl->live_scroll_region && impl->active_prompt &&
           !sl_prompt_uses_absolute_rows(impl))
    impl->scroll_region_pin_pending = 1;
  if (!enabled && impl->auto_scroll_pinned) {
    if (sl_render_clear_active(self) != 0) {
      sl_set_error(self, "failed to leave live scroll region");
      return SL_ERROR_IO;
    }
    sl_release_auto_scroll_region(impl);
    impl->live_scroll_region = 0;
    if (impl->active_prompt &&
        sl_render_apply(self, impl->active_prompt) != 0) {
      sl_set_error(self,
                   "failed to redraw prompt after leaving live scroll region");
      return SL_ERROR_IO;
    }
    if (sl_show_cursor(impl) != 0) {
      sl_set_error(self,
                   "failed to restore cursor after leaving live scroll region");
      return SL_ERROR_IO;
    }
    return SL_OK;
  }
  impl->live_scroll_region = enabled;
  return SL_OK;
}

static int sl_set_image_paste_path_template_method(sl_t *self,
                                                   const char *path_template) {
  sl_impl_t *impl = sl_impl(self);
  char *copy = NULL;
  if (!impl)
    return SL_ERROR_INVALID;
  if (!sl_clipboard_valid_path_template(path_template)) {
    sl_set_error(self, "invalid image paste path template: use an absolute "
                       "path with one '*' placeholder");
    return SL_ERROR_INVALID;
  }
  if (path_template) {
    copy = strdup(path_template);
    if (!copy) {
      sl_set_error(self, "failed to copy image paste path template");
      return SL_ERROR;
    }
  }
  free(impl->image_paste_path_template);
  impl->image_paste_path_template = copy;
  return SL_OK;
}

static int sl_set_prompt_queue_method(sl_t *self, int enabled, int max_entries,
                                      int preview_entries) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (!impl || enabled < 0 || max_entries < 1 || preview_entries < 1) {
    sl_set_error(self, "invalid prompt queue configuration");
    return SL_ERROR_INVALID;
  }
  if (!enabled && impl->prompt_queue.editing.info.id) {
    sl_set_error(self,
                 "finish or reject the queued edit before disabling queueing");
    return SL_ERROR_INVALID;
  }
  if (enabled &&
      impl->prompt_queue.len + (impl->prompt_queue.editing.info.id ? 1 : 0) >
          max_entries) {
    sl_set_error(self, "prompt queue exceeds requested capacity");
    return SL_ERROR_INVALID;
  }
  if (!enabled)
    sl_prompt_queue_clear_raw(&impl->prompt_queue);
  if (!enabled)
    impl->prompt_queue.stopped = 0;
  impl->prompt_queue.enabled = enabled;
  impl->prompt_queue.max_entries = max_entries;
  impl->prompt_queue.preview_entries = preview_entries;
  sl_prompt_queue_sync_queued_turns_delivery(impl);
  return SL_OK;
}

static int sl_set_prompt_queue_display_delay_method(sl_t *self, int delay_ms) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl || delay_ms < 0) {
    sl_set_error(self, "invalid prompt queue display delay");
    return SL_ERROR_INVALID;
  }
  impl->prompt_queue.display_delay_ms = delay_ms;
  if (impl->active_prompt && sl_render_apply(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static void sl_prompt_queue_profile_keys(sl_prompt_queue_profile_t profile,
                                         sl_prompt_queue_keys_t *keys) {
  if (!keys)
    return;
  keys->enqueue_draft = SL_KEY_TAB;
  keys->edit_newest = SL_KEY_ALT_E;
  keys->submit_or_promote_newest = SL_KEY_NONE;
  if (profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) {
    keys->enqueue_draft = SL_KEY_ENTER;
    keys->submit_or_promote_newest = SL_KEY_ALT_ENTER;
  }
}

static size_t sl_prompt_queue_count_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl((sl_t *)self);
  return impl ? (size_t)impl->prompt_queue.len : 0;
}

static size_t sl_prompt_queue_capacity_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl((sl_t *)self);
  return impl ? (size_t)impl->prompt_queue.max_entries : 0;
}

static int sl_prompt_queue_peek_method(const sl_t *self, size_t index,
                                       char **out) {
  sl_impl_t *impl;
  char *copy;
  if (out)
    *out = NULL;
  impl = sl_impl((sl_t *)self);
  if (!impl || !out) {
    sl_set_error((sl_t *)self, "invalid prompt queue peek arguments");
    return SL_ERROR_INVALID;
  }
  if (!sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0)) {
    sl_set_error((sl_t *)self, "prompt queue index is out of range");
    return SL_ERROR_INVALID;
  }
  copy = sl_strdup(impl->prompt_queue.items[index].text);
  if (!copy) {
    sl_set_error((sl_t *)self, "failed to copy prompt queue entry");
    return SL_ERROR_NOMEM;
  }
  *out = copy;
  return SL_OK;
}

static int sl_prompt_queue_insert_mode(sl_t *self, size_t index,
                                       const char *text, int held,
                                       sl_prompt_queue_mode_t mode,
                                       sl_prompt_id_t *out_id) {
  sl_impl_t *impl;
  int rc;
  if (out_id)
    *out_id = 0;
  impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  if (!text || text[0] == '\0' || (held != 0 && held != 1) ||
      strlen(text) > impl->line_max_len ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 1)) {
    sl_set_error(self, "prompt queue insertion requires text within the line "
                       "limit and a valid index");
    return SL_ERROR_INVALID;
  }
  rc = sl_prompt_queue_insert_raw(impl, (int)index, text, mode, held, 0);
  if (rc == 1) {
    sl_set_error(self, "prompt queue is full");
    return SL_ERROR_FULL;
  }
  if (rc != 0) {
    sl_set_error(self, "failed to insert prompt queue entry");
    return SL_ERROR_NOMEM;
  }
  if (out_id)
    *out_id = impl->prompt_queue.items[index].info.id;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_insert_method(sl_t *self, size_t index,
                                         const char *text, int held,
                                         sl_prompt_id_t *out_id) {
  return sl_prompt_queue_insert_mode(self, index, text, held,
                                     SL_PROMPT_QUEUE_MODE_QUEUED, out_id);
}

static int sl_inject_queued_prompt_method(sl_t *self, const char *text,
                                          sl_prompt_id_t *out_id) {
  const sl_impl_t *impl = sl_impl(self);
  return sl_prompt_queue_insert_mode(
      self, impl ? (size_t)impl->prompt_queue.len : 0, text, 1,
      SL_PROMPT_QUEUE_MODE_QUEUED, out_id);
}

static int sl_inject_steer_prompt_method(sl_t *self, const char *text,
                                         sl_prompt_id_t *out_id) {
  const sl_impl_t *impl = sl_impl(self);
  return sl_prompt_queue_insert_mode(
      self, impl ? (size_t)impl->prompt_queue.len : 0, text, 1,
      SL_PROMPT_QUEUE_MODE_STEER, out_id);
}

static int sl_set_auto_approval_method(sl_t *self, int enabled) {
  sl_impl_t *impl = sl_impl(self);
  int i;
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (!impl || (enabled != 0 && enabled != 1)) {
    sl_set_error(self, "auto_approval must be 0 or 1");
    return SL_ERROR_INVALID;
  }
  impl->prompt_queue.auto_approval = enabled;
  if (enabled) {
    sl_prompt_queue_release_approval(&impl->prompt_queue,
                                     impl->prompt_queue.approval_id);
    for (i = 0; i < impl->prompt_queue.len; i++)
      impl->prompt_queue.items[i].info.held = 0;
    impl->prompt_queue.editing.info.held = 0;
    sl_prompt_queue_schedule(impl);
  }
  return SL_OK;
}

static int sl_get_auto_approval_method(const sl_t *self, int *out) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (!impl || !out)
    return SL_ERROR_INVALID;
  *out = impl->prompt_queue.auto_approval;
  return SL_OK;
}

static int sl_prompt_queue_append_method(sl_t *self, const char *text, int held,
                                         sl_prompt_id_t *out_id) {
  const sl_impl_t *impl = sl_impl(self);
  return sl_prompt_queue_insert_method(
      self, impl ? (size_t)impl->prompt_queue.len : 0, text, held, out_id);
}

static int sl_prompt_queue_replace_method(sl_t *self, size_t index,
                                          const char *text) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_t *queue;
  sl_prompt_queue_entry_t *entry;
  sl_prompt_queue_policy_t policy;
  char *copy;
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  if (!text || text[0] == '\0' || strlen(text) > impl->line_max_len ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0)) {
    sl_set_error(self, "prompt queue replacement requires text within the line "
                       "limit and a valid index");
    return SL_ERROR_INVALID;
  }
  queue = &impl->prompt_queue;
  entry = &queue->items[index];
  policy = entry->info.policy;
  if (queue->policy_callback) {
    int rc = sl_prompt_queue_classify(self, text, entry->info.mode, &policy);
    if (rc != SL_OK)
      return rc;
  }
  copy = sl_strdup(text);
  if (!copy) {
    sl_set_error(self, "failed to replace prompt queue entry");
    return SL_ERROR_NOMEM;
  }
  if (strcmp(entry->text, text))
    sl_invalidate_approval(queue, entry->info.id);
  free(entry->text);
  entry->text = copy;
  entry->info.policy = policy;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_promotion_eligible(const sl_prompt_queue_t *queue,
                                              int index) {
  sl_prompt_queue_entry_info_t info = queue->items[index].info;
  info.stopped = 0;
  return sl_prompt_queue_entry_eligible(queue, &info, index);
}

static int sl_prompt_queue_promotion_ready_method(const sl_t *self,
                                                  size_t index, int *out) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (out)
    *out = 0;
  if (impl && impl->backend)
    return SL_ERROR_UNSUPPORTED;
  if (!impl || !out || !sl_prompt_queue_enabled(impl) ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0))
    return SL_ERROR_INVALID;
  *out = sl_prompt_queue_promotion_eligible(&impl->prompt_queue, (int)index);
  return SL_OK;
}

static int sl_prompt_queue_take_local(sl_t *self, size_t index, char **out,
                                      int promote) {
  sl_impl_t *impl;
  if (out)
    *out = NULL;
  impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (impl)
    impl->prompt_queue.last_id = 0;
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  if (!out || !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0)) {
    sl_set_error(self,
                 "prompt queue take requires an output and a valid index");
    return SL_ERROR_INVALID;
  }
  if (!(promote ? sl_prompt_queue_promotion_eligible(&impl->prompt_queue,
                                                     (int)index)
                : sl_prompt_queue_eligible(&impl->prompt_queue, (int)index))) {
    sl_set_error(self, "queued prompt is not eligible for delivery");
    return SL_ERROR_INVALID;
  }
  *out = sl_prompt_queue_deliver_raw(&impl->prompt_queue, (int)index);
  if (!*out) {
    sl_set_error(self, "failed to take prompt queue entry");
    return SL_ERROR;
  }
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_take_method(sl_t *self, size_t index, char **out) {
  return sl_prompt_queue_take_local(self, index, out, 0);
}

int sl_prompt_queue_take_promoted(sl_t *self, size_t index, char **out) {
  return sl_prompt_queue_take_local(self, index, out, 1);
}

int sl_prompt_queue_promotion_ready(const sl_t *self, size_t index, int *out) {
  if (!self || !self->prompt_queue_promotion_ready)
    return SL_ERROR_INVALID;
  return self->prompt_queue_promotion_ready(self, index, out);
}

static int sl_prompt_queue_get_mode_method(const sl_t *self, size_t index,
                                           sl_prompt_queue_mode_t *out) {
  const sl_impl_t *impl = sl_impl((sl_t *)self);
  if (!impl || !out ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0)) {
    sl_set_error((sl_t *)self, "invalid prompt queue mode query");
    return SL_ERROR_INVALID;
  }
  *out = impl->prompt_queue.items[index].info.mode;
  return SL_OK;
}

static int sl_prompt_queue_update_mode(sl_t *self, size_t index,
                                       sl_prompt_queue_mode_t mode,
                                       int promote) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_t *queue;
  sl_prompt_queue_entry_t *entry;
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (!impl || !sl_prompt_queue_enabled(impl) ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0) ||
      (mode != SL_PROMPT_QUEUE_MODE_QUEUED &&
       mode != SL_PROMPT_QUEUE_MODE_STEER)) {
    sl_set_error(self, "invalid prompt queue mode update");
    return SL_ERROR_INVALID;
  }
  queue = &impl->prompt_queue;
  entry = &queue->items[index];
  if (entry->info.mode != mode)
    sl_invalidate_approval(queue, entry->info.id);
  entry->info.mode = mode;
  if (promote)
    entry->info.stopped = 0;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_set_mode_method(sl_t *self, size_t index,
                                           sl_prompt_queue_mode_t mode) {
  return sl_prompt_queue_update_mode(self, index, mode, 0);
}

int sl_prompt_queue_promote(sl_t *self, size_t index) {
  return sl_prompt_queue_update_mode(self, index, SL_PROMPT_QUEUE_MODE_STEER,
                                     1);
}

static int sl_prompt_queue_info_method(const sl_t *self, size_t index,
                                       sl_prompt_queue_entry_info_t *out) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (out)
    memset(out, 0, sizeof(*out));
  if (!impl || !out ||
      !sl_prompt_queue_index_valid(index, impl->prompt_queue.len, 0)) {
    sl_set_error((sl_t *)self, "invalid prompt queue info query");
    return SL_ERROR_INVALID;
  }
  *out = impl->prompt_queue.items[index].info;
  out->eligible = sl_prompt_queue_eligible(&impl->prompt_queue, (int)index);
  return SL_OK;
}

static int
sl_prompt_queue_draft_info_method(const sl_t *self,
                                  sl_prompt_queue_entry_info_t *out) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (out)
    memset(out, 0, sizeof(*out));
  if (!impl || !out)
    return SL_ERROR_INVALID;
  *out = impl->prompt_queue.editing.info;
  out->eligible = 0;
  return SL_OK;
}

static int sl_prompt_queue_approve_method(sl_t *self, sl_prompt_id_t id) {
  sl_impl_t *impl = sl_impl(self);
  int i;
  if (impl && impl->backend)
    return sl_backend_action(self, id, SL_QUEUE_APPROVE);
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK || !id)
    return SL_ERROR_INVALID;
  if (impl->prompt_queue.editing.info.id == id) {
    if (sl_prompt_queue_require_fifo(self, impl,
                                     &impl->prompt_queue.editing.info) != SL_OK)
      return SL_ERROR_INVALID;
    sl_prompt_queue_release_approval(&impl->prompt_queue, id);
    impl->prompt_queue.editing.info.held = 0;
    return SL_OK;
  }
  for (i = 0; i < impl->prompt_queue.len; i++) {
    sl_prompt_queue_entry_info_t *info = &impl->prompt_queue.items[i].info;
    if (info->id != id)
      continue;
    if (sl_prompt_queue_require_fifo(self, impl, info) != SL_OK)
      return SL_ERROR_INVALID;
    sl_prompt_queue_release_approval(&impl->prompt_queue, id);
    info->held = 0;
    sl_prompt_queue_schedule(impl);
    return SL_OK;
  }
  sl_set_error(self, "prompt queue identity does not exist");
  return SL_ERROR_INVALID;
}

static int sl_prompt_queue_reject_method(sl_t *self, sl_prompt_id_t id) {
  sl_impl_t *impl = sl_impl(self);
  int i;
  if (impl && impl->backend) {
    int status = sl_backend_action(self, id, SL_QUEUE_WITHDRAW);
    if (status == SL_OK && impl->prompt_queue.editing.info.id == id) {
      impl->history_search_active = 0;
      sl_queue_cached_edit_restore(self);
      impl->request_submit = 0;
      sl_history_nav_reset(impl);
    }
    return status;
  }
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK || !id)
    return SL_ERROR_INVALID;
  if (impl->prompt_queue.editing.info.id == id) {
    if (sl_prompt_queue_require_fifo(self, impl,
                                     &impl->prompt_queue.editing.info) != SL_OK)
      return SL_ERROR_INVALID;
    /* Rejection ends the search context as well as the edited identity.
     * Clear its undo baseline before replacing the candidate buffer. */
    impl->history_search_active = 0;
    if (sl_buf_set(self, "") != 0)
      return SL_ERROR_NOMEM;
    sl_prompt_queue_release_approval(&impl->prompt_queue, id);
    sl_prompt_queue_finish_edit(&impl->prompt_queue);
    impl->request_submit = 0;
    /* The read loop owns the retired search allocation and frees it on
     * exit/restart. Ctrl-G can no longer restore rejected content. */
    sl_history_nav_reset(impl);
    sl_prompt_queue_schedule(impl);
    return SL_OK;
  }
  for (i = 0; i < impl->prompt_queue.len; i++) {
    if (impl->prompt_queue.items[i].info.id == id) {
      if (sl_prompt_queue_require_fifo(
              self, impl, &impl->prompt_queue.items[i].info) != SL_OK)
        return SL_ERROR_INVALID;
      sl_prompt_queue_release_approval(&impl->prompt_queue, id);
      free(sl_prompt_queue_take_raw(&impl->prompt_queue, i));
      sl_prompt_queue_schedule(impl);
      return SL_OK;
    }
  }
  sl_set_error(self, "prompt queue identity does not exist");
  return SL_ERROR_INVALID;
}

static sl_prompt_id_t sl_last_prompt_id_method(const sl_t *self) {
  const sl_impl_t *impl = sl_impl_const(self);
  return impl ? impl->prompt_queue.last_id : 0;
}

static int sl_prompt_queue_clear_method(sl_t *self) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (!impl) {
    sl_set_error(self, "invalid prompt queue handle");
    return SL_ERROR_INVALID;
  }
  sl_prompt_queue_clear_raw(&impl->prompt_queue);
  return SL_OK;
}

static int sl_prompt_queue_enqueue_local(sl_t *self, sl_impl_t *impl) {
  int rc, managed_edit;
  char *text;
  text = sl_prepare_prompt_method(self, impl->buf);
  if (!text) {
    sl_set_error(self, "failed to prepare queued draft");
    return SL_ERROR_NOMEM;
  }
  rc = sl_prompt_queue_append_raw(impl, text, SL_PROMPT_QUEUE_MODE_QUEUED);
  free(text);
  if (rc == 1) {
    sl_set_error(self, "prompt queue is full");
    return SL_ERROR_FULL;
  }
  if (rc != 0) {
    sl_set_error(self, "failed to queue active draft");
    return SL_ERROR_NOMEM;
  }
  if (sl_prompt_queue_draft_adds_history(impl)) {
    int status = sl_history_add_impl(
        self, impl->prompt_queue.items[impl->prompt_queue.len - 1].text);
    if (status != SL_OK) {
      char *discard = sl_prompt_queue_take_raw(&impl->prompt_queue,
                                               impl->prompt_queue.len - 1);
      free(discard);
      return status;
    }
    impl->prompt_queue.items[impl->prompt_queue.len - 1].history_recorded = 1;
  }
  if (sl_buf_set(self, "") != 0) {
    free(sl_prompt_queue_take_raw(&impl->prompt_queue,
                                  impl->prompt_queue.len - 1));
    sl_set_error(self, "failed to clear queued draft");
    return SL_ERROR;
  }
  managed_edit = impl->prompt_queue.editing.info.policy.enqueue;
  sl_prompt_queue_finish_requeue(&impl->prompt_queue);
  impl->request_submit = 0;
  sl_history_nav_reset(impl);
  if (managed_edit)
    sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_enqueue_draft_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  int rc, empty;
  if (sl_image_pending(impl)) {
    sl_set_error(self, "image upload is pending");
    return SL_ERROR_NOT_READY;
  }
  if (impl && sl_completion_finish(self) != SL_OK)
    return SL_ERROR;
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  /* Empty Enter may be a no-op, but explicit enqueue must commit a draft
   * or delete an existing edit before retiring its paste. */
  empty = sl_prompt_is_empty(impl);
  if (!impl->active_readline ||
      (empty && !impl->prompt_queue.editing.info.id)) {
    sl_set_error(
        self, "prompt queue draft enqueue requires an active nonempty editor");
    return SL_ERROR_INVALID;
  }
  if (impl->backend)
    rc = sl_backend_submit(self, SL_PROMPT_QUEUE_MODE_QUEUED);
  else if (empty)
    rc = sl_prompt_queue_reject(self, impl->prompt_queue.editing.info.id);
  else
    rc = sl_prompt_queue_enqueue_local(self, impl);
  /* A failed enqueue leaves both the draft and its paste in progress. */
  if (rc == SL_OK)
    sl_finish_chat_paste(impl);
  return rc;
}

static int sl_set_prompt_queue_policy_method(
    sl_t *self, sl_prompt_queue_policy_callback_t callback, void *userdata) {
  sl_impl_t *impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  impl->prompt_queue.policy_callback = callback;
  impl->prompt_queue.policy_userdata = userdata;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_set_executable_method(sl_t *self, sl_prompt_id_t id,
                                                 int executable) {
  sl_impl_t *impl = sl_impl(self);
  sl_prompt_queue_entry_info_t *info = NULL;
  int i;
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK || !id ||
      (executable != 0 && executable != 1))
    return SL_ERROR_INVALID;
  if (impl->prompt_queue.editing.info.id == id)
    info = &impl->prompt_queue.editing.info;
  for (i = 0; !info && i < impl->prompt_queue.len; i++)
    if (impl->prompt_queue.items[i].info.id == id)
      info = &impl->prompt_queue.items[i].info;
  if (!info) {
    sl_set_error(self, "prompt queue identity does not exist");
    return SL_ERROR_INVALID;
  }
  info->policy.executable = executable;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_get_prompt_queue_stopped_method(const sl_t *self, int *out) {
  const sl_impl_t *impl = sl_impl_const(self);
  if (!impl || !out)
    return SL_ERROR_INVALID;
  *out = impl->prompt_queue.stopped;
  return SL_OK;
}

static int sl_prompt_queue_stop_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (impl && impl->backend) {
    sl_queue_request_t request;
    memset(&request, 0, sizeof(request));
    request.operation = SL_QUEUE_STOP;
    return sl_queue_backend_request(self, &request, NULL);
  }
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  impl->prompt_queue.stopped = 1;
  {
    int i;
    for (i = 0; i < impl->prompt_queue.len; ++i)
      impl->prompt_queue.items[i].info.stopped = 1;
    impl->prompt_queue.editing.info.stopped = 1;
  }
  sl_prompt_queue_sync_queued_turns_delivery(impl);
  impl->request_queue_dispatch = 0;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int sl_prompt_queue_resume_method(sl_t *self) {
  sl_impl_t *impl = sl_impl(self);
  if (impl && impl->backend) {
    sl_queue_request_t request;
    memset(&request, 0, sizeof(request));
    request.operation = SL_QUEUE_RESUME;
    return sl_queue_backend_request(self, &request, NULL);
  }
  if (sl_prompt_queue_require_enabled(self, impl) != SL_OK)
    return SL_ERROR_INVALID;
  sl_prompt_queue_resume_backlog(impl);
  return SL_OK;
}

static int
sl_set_prompt_queue_delivery_method(sl_t *self,
                                    sl_prompt_queue_delivery_t delivery) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (impl && impl->backend)
    return sl_backend_unsupported(self);
  if (!impl || (delivery != SL_PROMPT_QUEUE_DELIVERY_AUTO &&
                delivery != SL_PROMPT_QUEUE_DELIVERY_MANUAL)) {
    sl_set_error(self, "invalid prompt queue delivery mode");
    return SL_ERROR_INVALID;
  }
  impl->prompt_queue.host_controls_delivery =
      delivery == SL_PROMPT_QUEUE_DELIVERY_MANUAL;
  if (impl->prompt_queue.profile == SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) {
    sl_prompt_queue_sync_queued_turns_delivery(impl);
  } else
    impl->prompt_queue.delivery = delivery;
  sl_prompt_queue_schedule(impl);
  return SL_OK;
}

static int
sl_get_prompt_queue_delivery_method(const sl_t *self,
                                    sl_prompt_queue_delivery_t *out) {
  const sl_impl_t *impl;
  impl = sl_impl((sl_t *)self);
  if (!impl || !out) {
    sl_set_error((sl_t *)self, "invalid prompt queue delivery output");
    return SL_ERROR_INVALID;
  }
  *out = impl->prompt_queue.delivery;
  return SL_OK;
}

static int
sl_set_prompt_queue_profile_method(sl_t *self,
                                   sl_prompt_queue_profile_t profile) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || (profile != SL_PROMPT_QUEUE_PROFILE_DEFAULT &&
                profile != SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS)) {
    sl_set_error(self, "invalid prompt queue profile");
    return SL_ERROR_INVALID;
  }
  impl->prompt_queue.profile = profile;
  if (impl->backend) {
    sl_prompt_queue_profile_keys(profile, &impl->prompt_queue.keys);
    return SL_OK;
  }
  impl->prompt_queue.host_controls_delivery = 0;
  if (profile != SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) {
    impl->prompt_queue.delivery = SL_PROMPT_QUEUE_DELIVERY_AUTO;
    sl_prompt_queue_resume_backlog(impl);
  }
  sl_prompt_queue_profile_keys(profile, &impl->prompt_queue.keys);
  sl_prompt_queue_sync_queued_turns_delivery(impl);
  return SL_OK;
}

static int sl_get_prompt_queue_profile_method(const sl_t *self,
                                              sl_prompt_queue_profile_t *out) {
  const sl_impl_t *impl;
  impl = sl_impl((sl_t *)self);
  if (!impl || !out) {
    sl_set_error((sl_t *)self, "invalid prompt queue profile output");
    return SL_ERROR_INVALID;
  }
  *out = impl->prompt_queue.profile;
  return SL_OK;
}

static int sl_prompt_queue_keys_valid(const sl_prompt_queue_keys_t *keys) {
  if (!keys)
    return 0;
  if (keys->enqueue_draft != SL_KEY_NONE &&
      (keys->enqueue_draft == keys->edit_newest ||
       keys->enqueue_draft == keys->submit_or_promote_newest))
    return 0;
  if (keys->edit_newest != SL_KEY_NONE &&
      keys->edit_newest == keys->submit_or_promote_newest)
    return 0;
  return 1;
}

static int sl_set_prompt_queue_keys_method(sl_t *self,
                                           const sl_prompt_queue_keys_t *keys) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || !sl_prompt_queue_keys_valid(keys)) {
    sl_set_error(self, "prompt queue keys must be non-duplicate actions");
    return SL_ERROR_INVALID;
  }
  impl->prompt_queue.keys = *keys;
  return SL_OK;
}

static int sl_get_prompt_queue_keys_method(const sl_t *self,
                                           sl_prompt_queue_keys_t *out) {
  const sl_impl_t *impl;
  impl = sl_impl((sl_t *)self);
  if (!impl || !out) {
    sl_set_error((sl_t *)self, "invalid prompt queue keys output");
    return SL_ERROR_INVALID;
  }
  *out = impl->prompt_queue.keys;
  return SL_OK;
}

static int sl_set_prompt_theme_method(sl_t *self, sl_prompt_theme_t theme) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || theme < SL_PROMPT_THEME_PLAIN ||
      theme > SL_PROMPT_THEME_DEFAULT) {
    sl_set_error(self, "invalid prompt theme");
    return SL_ERROR_INVALID;
  }
  impl->prompt_theme = theme;
  return SL_OK;
}

static int sl_set_quoted_prompt_prefix_method(sl_t *self, const char *prefix) {
  sl_impl_t *impl = sl_impl(self);
  char *copy = NULL;
  if (!impl ||
      (prefix && (prefix[0] == '\0' || !sl_statusline_text_valid(prefix)))) {
    sl_set_error(
        self,
        "quoted prompt prefix must be nonempty printable single-line UTF-8");
    return SL_ERROR_INVALID;
  }
  if (prefix) {
    copy = strdup(prefix);
    if (!copy) {
      sl_set_error(self, "failed to allocate quoted prompt prefix");
      return SL_ERROR;
    }
  }
  free(impl->quoted_prompt_prefix);
  impl->quoted_prompt_prefix = copy;
  return SL_OK;
}

static int sl_set_quoted_prompt_style_method(sl_t *self,
                                             const sl_quote_style_t *style) {
  sl_impl_t *impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  if (style) {
    impl->quoted_prompt_style = *style;
    impl->quoted_prompt_style_custom = 1;
  } else {
    memset(&impl->quoted_prompt_style, 0, sizeof(impl->quoted_prompt_style));
    impl->quoted_prompt_style_custom = 0;
  }
  return SL_OK;
}

static int sl_set_statusline_method(sl_t *self, int enabled,
                                    size_t starting_element) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || enabled < 0) {
    sl_set_error(self, "invalid status line configuration");
    return SL_ERROR_INVALID;
  }
  impl->statusline.enabled = enabled;
  impl->statusline.start_element = starting_element;
  return SL_OK;
}

static int sl_set_status_message_method(sl_t *self, const char *message) {
  sl_impl_t *impl;
  char *copy;
  impl = sl_impl(self);
  if (!impl || !sl_statusline_text_valid(message)) {
    sl_set_error(self, "status message must be printable single-line UTF-8");
    return SL_ERROR_INVALID;
  }
  copy = message && message[0] ? sl_strdup(message) : NULL;
  if (message && message[0] && !copy) {
    sl_set_error(self, "failed to allocate status message");
    return SL_ERROR_NOMEM;
  }
  free(impl->status_message);
  impl->status_message = copy;
  if (impl->active_prompt && sl_render_refresh(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static int sl_set_status_message_prefix_method(sl_t *self, const char *prefix) {
  sl_impl_t *impl;
  char *copy;
  impl = sl_impl(self);
  if (!impl || !sl_statusline_text_valid(prefix)) {
    sl_set_error(self,
                 "status message prefix must be printable single-line UTF-8");
    return SL_ERROR_INVALID;
  }
  copy = prefix ? sl_strdup(prefix) : NULL;
  if (prefix && !copy) {
    sl_set_error(self, "failed to allocate status message prefix");
    return SL_ERROR_NOMEM;
  }
  free(impl->status_message_prefix);
  impl->status_message_prefix = copy;
  if (impl->active_prompt && sl_render_refresh(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static int sl_set_status_message_colors_method(sl_t *self,
                                               sl_theme_color_t prefix_color,
                                               sl_theme_color_t text_color) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || prefix_color < SL_THEME_COLOR_MUTED ||
      prefix_color > SL_THEME_COLOR_ELEMENT_7 ||
      text_color < SL_THEME_COLOR_MUTED ||
      text_color > SL_THEME_COLOR_ELEMENT_7) {
    sl_set_error(self, "invalid status message theme color");
    return SL_ERROR_INVALID;
  }
  impl->status_message_prefix_color = prefix_color;
  impl->status_message_text_color = text_color;
  if (impl->active_prompt && sl_render_refresh(self, impl->active_prompt) != 0)
    return SL_ERROR_IO;
  return SL_OK;
}

static int sl_set_status_elements_method(sl_t *self,
                                         const char *const *elements,
                                         size_t count) {
  char *copies[SL_STATUS_MAX_ELEMENTS];
  sl_impl_t *impl;
  size_t i;
  size_t limit;
  int result;
  int truncated;
  memset(copies, 0, sizeof(copies));
  impl = sl_impl(self);
  if (!impl || (count > 0 && !elements)) {
    sl_set_error(self, "invalid status line elements");
    return SL_ERROR_INVALID;
  }
  truncated = count > SL_STATUS_MAX_ELEMENTS;
  result = SL_ERROR_NOMEM;
  limit = truncated ? SL_STATUS_MAX_ELEMENTS - 1 : count;
  for (i = 0; i < limit; i++) {
    if (!sl_statusline_text_valid(elements[i])) {
      sl_set_error(self, "status line element contains control characters");
      result = SL_ERROR_INVALID;
      goto fail;
    }
    if (elements[i]) {
      copies[i] = sl_strdup(elements[i]);
      if (!copies[i]) {
        sl_set_error(self, "failed to allocate status line element");
        goto fail;
      }
    }
  }
  if (truncated) {
    copies[SL_STATUS_MAX_ELEMENTS - 1] = sl_strdup("...");
    if (!copies[SL_STATUS_MAX_ELEMENTS - 1]) {
      sl_set_error(self, "failed to allocate status line truncation");
      goto fail;
    }
    limit = SL_STATUS_MAX_ELEMENTS;
  }
  sl_statusline_clear(&impl->statusline);
  for (i = 0; i < limit; i++) {
    impl->statusline.elements[i] = copies[i];
    copies[i] = NULL;
  }
  impl->statusline.count = limit;
  impl->statusline.truncated = truncated;
  return SL_OK;

fail:
  for (i = 0; i < SL_STATUS_MAX_ELEMENTS; i++)
    free(copies[i]);
  return result;
}

static int sl_set_status_element_method(sl_t *self, size_t index,
                                        const char *element) {
  char *copy;
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || index >= SL_STATUS_MAX_ELEMENTS ||
      !sl_statusline_text_valid(element)) {
    sl_set_error(self, "invalid status line element");
    return SL_ERROR_INVALID;
  }
  copy = element ? sl_strdup(element) : NULL;
  if (element && !copy) {
    sl_set_error(self, "failed to allocate status line element");
    return SL_ERROR_NOMEM;
  }
  free(impl->statusline.elements[index]);
  impl->statusline.elements[index] = copy;
  if (copy && index + 1 > impl->statusline.count)
    impl->statusline.count = index + 1;
  while (impl->statusline.count > 0 &&
         !impl->statusline.elements[impl->statusline.count - 1])
    impl->statusline.count--;
  if (index == SL_STATUS_MAX_ELEMENTS - 1 && !copy)
    impl->statusline.truncated = 0;
  return SL_OK;
}

static int sl_set_status_busy_method(sl_t *self, int busy) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || busy < 0) {
    sl_set_error(self, "invalid status busy state");
    return SL_ERROR_INVALID;
  }
  impl->statusline.busy = busy;
  impl->statusline.spinner_time_valid = 0;
  sl_prompt_queue_sync_queued_turns_delivery(impl);
  return SL_OK;
}

static int sl_set_status_spinner_method(sl_t *self, int enabled) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl || enabled < 0) {
    sl_set_error(self, "invalid status spinner configuration");
    return SL_ERROR_INVALID;
  }
  impl->statusline.spinner = enabled;
  impl->statusline.spinner_frame = 0;
  impl->statusline.spinner_time_valid = 0;
  return SL_OK;
}

static int sl_set_status_idle_marker_method(sl_t *self, char marker) {
  sl_impl_t *impl;
  unsigned char value;
  impl = sl_impl(self);
  value = (unsigned char)marker;
  if (!impl || (marker != '\0' && (value < 0x20 || value > 0x7e))) {
    sl_set_error(self, "invalid status idle marker");
    return SL_ERROR_INVALID;
  }
  impl->statusline.idle_marker = marker;
  return SL_OK;
}

static int sl_set_idle_callback_method(sl_t *self, sl_idle_callback_t callback,
                                       void *userdata) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  impl->idle_callback = callback;
  impl->idle_userdata = userdata;
  return SL_OK;
}

static int sl_watch_events_valid(unsigned int events) {
  unsigned int allowed;
  allowed = SL_WATCH_READ | SL_WATCH_WRITE | SL_WATCH_ERROR | SL_WATCH_HANGUP;
  return events != 0 && (events & ~allowed) == 0;
}

static int sl_watch_add_method(sl_t *self, int fd, unsigned int events,
                               sl_watch_callback_t callback, void *userdata,
                               sl_watch_id_t *out_id) {
  sl_impl_t *impl;
  sl_watch_id_t id;
  int i;
  if (out_id)
    *out_id = 0;
  impl = sl_impl(self);
  if (!impl || !out_id || fd < 0 || !callback ||
      !sl_watch_events_valid(events) || !isatty(impl->input_fd) ||
      !isatty(impl->output_fd)) {
    sl_set_error(self, "external watches require an interactive TTY handle");
    return SL_ERROR_INVALID;
  }
  for (i = 0; i < SL_MAX_WATCHES; i++) {
    if (impl->watches[i].id == 0)
      break;
  }
  if (i == SL_MAX_WATCHES) {
    sl_set_error(self, "too many external event watches");
    return SL_ERROR_FULL;
  }
  id = impl->next_watch_id;
  do {
    id++;
    if (id == 0)
      id++;
  } while (sl_watch_find(impl, id));
  impl->next_watch_id = id;
  impl->watches[i].id = id;
  impl->watches[i].fd = fd;
  impl->watches[i].events = events;
  impl->watches[i].callback = callback;
  impl->watches[i].userdata = userdata;
  *out_id = id;
  return SL_OK;
}

static int sl_watch_modify_method(sl_t *self, sl_watch_id_t id,
                                  unsigned int events) {
  sl_impl_t *impl;
  sl_watch_t *watch;
  impl = sl_impl(self);
  if (!impl || !sl_watch_events_valid(events)) {
    sl_set_error(self, "invalid external event watch conditions");
    return SL_ERROR_INVALID;
  }
  watch = sl_watch_find(impl, id);
  if (!watch) {
    sl_set_error(self, "external event watch was not found");
    return SL_ERROR_INVALID;
  }
  watch->events = events;
  return SL_OK;
}

static int sl_watch_remove_method(sl_t *self, sl_watch_id_t id) {
  sl_impl_t *impl;
  sl_watch_t *watch;
  impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  watch = sl_watch_find(impl, id);
  if (!watch) {
    sl_set_error(self, "external event watch was not found");
    return SL_ERROR_INVALID;
  }
  memset(watch, 0, sizeof(*watch));
  return SL_OK;
}

static int sl_watch_clear_method(sl_t *self) {
  sl_impl_t *impl;
  impl = sl_impl(self);
  if (!impl)
    return SL_ERROR_INVALID;
  memset(impl->watches, 0, sizeof(impl->watches));
  return SL_OK;
}

static const char *sl_last_error_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl_const(self);
  if (!impl || impl->error[0] == '\0')
    return NULL;
  return impl->error;
}

static sl_readline_status_t sl_last_readline_status_method(const sl_t *self) {
  const sl_impl_t *impl;
  impl = sl_impl_const(self);
  if (!impl)
    return SL_READLINE_NONE;
  return impl->last_readline_status;
}

void sl_config_init(sl_config_t *config) {
  if (!config)
    return;
  config->input_fd = STDIN_FILENO;
  config->output_fd = STDOUT_FILENO;
  config->screen_width = 0;
  config->live_scroll_region = 0;
  config->history_max_len = SL_HISTORY_DEFAULT_MAX;
  config->line_max_len = SL_LINE_DEFAULT_MAX;
  config->prompt_queue = 0;
  config->prompt_queue_max_entries = SL_PROMPT_QUEUE_DEFAULT_MAX;
  config->prompt_queue_preview_entries = SL_PROMPT_QUEUE_DEFAULT_PREVIEWS;
  config->prompt_queue_display_delay_ms = 500;
  config->prompt_theme = SL_PROMPT_THEME_DEFAULT;
  config->statusline = 0;
  config->statusline_start_element = 0;
  config->status_spinner = 0;
  config->status_busy = 0;
  config->status_idle_marker = '+';
  config->clear_prompt_on_exit = 0;
  config->disable_image_paste = 0;
  config->image_paste_path_template = NULL;
  config->image_paste_callback = NULL;
  config->image_paste_context = NULL;
  config->image_paste_max_bytes = 0;
  config->image_paste_source_timeout_ms = 0;
  config->image_paste_host_timeout_ms = 0;
  config->image_paste_total_timeout_ms = 0;
  config->queue_backend = NULL;
  config->queue_backend_context = NULL;
  config->osc8_mode = SL_OSC8_OFF;
  config->disable_prompt_trim = 0;
  config->startup_banner = NULL;
}

static sl_t *sl_create_with_config_impl(const sl_config_t *config) {
  sl_config_t local;
  sl_t *self;
  sl_impl_t *impl;
  if (!config) {
    sl_config_init(&local);
    config = &local;
  }
  if (config->history_max_len < 0 || config->screen_width < 0 ||
      config->osc8_mode < SL_OSC8_OFF || config->osc8_mode > SL_OSC8_AUTO ||
      (!config->queue_backend && config->queue_backend_context) ||
      config->live_scroll_region < 0 || config->clear_prompt_on_exit < 0 ||
      config->disable_image_paste < 0 || config->disable_prompt_trim < 0 ||
      (!config->image_paste_callback && config->image_paste_context) ||
      config->image_paste_max_bytes > (size_t)INT_MAX ||
      config->image_paste_source_timeout_ms < 0 ||
      config->image_paste_host_timeout_ms < 0 ||
      config->image_paste_total_timeout_ms < 0 ||
      !sl_clipboard_valid_path_template(config->image_paste_path_template) ||
      config->prompt_queue < 0 || config->prompt_queue_max_entries < 1 ||
      config->prompt_queue_preview_entries < 1 ||
      config->prompt_queue_display_delay_ms < 0 ||
      config->prompt_theme < SL_PROMPT_THEME_PLAIN ||
      config->prompt_theme > SL_PROMPT_THEME_DEFAULT ||
      config->statusline < 0 || config->status_spinner < 0 ||
      config->status_busy < 0 ||
      (config->status_idle_marker != '\0' &&
       ((unsigned char)config->status_idle_marker < 0x20 ||
        (unsigned char)config->status_idle_marker > 0x7e)) ||
      config->line_max_len == 0 || config->line_max_len > (size_t)INT_MAX - 2)
    return NULL;
  self = (sl_t *)calloc(1, sizeof(*self));
  impl = (sl_impl_t *)calloc(1, sizeof(*impl));
  if (!self || !impl) {
    free(self);
    free(impl);
    return NULL;
  }
  self->readline = sl_readline_method;
  self->image_paste_start = sl_image_start;
  self->image_paste_start_source = sl_image_start_source;
  self->image_paste_prepare = sl_image_prepare;
  self->image_paste_pump = sl_image_pump;
  self->image_paste_resume = sl_image_resume;
  self->image_paste_complete = sl_image_complete;
  self->image_paste_cancel = sl_image_cancel;
  self->set_completion_providers = sl_set_completion_providers_method;
  self->set_completion_predicate = sl_set_completion_predicate_method;
  self->set_osc8_mode = sl_set_osc8_mode_method;
  self->get_osc8_info = sl_get_osc8_info_method;
  self->destroy = sl_destroy_method;
  self->free_string = sl_free_string_method;
  self->history_add = sl_history_add_impl;
  self->history_set_max_len = sl_history_set_max;
  self->history_save = sl_history_save_impl;
  self->history_load = sl_history_load_impl;
  self->history_set_backend = sl_history_set_backend_impl;
  self->history_open = sl_history_open_impl;
  self->history_close = sl_history_close_impl;
  self->history_compact = sl_history_compact_impl;
  self->history_set_auto_add = sl_history_set_auto_add_impl;
  self->history_search_active = sl_history_search_active_impl;
  self->set_screen_width = sl_set_screen_width_method;
  self->set_live_scroll_region = sl_set_live_scroll_region_method;
  self->set_image_paste_path_template = sl_set_image_paste_path_template_method;
  self->set_idle_callback = sl_set_idle_callback_method;
  self->watch_add = sl_watch_add_method;
  self->watch_modify = sl_watch_modify_method;
  self->watch_remove = sl_watch_remove_method;
  self->watch_clear = sl_watch_clear_method;
  self->output_stream_begin = sl_output_stream_begin_method;
  self->output_stream_reconcile = sl_output_stream_reconcile_method;
  self->output_stream_write = sl_output_stream_write_method;
  self->output_stream_end = sl_output_stream_end_method;
  self->output_stream_end_for_handoff = sl_output_stream_end_for_handoff_method;
  sl_terminal_init_receiver(self);
  sl_transcript_init_receiver(self);
  self->output_stream_write_quoted_prompt =
      sl_output_stream_write_quoted_prompt_method;
  self->set_quoted_prompt_prefix = sl_set_quoted_prompt_prefix_method;
  self->set_quoted_prompt_style = sl_set_quoted_prompt_style_method;
  self->set_status_message_prefix = sl_set_status_message_prefix_method;
  self->set_status_message_colors = sl_set_status_message_colors_method;
  self->bind_key = sl_bind_key_method;
  self->insert = sl_buf_insert_cstr;
  self->set_buffer = sl_buf_set_public;
  self->buffer = sl_buffer_method;
  self->cursor = sl_cursor_method;
  self->set_cursor = sl_set_cursor_method;
  self->submit = sl_submit_method;
  self->set_prompt_trim = sl_set_prompt_trim_method;
  self->get_prompt_trim = sl_get_prompt_trim_method;
  self->prepare_prompt = sl_prepare_prompt_method;
  self->simulate_prompt = sl_simulate_prompt_method;
  self->cancel_prompt_simulation = sl_cancel_prompt_simulation_method;
  self->cancel = sl_cancel_method;
  self->suspend = sl_suspend_method;
  self->print_above = sl_print_above_method;
  self->last_readline_status = sl_last_readline_status_method;
  self->last_error = sl_last_error_method;
  self->impl = impl;
  self->next_prompt = sl_next_prompt_method;
  self->set_prompt_queue = sl_set_prompt_queue_method;
  self->set_prompt_queue_display_delay =
      sl_set_prompt_queue_display_delay_method;
  self->set_prompt_theme = sl_set_prompt_theme_method;
  self->set_statusline = sl_set_statusline_method;
  self->set_status_message = sl_set_status_message_method;
  impl->status_message_prefix_color = SL_THEME_COLOR_MUTED;
  impl->status_message_text_color = SL_THEME_COLOR_SECONDARY;
  self->prompt_queue_get_mode = sl_prompt_queue_get_mode_method;
  self->prompt_queue_set_mode = sl_prompt_queue_set_mode_method;
  self->set_status_elements = sl_set_status_elements_method;
  self->set_status_element = sl_set_status_element_method;
  self->set_status_busy = sl_set_status_busy_method;
  self->set_status_spinner = sl_set_status_spinner_method;
  self->set_status_idle_marker = sl_set_status_idle_marker_method;
  self->prompt_queue_count = sl_prompt_queue_count_method;
  self->prompt_queue_capacity = sl_prompt_queue_capacity_method;
  self->prompt_queue_peek = sl_prompt_queue_peek_method;
  self->prompt_queue_insert = sl_prompt_queue_insert_method;
  self->prompt_queue_append = sl_prompt_queue_append_method;
  self->inject_queued_prompt = sl_inject_queued_prompt_method;
  self->inject_steer_prompt = sl_inject_steer_prompt_method;
  self->set_auto_approval = sl_set_auto_approval_method;
  self->get_auto_approval = sl_get_auto_approval_method;
  self->prompt_queue_replace = sl_prompt_queue_replace_method;
  self->prompt_queue_take = sl_prompt_queue_take_method;
  self->prompt_queue_take_promoted = sl_prompt_queue_take_promoted;
  self->prompt_queue_promote = sl_prompt_queue_promote;
  self->prompt_queue_promotion_ready = sl_prompt_queue_promotion_ready_method;
  self->prompt_queue_clear = sl_prompt_queue_clear_method;
  self->prompt_queue_enqueue_draft = sl_prompt_queue_enqueue_draft_method;
  self->prompt_queue_info = sl_prompt_queue_info_method;
  self->prompt_queue_draft_info = sl_prompt_queue_draft_info_method;
  self->prompt_queue_approve = sl_prompt_queue_approve_method;
  self->prompt_queue_reject = sl_prompt_queue_reject_method;
  self->last_prompt_id = sl_last_prompt_id_method;
  self->set_prompt_queue_delivery = sl_set_prompt_queue_delivery_method;
  self->get_prompt_queue_delivery = sl_get_prompt_queue_delivery_method;
  self->set_prompt_queue_profile = sl_set_prompt_queue_profile_method;
  self->get_prompt_queue_profile = sl_get_prompt_queue_profile_method;
  self->set_prompt_queue_keys = sl_set_prompt_queue_keys_method;
  self->get_prompt_queue_keys = sl_get_prompt_queue_keys_method;
  self->set_prompt_queue_policy = sl_set_prompt_queue_policy_method;
  self->prompt_queue_set_executable = sl_prompt_queue_set_executable_method;
  self->get_prompt_queue_stopped = sl_get_prompt_queue_stopped_method;
  self->prompt_queue_resume = sl_prompt_queue_resume_method;
  self->prompt_queue_stop = sl_prompt_queue_stop_method;
  self->queue_backend_request = sl_queue_backend_request_impl;
  self->queue_backend_result = sl_queue_backend_result_impl;
  self->queue_backend_update = sl_queue_backend_update_impl;
  self->queue_backend_info = sl_queue_backend_info_impl;
  self->queue_backend_entry = sl_queue_backend_entry_impl;
  self->queue_backend_pending = sl_queue_backend_pending_impl;
  self->queue_backend_recover = sl_queue_backend_recover_impl;
  impl->input_fd = config->input_fd >= 0 ? config->input_fd : STDIN_FILENO;
  impl->output_fd = config->output_fd >= 0 ? config->output_fd : STDOUT_FILENO;
  impl->startup_banner = config->startup_banner;
  (void)sl_set_osc8_mode_method(self, config->osc8_mode);
  impl->screen_width = config->screen_width;
  impl->line_max_len = config->line_max_len;
  impl->disable_prompt_trim = config->disable_prompt_trim;
  impl->live_scroll_region = config->live_scroll_region;
  impl->clear_prompt_on_exit = config->clear_prompt_on_exit;
  impl->disable_image_paste = config->disable_image_paste;
  impl->image_callback = config->image_paste_callback;
  impl->image_context = config->image_paste_context;
  impl->image_limit =
      config->image_paste_max_bytes ? config->image_paste_max_bytes : 33554432u;
  impl->image_source_timeout = config->image_paste_source_timeout_ms
                                   ? config->image_paste_source_timeout_ms
                                   : 10000;
  impl->image_host_timeout = config->image_paste_host_timeout_ms
                                 ? config->image_paste_host_timeout_ms
                                 : 30000;
  impl->image_total_timeout = config->image_paste_total_timeout_ms
                                  ? config->image_paste_total_timeout_ms
                                  : 120000;
  if (config->image_paste_path_template) {
    impl->image_paste_path_template = strdup(config->image_paste_path_template);
    if (!impl->image_paste_path_template) {
      sl_destroy_method(self);
      return NULL;
    }
  }
  impl->prompt_queue.enabled = config->prompt_queue;
  impl->prompt_queue.max_entries = config->prompt_queue_max_entries;
  impl->prompt_queue.preview_entries = config->prompt_queue_preview_entries;
  impl->prompt_queue.display_delay_ms = config->prompt_queue_display_delay_ms;
  impl->prompt_queue.delivery = SL_PROMPT_QUEUE_DELIVERY_AUTO;
  impl->prompt_queue.profile = SL_PROMPT_QUEUE_PROFILE_DEFAULT;
  sl_prompt_queue_profile_keys(impl->prompt_queue.profile,
                               &impl->prompt_queue.keys);
  impl->prompt_theme = config->prompt_theme;
  impl->statusline.enabled = config->statusline;
  impl->statusline.start_element = config->statusline_start_element;
  impl->statusline.spinner = config->status_spinner;
  impl->statusline.busy = config->status_busy;
  impl->statusline.idle_marker = config->status_idle_marker;
  impl->history.max_len = config->history_max_len;
  impl->history_index = -1;
  if (sl_buf_reserve(self, 1) != 0) {
    sl_destroy_method(self);
    return NULL;
  }
  impl->buf[0] = '\0';
  if (sl_backend_create(self, config) != SL_OK) {
    sl_destroy_method(self);
    return NULL;
  }
  return self;
}

sl_t *sl_create(void) {
  sl_config_t config;
  sl_config_init(&config);
  return sl_create_with_config_impl(&config);
}

sl_t *sl_create_with_config(const sl_config_t *config) {
  return sl_create_with_config_impl(config);
}

char *sl_readline(sl_t *self, const char *prompt) {
  if (!self || !self->readline)
    return NULL;
  return self->readline(self, prompt);
}

char *sl_next_prompt(sl_t *self, const char *prompt,
                     sl_prompt_source_t *source) {
  if (source)
    *source = SL_PROMPT_SOURCE_NONE;
  if (!self || !self->next_prompt)
    return NULL;
  return self->next_prompt(self, prompt, source);
}

void sl_destroy(sl_t *self) {
  if (self && self->destroy)
    self->destroy(self);
}

int sl_set_completion_providers(sl_t *self,
                                const sl_completion_provider_t *providers,
                                size_t count) {
  if (!self || !self->set_completion_providers)
    return SL_ERROR_INVALID;
  return self->set_completion_providers(self, providers, count);
}

int sl_set_completion_predicate(sl_t *self, sl_completion_predicate_t allow,
                                void *userdata) {
  if (!self || !self->set_completion_predicate)
    return SL_ERROR_INVALID;
  return self->set_completion_predicate(self, allow, userdata);
}

int sl_set_osc8_mode(sl_t *self, sl_osc8_mode_t mode) {
  if (!self || !self->set_osc8_mode)
    return SL_ERROR_INVALID;
  return self->set_osc8_mode(self, mode);
}

int sl_get_osc8_info(const sl_t *self, sl_osc8_info_t *info) {
  if (!self || !self->get_osc8_info)
    return SL_ERROR_INVALID;
  return self->get_osc8_info(self, info);
}

void sl_free_string(sl_t *self, char *ptr) {
  if (self && self->free_string)
    self->free_string(self, ptr);
  else
    free(ptr);
}

int sl_history_add(sl_t *self, const char *line) {
  if (!self || !self->history_add)
    return SL_ERROR_INVALID;
  return self->history_add(self, line);
}

int sl_history_set_max_len(sl_t *self, int max_len) {
  if (!self || !self->history_set_max_len)
    return SL_ERROR_INVALID;
  return self->history_set_max_len(self, max_len);
}

int sl_history_save(sl_t *self, const char *filename) {
  if (!self || !self->history_save)
    return SL_ERROR_INVALID;
  return self->history_save(self, filename);
}

int sl_history_load(sl_t *self, const char *filename) {
  if (!self || !self->history_load)
    return SL_ERROR_INVALID;
  return self->history_load(self, filename);
}

int sl_history_set_backend(sl_t *self, const char *key,
                           sl_history_load_callback_t load,
                           sl_history_append_callback_t append,
                           void *userdata) {
  if (!self || !self->history_set_backend)
    return SL_ERROR_INVALID;
  return self->history_set_backend(self, key, load, append, userdata);
}

int sl_history_open(sl_t *self, const char *key, const char *directory) {
  if (!self || !self->history_open)
    return SL_ERROR_INVALID;
  return self->history_open(self, key, directory);
}

int sl_history_close(sl_t *self) {
  if (!self || !self->history_close)
    return SL_ERROR_INVALID;
  return self->history_close(self);
}

int sl_history_compact(sl_t *self) {
  if (!self || !self->history_compact)
    return SL_ERROR_INVALID;
  return self->history_compact(self);
}

int sl_history_set_auto_add(sl_t *self, int enabled) {
  if (!self || !self->history_set_auto_add)
    return SL_ERROR_INVALID;
  return self->history_set_auto_add(self, enabled);
}

int sl_set_screen_width(sl_t *self, int width) {
  if (!self || !self->set_screen_width)
    return SL_ERROR_INVALID;
  return self->set_screen_width(self, width);
}

int sl_set_live_scroll_region(sl_t *self, int enabled) {
  if (!self || !self->set_live_scroll_region)
    return SL_ERROR_INVALID;
  return self->set_live_scroll_region(self, enabled);
}

int sl_set_image_paste_path_template(sl_t *self, const char *path_template) {
  if (!self || !self->set_image_paste_path_template)
    return SL_ERROR_INVALID;
  return self->set_image_paste_path_template(self, path_template);
}

int sl_set_prompt_queue_display_delay(sl_t *self, int delay_ms) {
  return self && self->set_prompt_queue_display_delay
             ? self->set_prompt_queue_display_delay(self, delay_ms)
             : SL_ERROR_INVALID;
}

int sl_set_prompt_queue(sl_t *self, int enabled, int max_entries,
                        int preview_entries) {
  if (!self || !self->set_prompt_queue)
    return SL_ERROR_INVALID;
  return self->set_prompt_queue(self, enabled, max_entries, preview_entries);
}

size_t sl_prompt_queue_count(const sl_t *self) {
  if (!self || !self->prompt_queue_count)
    return 0;
  return self->prompt_queue_count(self);
}

size_t sl_prompt_queue_capacity(const sl_t *self) {
  if (!self || !self->prompt_queue_capacity)
    return 0;
  return self->prompt_queue_capacity(self);
}

int sl_prompt_queue_peek(const sl_t *self, size_t index, char **out) {
  if (out)
    *out = NULL;
  if (!self || !self->prompt_queue_peek)
    return SL_ERROR_INVALID;
  return self->prompt_queue_peek(self, index, out);
}

int sl_prompt_queue_insert(sl_t *self, size_t index, const char *text, int held,
                           sl_prompt_id_t *out_id) {
  if (out_id)
    *out_id = 0;
  if (!self || !self->prompt_queue_insert)
    return SL_ERROR_INVALID;
  return self->prompt_queue_insert(self, index, text, held, out_id);
}

int sl_prompt_queue_append(sl_t *self, const char *text, int held,
                           sl_prompt_id_t *out_id) {
  if (out_id)
    *out_id = 0;
  if (!self || !self->prompt_queue_append)
    return SL_ERROR_INVALID;
  return self->prompt_queue_append(self, text, held, out_id);
}

int sl_inject_queued_prompt(sl_t *self, const char *text,
                            sl_prompt_id_t *out_id) {
  if (out_id)
    *out_id = 0;
  if (!self || !self->inject_queued_prompt)
    return SL_ERROR_INVALID;
  return self->inject_queued_prompt(self, text, out_id);
}

int sl_inject_steer_prompt(sl_t *self, const char *text,
                           sl_prompt_id_t *out_id) {
  if (out_id)
    *out_id = 0;
  if (!self || !self->inject_steer_prompt)
    return SL_ERROR_INVALID;
  return self->inject_steer_prompt(self, text, out_id);
}

int sl_set_auto_approval(sl_t *self, int enabled) {
  if (!self || !self->set_auto_approval)
    return SL_ERROR_INVALID;
  return self->set_auto_approval(self, enabled);
}

int sl_get_auto_approval(const sl_t *self, int *out) {
  if (!self || !self->get_auto_approval)
    return SL_ERROR_INVALID;
  return self->get_auto_approval(self, out);
}

int sl_prompt_queue_info(const sl_t *self, size_t index,
                         sl_prompt_queue_entry_info_t *out) {
  if (out)
    memset(out, 0, sizeof(*out));
  if (!self || !self->prompt_queue_info)
    return SL_ERROR_INVALID;
  return self->prompt_queue_info(self, index, out);
}

int sl_prompt_queue_draft_info(const sl_t *self,
                               sl_prompt_queue_entry_info_t *out) {
  if (out)
    memset(out, 0, sizeof(*out));
  if (!self || !self->prompt_queue_draft_info)
    return SL_ERROR_INVALID;
  return self->prompt_queue_draft_info(self, out);
}

int sl_prompt_queue_approve(sl_t *self, sl_prompt_id_t id) {
  if (!self || !self->prompt_queue_approve)
    return SL_ERROR_INVALID;
  return self->prompt_queue_approve(self, id);
}

int sl_prompt_queue_reject(sl_t *self, sl_prompt_id_t id) {
  if (!self || !self->prompt_queue_reject)
    return SL_ERROR_INVALID;
  return self->prompt_queue_reject(self, id);
}

sl_prompt_id_t sl_last_prompt_id(const sl_t *self) {
  if (!self || !self->last_prompt_id)
    return 0;
  return self->last_prompt_id(self);
}

int sl_prompt_queue_replace(sl_t *self, size_t index, const char *text) {
  if (!self || !self->prompt_queue_replace)
    return SL_ERROR_INVALID;
  return self->prompt_queue_replace(self, index, text);
}

int sl_prompt_queue_take(sl_t *self, size_t index, char **out) {
  if (out)
    *out = NULL;
  if (!self || !self->prompt_queue_take)
    return SL_ERROR_INVALID;
  return self->prompt_queue_take(self, index, out);
}

int sl_prompt_queue_get_mode(const sl_t *self, size_t index,
                             sl_prompt_queue_mode_t *out) {
  if (!self || !self->prompt_queue_get_mode)
    return SL_ERROR_INVALID;
  return self->prompt_queue_get_mode(self, index, out);
}

int sl_prompt_queue_set_mode(sl_t *self, size_t index,
                             sl_prompt_queue_mode_t mode) {
  if (!self || !self->prompt_queue_set_mode)
    return SL_ERROR_INVALID;
  return self->prompt_queue_set_mode(self, index, mode);
}

int sl_prompt_queue_clear(sl_t *self) {
  if (!self || !self->prompt_queue_clear)
    return SL_ERROR_INVALID;
  return self->prompt_queue_clear(self);
}

int sl_prompt_queue_enqueue_draft(sl_t *self) {
  if (!self || !self->prompt_queue_enqueue_draft)
    return SL_ERROR_INVALID;
  return self->prompt_queue_enqueue_draft(self);
}

int sl_set_prompt_queue_delivery(sl_t *self,
                                 sl_prompt_queue_delivery_t delivery) {
  if (!self || !self->set_prompt_queue_delivery)
    return SL_ERROR_INVALID;
  return self->set_prompt_queue_delivery(self, delivery);
}

int sl_get_prompt_queue_delivery(const sl_t *self,
                                 sl_prompt_queue_delivery_t *out) {
  if (!self || !self->get_prompt_queue_delivery)
    return SL_ERROR_INVALID;
  return self->get_prompt_queue_delivery(self, out);
}

int sl_set_prompt_queue_profile(sl_t *self, sl_prompt_queue_profile_t profile) {
  if (!self || !self->set_prompt_queue_profile)
    return SL_ERROR_INVALID;
  return self->set_prompt_queue_profile(self, profile);
}

int sl_get_prompt_queue_profile(const sl_t *self,
                                sl_prompt_queue_profile_t *out) {
  if (!self || !self->get_prompt_queue_profile)
    return SL_ERROR_INVALID;
  return self->get_prompt_queue_profile(self, out);
}

int sl_set_prompt_queue_keys(sl_t *self, const sl_prompt_queue_keys_t *keys) {
  if (!self || !self->set_prompt_queue_keys)
    return SL_ERROR_INVALID;
  return self->set_prompt_queue_keys(self, keys);
}

int sl_get_prompt_queue_keys(const sl_t *self, sl_prompt_queue_keys_t *out) {
  if (!self || !self->get_prompt_queue_keys)
    return SL_ERROR_INVALID;
  return self->get_prompt_queue_keys(self, out);
}

int sl_set_prompt_queue_policy(sl_t *self,
                               sl_prompt_queue_policy_callback_t callback,
                               void *userdata) {
  if (!self || !self->set_prompt_queue_policy)
    return SL_ERROR_INVALID;
  return self->set_prompt_queue_policy(self, callback, userdata);
}

int sl_prompt_queue_set_executable(sl_t *self, sl_prompt_id_t id,
                                   int executable) {
  if (!self || !self->prompt_queue_set_executable)
    return SL_ERROR_INVALID;
  return self->prompt_queue_set_executable(self, id, executable);
}

int sl_get_prompt_queue_stopped(const sl_t *self, int *out) {
  if (!self || !self->get_prompt_queue_stopped)
    return SL_ERROR_INVALID;
  return self->get_prompt_queue_stopped(self, out);
}

int sl_prompt_queue_stop(sl_t *self) {
  if (!self || !self->prompt_queue_stop)
    return SL_ERROR_INVALID;
  return self->prompt_queue_stop(self);
}

int sl_prompt_queue_resume(sl_t *self) {
  if (!self || !self->prompt_queue_resume)
    return SL_ERROR_INVALID;
  return self->prompt_queue_resume(self);
}

int sl_set_prompt_theme(sl_t *self, sl_prompt_theme_t theme) {
  if (!self || !self->set_prompt_theme)
    return SL_ERROR_INVALID;
  return self->set_prompt_theme(self, theme);
}

int sl_set_statusline(sl_t *self, int enabled, size_t starting_element) {
  if (!self || !self->set_statusline)
    return SL_ERROR_INVALID;
  return self->set_statusline(self, enabled, starting_element);
}

int sl_set_status_message(sl_t *self, const char *message) {
  if (!self || !self->set_status_message)
    return SL_ERROR_INVALID;
  return self->set_status_message(self, message);
}

int sl_set_status_message_prefix(sl_t *self, const char *prefix) {
  if (!self || !self->set_status_message_prefix)
    return SL_ERROR_INVALID;
  return self->set_status_message_prefix(self, prefix);
}

int sl_set_status_message_colors(sl_t *self, sl_theme_color_t prefix_color,
                                 sl_theme_color_t text_color) {
  if (!self || !self->set_status_message_colors)
    return SL_ERROR_INVALID;
  return self->set_status_message_colors(self, prefix_color, text_color);
}

int sl_set_status_elements(sl_t *self, const char *const *elements,
                           size_t count) {
  if (!self || !self->set_status_elements)
    return SL_ERROR_INVALID;
  return self->set_status_elements(self, elements, count);
}

int sl_set_status_element(sl_t *self, size_t index, const char *element) {
  if (!self || !self->set_status_element)
    return SL_ERROR_INVALID;
  return self->set_status_element(self, index, element);
}

int sl_set_status_busy(sl_t *self, int busy) {
  if (!self || !self->set_status_busy)
    return SL_ERROR_INVALID;
  return self->set_status_busy(self, busy);
}

int sl_set_status_spinner(sl_t *self, int enabled) {
  if (!self || !self->set_status_spinner)
    return SL_ERROR_INVALID;
  return self->set_status_spinner(self, enabled);
}

int sl_set_status_idle_marker(sl_t *self, char marker) {
  if (!self || !self->set_status_idle_marker)
    return SL_ERROR_INVALID;
  return self->set_status_idle_marker(self, marker);
}

int sl_set_idle_callback(sl_t *self, sl_idle_callback_t callback,
                         void *userdata) {
  if (!self || !self->set_idle_callback)
    return SL_ERROR_INVALID;
  return self->set_idle_callback(self, callback, userdata);
}

int sl_watch_add(sl_t *self, int fd, unsigned int events,
                 sl_watch_callback_t callback, void *userdata,
                 sl_watch_id_t *out_id) {
  if (out_id)
    *out_id = 0;
  if (!self || !self->watch_add)
    return SL_ERROR_INVALID;
  return self->watch_add(self, fd, events, callback, userdata, out_id);
}

int sl_watch_modify(sl_t *self, sl_watch_id_t id, unsigned int events) {
  if (!self || !self->watch_modify)
    return SL_ERROR_INVALID;
  return self->watch_modify(self, id, events);
}

int sl_watch_remove(sl_t *self, sl_watch_id_t id) {
  if (!self || !self->watch_remove)
    return SL_ERROR_INVALID;
  return self->watch_remove(self, id);
}

int sl_watch_clear(sl_t *self) {
  if (!self || !self->watch_clear)
    return SL_ERROR_INVALID;
  return self->watch_clear(self);
}

int sl_bind_key(sl_t *self, sl_key_t key, sl_key_callback_t callback,
                void *userdata) {
  if (!self || !self->bind_key)
    return SL_ERROR_INVALID;
  return self->bind_key(self, key, callback, userdata);
}

int sl_history_search_active(const sl_t *self) {
  if (!self || !self->history_search_active)
    return 0;
  return self->history_search_active(self);
}

int sl_insert(sl_t *self, const char *text) {
  if (!self || !self->insert)
    return SL_ERROR_INVALID;
  return self->insert(self, text);
}

int sl_set_buffer(sl_t *self, const char *text) {
  if (!self || !self->set_buffer)
    return SL_ERROR_INVALID;
  return self->set_buffer(self, text);
}

const char *sl_buffer(const sl_t *self) {
  if (!self || !self->buffer)
    return NULL;
  return self->buffer(self);
}

size_t sl_cursor(const sl_t *self) {
  if (!self || !self->cursor)
    return 0;
  return self->cursor(self);
}

int sl_set_cursor(sl_t *self, size_t cursor) {
  if (!self || !self->set_cursor)
    return SL_ERROR_INVALID;
  return self->set_cursor(self, cursor);
}

int sl_set_prompt_trim(sl_t *self, int enabled) {
  return self && self->set_prompt_trim ? self->set_prompt_trim(self, enabled)
                                       : SL_ERROR_INVALID;
}

int sl_get_prompt_trim(const sl_t *self) {
  return !self || !self->get_prompt_trim || self->get_prompt_trim(self);
}

char *sl_prepare_prompt(const sl_t *self, const char *text) {
  return self && self->prepare_prompt ? self->prepare_prompt(self, text)
                                      : sl_prepare_prompt_method(NULL, text);
}

int sl_submit(sl_t *self) {
  if (!self || !self->submit)
    return SL_ERROR_INVALID;
  return self->submit(self);
}

int sl_simulate_prompt(sl_t *self, const char *text,
                       const sl_prompt_simulation_options_t *options) {
  return self && self->simulate_prompt
             ? self->simulate_prompt(self, text, options)
             : SL_ERROR_INVALID;
}

int sl_cancel_prompt_simulation(sl_t *self) {
  return self && self->cancel_prompt_simulation
             ? self->cancel_prompt_simulation(self)
             : SL_ERROR_INVALID;
}

int sl_cancel(sl_t *self) {
  if (!self || !self->cancel)
    return SL_ERROR_INVALID;
  return self->cancel(self);
}

int sl_suspend(sl_t *self) {
  return self && self->suspend ? self->suspend(self) : SL_ERROR_INVALID;
}

int sl_print_above(sl_t *self, sl_stream_callback_t callback, void *userdata) {
  if (!self || !self->print_above)
    return SL_ERROR_INVALID;
  return self->print_above(self, callback, userdata);
}

int sl_output_stream_begin(sl_t *self) {
  if (!self || !self->output_stream_begin)
    return SL_ERROR_INVALID;
  return self->output_stream_begin(self);
}

int sl_output_stream_reconcile(sl_t *self) {
  if (!self || !self->output_stream_reconcile)
    return SL_ERROR_INVALID;
  return self->output_stream_reconcile(self);
}

int sl_output_stream_write(sl_t *self, const char *bytes, size_t length) {
  if (!self || !self->output_stream_write)
    return SL_ERROR_INVALID;
  return self->output_stream_write(self, bytes, length);
}

int sl_output_stream_end(sl_t *self) {
  if (!self || !self->output_stream_end)
    return SL_ERROR_INVALID;
  return self->output_stream_end(self);
}

int sl_output_stream_end_for_handoff(sl_t *self) {
  if (!self || !self->output_stream_end_for_handoff)
    return SL_ERROR_INVALID;
  return self->output_stream_end_for_handoff(self);
}

int sl_output_stream_write_quoted_prompt(sl_t *self, const char *text) {
  if (!self || !self->output_stream_write_quoted_prompt)
    return SL_ERROR_INVALID;
  return self->output_stream_write_quoted_prompt(self, text);
}

int sl_set_quoted_prompt_prefix(sl_t *self, const char *prefix) {
  if (!self || !self->set_quoted_prompt_prefix)
    return SL_ERROR_INVALID;
  return self->set_quoted_prompt_prefix(self, prefix);
}

int sl_set_quoted_prompt_style(sl_t *self, const sl_quote_style_t *style) {
  if (!self || !self->set_quoted_prompt_style)
    return SL_ERROR_INVALID;
  return self->set_quoted_prompt_style(self, style);
}

sl_readline_status_t sl_last_readline_status(const sl_t *self) {
  if (!self || !self->last_readline_status)
    return SL_READLINE_NONE;
  return self->last_readline_status(self);
}

const char *sl_last_error(const sl_t *self) {
  if (!self || !self->last_error)
    return NULL;
  return self->last_error(self);
}
