#ifndef SOFTLINE_FORM_H
#define SOFTLINE_FORM_H

/* Host-owned requests for interactive forms in the editor and browser. */

#include "softline.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum fields per form, including optional fields. */
#define SL_FORM_FIELDS_MAX 12u
/* Maximum options per field, excluding the built-in Other choice. */
#define SL_FORM_OPTIONS_MAX 32u
/* Maximum explicit actions per form. */
#define SL_FORM_ACTIONS_MAX 9u
/* Maximum UTF-8 bytes in a field value or default. */
#define SL_FORM_VALUE_MAX 4096u
/* Maximum UTF-8 bytes in the full review message. */
#define SL_FORM_MESSAGE_MAX (128u * 1024u)

/* Field type. Result values use the corresponding UTF-8 representation. */
typedef enum sl_form_type {
  /* Plain text, including newlines. Answer questions may offer presets. */
  SL_FORM_TEXT = 0,
  /* Decimal number in JSON syntax, independent of locale. */
  SL_FORM_NUMBER,
  /* Decimal integer with optional minus sign. */
  SL_FORM_INTEGER,
  /* The literal string true or false. */
  SL_FORM_BOOLEAN,
  /* One option ID. */
  SL_FORM_SELECT,
  /* Option IDs separated by LF, without a trailing separator. */
  SL_FORM_MULTI_SELECT
} sl_form_type_t;

/* Stable ID and display label for a selectable option. */
typedef struct sl_form_option {
  /* 1–62 ASCII letters, digits, underscores or hyphens. */
  const char *id;
  /* Nonempty UTF-8 text. Answer presets allow up to SL_FORM_VALUE_MAX bytes
   * including newlines. Select labels are single lines up to 256 bytes. */
  const char *label;
} sl_form_option_t;

/* One field in the host's request. */
typedef struct sl_form_field {
  /* Unique field ID with the same syntax as an option ID. */
  const char *id;
  /* Nonempty plain UTF-8 display text up to 256 bytes. */
  const char *label;
  /* Field type. */
  sl_form_type_t type;
  /* Nonzero requires a value when collecting fields. */
  int required;
  /* Optional default in the result representation for this type. A preset
   * question starts on the first option unless initial names a label or
   * supplies a nonempty write-in answer. */
  const char *initial;
  /* Select options or suggested answers for an SL_FORM_ANSWER text field.
   * Suggested answers return the label as text and add an editable Other
   * choice at the end. In the TUI, Tab and Shift+Tab cycle answers, Enter
   * submits directly and Escape returns to chat without responding.
   * Alt+C invokes a supplied Cancel action. Alt+D reveals any Decline
   * actions. Use h/l to move, x to choose and Tab to return to the answer.
   * Use NULL for a plain text editor. */
  const sl_form_option_t *options;
  /* Number of host options, excluding Other. Zero for fields without options.
   */
  size_t option_count;
} sl_form_field_t;

/* How a choice treats the fields of the request. */
typedef enum sl_form_action_kind {
  /* Validate and return the entered values. */
  SL_FORM_COLLECT = 0,
  /* Return the explicit choice with no field values. */
  SL_FORM_DECLINE,
  /* Return an explicit cancellation choice with no values. Alt+C invokes
   * this action while the form has focus in the terminal or WebUI. */
  SL_FORM_CANCEL,
  /* Collect one text answer. Enter sends the highlighted label or typed text.
   */
  SL_FORM_ANSWER
} sl_form_action_kind_t;

/* Host-selected action for one request. */
typedef struct sl_form_action {
  /* Unique action ID with the same syntax as an option ID. */
  const char *id;
  /* Nonempty plain UTF-8 display text up to 256 bytes. */
  const char *label;
  /* Whether to collect values or dismiss the request. */
  sl_form_action_kind_t kind;
} sl_form_action_t;

/* Read-only request descriptor shared by the terminal and WebUI. */
typedef struct sl_form_request {
  /* Fresh ID for this pending request, with the same syntax as an option ID.
   */
  const char *id;
  /* Requesting server or host name, up to 256 UTF-8 bytes. */
  const char *source;
  /* UTF-8 review message with optional tabs and newlines. Answer requests
   * can use Markdown. The browser renders it, and the terminal accepts a
   * question renderer through sl_form_open(). */
  const char *message;
  /* Optional fields. A confirmation uses zero fields. */
  const sl_form_field_t *fields;
  /* Number of fields. */
  size_t field_count;
  /* Optional actions. An answer action requires exactly one text field
   * and is the only collecting action on that request. */
  const sl_form_action_t *actions;
  /* Zero selects accept/decline/cancel, labelled Approve (Submit with fields),
   * Decline and Cancel. */
  size_t action_count;
} sl_form_request_t;

/* One supplied value, keyed by field ID. */
typedef struct sl_form_value {
  /* Field ID from the request. */
  const char *field;
  /* Nonempty value in the field's documented representation. */
  const char *text;
} sl_form_value_t;

/* Borrowed result for the exact request the operator saw. */
typedef struct sl_form_result {
  /* Request ID. */
  const char *id;
  /* Selected action ID. */
  const char *action;
  /* Supplied values in request order. Unset fields are omitted. */
  sl_form_value_t values[SL_FORM_FIELDS_MAX];
  /* Number of supplied values. */
  size_t count;
} sl_form_result_t;

/* Native form handle. A form may outlive the editor that displayed it. */
typedef struct sl_form sl_form_t;

/* Local state of a conversational answer, without the answer text. */
typedef enum sl_form_draft_state {
  /* The request is missing, retired, lacks an answer, or awaits a WebUI
   * response acknowledgment. */
  SL_FORM_DRAFT_UNAVAILABLE = 0,
  /* A pending question with no operator-entered or saved answer. */
  SL_FORM_DRAFT_UNTOUCHED,
  /* A pending question with an unsubmitted write-in or saved preset. */
  SL_FORM_DRAFT_PRESENT
} sl_form_draft_state_t;

/* Run on the editor owner thread with a borrowed result. SL_OK dismisses
 * the form. An error keeps the entered values and lets the user retry. The
 * host may call set_error during the callback. Do not call close, destroy
 * the editor, or start another read from this callback. */
typedef int (*sl_form_callback_t)(void *context,
                                  const sl_form_result_t *result);

/* Accept a chunk of UTF-8 question display text. A nonzero result stops the
 * renderer. The chunk is borrowed only for this call. */
typedef int (*sl_form_question_sink_t)(void *context, const char *bytes,
                                       size_t length);

/* Render Markdown for a dialog with the given content width. Emit UTF-8
 * text with LF and tabs through the supplied sink. Softline retains the
 * result for redraws, applies the prompt theme, and rerenders on width
 * changes. The sink and its context are valid only during the callback.
 * The owner-thread and lifetime rules for sl_form_callback_t also apply.
 * Return SL_OK after emitting up to four times SL_FORM_MESSAGE_MAX bytes.
 * Softline displays the literal source when rendering is unavailable or
 * fails. */
typedef int (*sl_form_question_renderer_t)(void *context, const char *markdown,
                                           int width,
                                           sl_form_question_sink_t write,
                                           void *sink_context);

/* Public native form receiver. */
struct sl_form {
  /* Retire the form and release its resources. */
  void (*close)(sl_form_t *self);
  /* Set a field-specific error, or a form error when field is NULL. */
  int (*set_error)(sl_form_t *self, const char *field, const char *message);
  /* Private implementation state. */
  void *impl;
  /* Focus this pending form on the next redraw. See sl_form_focus(). */
  int (*focus)(sl_form_t *self);
  /* Inspect the local answer without changing it. See sl_form_draft_state(). */
  int (*draft_state)(sl_form_t *self, sl_form_draft_state_t *out);
};

/* Queue a pending review in the TTY editor, including from a watch callback.
 * The chat keeps its draft, cursor and ordinary dispatch. The operator uses
 * Alt-A to browse requests and Escape to return to chat. Alt+C sends the
 * Cancel action when available, including on default forms. The request
 * persists across editor reads until answered, closed, or the editor is
 * destroyed. The host owns the returned handle and keeps the request and
 * callback context valid until close. A pending request with the same ID
 * returns SL_ERROR_CONFLICT. */
int sl_form_open(sl_t *editor, const sl_form_request_t *request,
                 sl_form_callback_t callback,
                 sl_form_question_renderer_t render_question, void *context,
                 sl_form_t **out);

/* Focus this pending TTY form on redraw after processing buffered keys,
 * deferred backend input and any unfinished paste in the current view,
 * including across suspension and resume.
 * Focusing a form leaves any open transcript. Call on
 * the editor owner thread, including from a watch callback. The first visit
 * selects the first field or action. Later visits preserve the form's edits,
 * cursor, and selection. Escape returns to the preserved chat draft and
 * cursor. Only operator input can respond.
 * Returns SL_OK or SL_ERROR_INVALID for NULL. Returns SL_ERROR_NOT_READY
 * if the form has completed, its editor has been destroyed, or switching
 * would interrupt a form callback. */
int sl_form_focus(sl_form_t *self);

/* Read this handle's current answer state on the editor owner thread.
 * Defaults and navigation do not count as drafts. On a highlighted preset,
 * x saves it without submitting and x again clears that saved choice. A
 * write-in counts once edited and stays a draft until cleared or retired.
 * The query changes neither form input nor the chat draft. Returns SL_OK
 * and writes SL_FORM_DRAFT_UNAVAILABLE after completion or editor destruction
 * and for forms without an answer action. A NULL argument returns
 * SL_ERROR_INVALID. */
int sl_form_draft_state(sl_form_t *self, sl_form_draft_state_t *out);

/* Dismiss a native form without an operator decision and free the handle.
 * Withdrawing the visible form discards its buffered input, including
 * the remainder of an unfinished bracketed paste. Closing the destination
 * of an in-flight Alt-A discards that shortcut and its buffered input.
 * Call on the editor owner thread. NULL and calls inside the form's callback
 * are ignored. A completed form still needs to be closed by the host. */
void sl_form_close(sl_form_t *self);

/* Set a field-specific error or, with NULL field, a form-wide error. Pass
 * NULL or an empty message to clear it. Text is copied, up to 1024 bytes.
 * On questions with presets, a field error preserves the selected answer
 * and write-in caret. Changing the answer or editing the write-in clears
 * both the field and form-wide errors. */
int sl_form_set_error(sl_form_t *self, const char *field, const char *message);

/* Format one conversational prompt with every question line quoted using
 * Markdown, a blank line, and the answer. Both inputs must be nonempty UTF-8
 * text. This does not edit a draft or submit anything. Free *out with
 * sl_free_string(NULL, *out). */
int sl_format_answer_prompt(const char *question, const char *answer,
                            char **out);

#ifdef __cplusplus
}
#endif

#endif
