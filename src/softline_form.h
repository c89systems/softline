#ifndef SOFTLINE_FORM_INTERNAL_H
#define SOFTLINE_FORM_INTERNAL_H

#include "softline/form.h"

typedef struct sl_form_live {
  struct sl_form_live *next;
  unsigned long serial;
  sl_t *editor;
  const sl_form_request_t *request;
  const sl_form_action_t *answer;
  const sl_form_action_t *cancel;
  const sl_form_action_t *buttons[SL_FORM_ACTIONS_MAX];
  size_t button_count;
  sl_form_callback_t callback;
  sl_form_question_renderer_t render_question;
  void *context;
  char *values[SL_FORM_FIELDS_MAX];
  char *errors[SL_FORM_FIELDS_MAX];
  char *error;
  char *question_text;
  int question_width;
  size_t focus, field, option, cursor;
  size_t saved_preset; /* One-based, zero means none. */
  int answer_edited;
  int overflow, overflow_written, editor_view_first;
  int callback_active;
} sl_form_live_t;

int sl_form_id_valid(const char *id);
int sl_form_request_valid(const sl_form_request_t *request);
int sl_form_error_valid(const char *message);
const sl_form_action_t *sl_form_actions(const sl_form_request_t *request,
                                        size_t *count);
int sl_form_contains_option(const char *value, const char *id);
int sl_form_collect(const sl_form_request_t *request,
                    const sl_form_action_t *action, const char *const *values,
                    sl_form_result_t *result, size_t *invalid_field);
void sl_form_detach(sl_form_live_t *form);
int sl_form_editing(const sl_form_live_t *form);
const sl_form_action_t *sl_form_answer_action(const sl_form_request_t *request);
unsigned long sl_form_cycle_id(sl_t *editor);
int sl_form_cycle(sl_t *editor, unsigned long serial);
void sl_form_apply_pending_focus(sl_t *editor);
void sl_form_prepare_question(sl_form_live_t *form, int width);
int sl_form_key(sl_t *editor, int key, char *bytes, size_t length);

#endif
