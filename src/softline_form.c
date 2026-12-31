#include <softline/transcript.h>

#include "softline_internal.h"

static int sl_form_choose(sl_form_live_t *form, const sl_form_action_t *action);

static int sl_form_text_field(const sl_form_field_t *field) {
  return field->type == SL_FORM_TEXT || field->type == SL_FORM_NUMBER ||
         field->type == SL_FORM_INTEGER;
}

int sl_form_editing(const sl_form_live_t *form) {
  return form && form->focus && form->focus <= form->request->field_count &&
         sl_form_text_field(&form->request->fields[form->field]) &&
         form->option == form->request->fields[form->field].option_count;
}

static void sl_form_select_focus(sl_form_live_t *form, size_t focus) {
  form->focus = focus;
  if (focus && focus <= form->request->field_count) {
    form->field = focus - 1;
    /* A preset question has one persistent write-in editor. Refocusing
     * after a field error must preserve its caret, viewport and choice. */
    if (form->request->fields[form->field].type == SL_FORM_TEXT &&
        form->request->fields[form->field].option_count)
      return;
    form->cursor = strlen(form->values[form->field]);
    form->option = 0;
    form->editor_view_first = 0;
  }
}

typedef struct {
  char *bytes;
  size_t used, capacity;
  int failed;
} question_text_t;

static int write_question(void *context, const char *bytes, size_t length) {
  question_text_t *text = context;
  size_t needed, capacity;
  char *next;
  if (!length)
    return 0;
  if (text->failed || !bytes ||
      length > 4u * SL_FORM_MESSAGE_MAX - text->used ||
      memchr(bytes, '\0', length)) {
    text->failed = 1;
    return -1;
  }
  needed = text->used + length + 1;
  if (needed > text->capacity) {
    capacity = text->capacity ? text->capacity * 2 : 256;
    if (capacity < needed)
      capacity = needed;
    next = realloc(text->bytes, capacity);
    if (!next) {
      text->failed = 1;
      return -1;
    }
    text->bytes = next;
    text->capacity = capacity;
  }
  memcpy(text->bytes + text->used, bytes, length);
  text->used += length;
  text->bytes[text->used] = '\0';
  return 0;
}

static void sl_form_set_active(sl_impl_t *impl, sl_form_live_t *form) {
  impl->form = form;
  impl->control_x_pending = 0;
  impl->form_preview_deadline = 0;
  if (form && !form->focus)
    sl_form_select_focus(form, 1);
}

static sl_form_live_t *cycle_target(sl_t *editor) {
  sl_impl_t *impl = editor->impl;
  return impl->form && impl->form->next ? impl->form->next : impl->forms;
}

unsigned long sl_form_cycle_id(sl_t *editor) {
  sl_form_live_t *target = cycle_target(editor);
  return target ? target->serial : 0;
}

int sl_form_cycle(sl_t *editor, unsigned long serial) {
  sl_impl_t *impl = editor->impl;
  sl_form_live_t *form = NULL;
  /* A watch can extend the list while Alt-A is wrapping to its head.
   * Resolve the original destination, even if it is no longer next. */
  if (serial) {
    for (form = impl->forms; form && form->serial != serial; form = form->next)
      ;
    if (!form)
      return 0;
  }
  sl_form_set_active(impl, form);
  return 1;
}

void sl_form_apply_pending_focus(sl_t *editor) {
  sl_impl_t *impl = editor->impl;
  sl_form_live_t *form = impl->form_focus_pending;
  impl->form_focus_pending = NULL;
  if (!form || impl->form == form)
    return;
  impl->prompt_queue.approval_focused = 0;
  impl->prompt_queue.approval_review = 0;
  sl_form_set_active(impl, form);
}

int sl_form_focus(sl_form_t *self) {
  sl_form_live_t *form = self ? self->impl : NULL;
  sl_impl_t *impl;
  if (!form)
    return SL_ERROR_INVALID;
  if (!form->editor)
    return SL_ERROR_NOT_READY;
  impl = form->editor->impl;
  if (impl->form != form && impl->form && impl->form->callback_active)
    return SL_ERROR_NOT_READY;
  /* A live stream can preserve typeahead between reads. Switch views only
   * after the input loop has drained the previous view. */
  impl->form_focus_pending = form;
  if (impl->form == form && !sl_transcript_visible(form->editor))
    sl_form_apply_pending_focus(form->editor);
  return SL_OK;
}

int sl_form_draft_state(sl_form_t *self, sl_form_draft_state_t *out) {
  const sl_form_live_t *form = self ? self->impl : NULL;
  if (!form || !out)
    return SL_ERROR_INVALID;
  *out = SL_FORM_DRAFT_UNAVAILABLE;
  if (form->editor && form->answer)
    *out = form->saved_preset || (form->answer_edited && *form->values[0])
               ? SL_FORM_DRAFT_PRESENT
               : SL_FORM_DRAFT_UNTOUCHED;
  return SL_OK;
}

void sl_form_prepare_question(sl_form_live_t *form, int width) {
  question_text_t text = {0};
  int status;
  if (form->callback_active || !form->render_question ||
      !sl_form_answer_action(form->request) || width == form->question_width)
    return;
  form->callback_active = 1;
  status = form->render_question(form->context, form->request->message, width,
                                 write_question, &text);
  form->callback_active = 0;
  free(form->question_text);
  form->question_text = NULL;
  form->question_width = width;
  if (status == SL_OK && !text.failed && text.used &&
      sl_quoted_prompt_text_valid(text.bytes))
    form->question_text = text.bytes;
  else
    free(text.bytes);
}

static void sl_form_field_changed(sl_form_live_t *form, size_t field) {
  const sl_form_field_t *spec = &form->request->fields[field];
  free(form->errors[field]);
  form->errors[field] = NULL;
  if (spec->type == SL_FORM_TEXT && spec->option_count) {
    free(form->error);
    form->error = NULL;
  }
}

static int sl_form_replace(sl_form_live_t *form, size_t field, size_t start,
                           size_t end, const char *text, size_t length) {
  const char *old = form->values[field];
  size_t old_length = strlen(old);
  size_t new_length = old_length - (end - start) + length;
  char *value;
  if (new_length > SL_FORM_VALUE_MAX)
    return SL_OK;
  value = malloc(new_length + 1);
  if (!value)
    return SL_ERROR_NOMEM;
  memcpy(value, old, start);
  memcpy(value + start, text, length);
  memcpy(value + start + length, old + end, old_length - end + 1);
  form->cursor =
      sl_utf8_clamp_cluster_boundary(value, new_length, start + length);
  if (form->cursor < start + length)
    form->cursor += sl_utf8_next_cluster_len(value, new_length, form->cursor);
  if (form->answer && strcmp(old, value))
    form->answer_edited = 1;
  free(form->values[field]);
  form->values[field] = value;
  if (start != end || length)
    sl_form_field_changed(form, field);
  return SL_OK;
}

static int sl_form_select_key(sl_form_live_t *form, size_t index, int key) {
  static const char *const booleans[] = {"", "true", "false"};
  const sl_form_field_t *field = &form->request->fields[index];
  size_t count = field->type == SL_FORM_BOOLEAN ? 3 : field->option_count + 1;
  size_t length = strlen(form->values[index]);
  const char *choice = "";
  if (key == 'h' || key == 'l' || key == SL_KEY_LEFT || key == SL_KEY_RIGHT ||
      key == SL_KEY_UP || key == SL_KEY_DOWN) {
    size_t step =
        key == 'h' || key == SL_KEY_LEFT || key == SL_KEY_UP ? count - 1 : 1;
    form->option = (form->option + step) % count;
    return SL_OK;
  }
  if (key != ' ')
    return SL_OK;
  if (field->type == SL_FORM_BOOLEAN)
    choice = booleans[form->option];
  else if (form->option && field->type == SL_FORM_MULTI_SELECT) {
    char selected[SL_FORM_OPTIONS_MAX * 63u];
    size_t used = 0, i;
    for (i = 0; i < field->option_count; ++i) {
      const char *id = field->options[i].id;
      int on = sl_form_contains_option(form->values[index], id);
      if (on == (i + 1 == form->option))
        continue;
      if (used)
        selected[used++] = '\n';
      memcpy(selected + used, id, strlen(id));
      used += strlen(id);
    }
    return sl_form_replace(form, index, 0, length, selected, used);
  } else if (form->option)
    choice = field->options[form->option - 1].id;
  return sl_form_replace(form, index, 0, length, choice, strlen(choice));
}

static int sl_form_edit_key(sl_form_live_t *form, int key, char *bytes,
                            size_t length, int paste) {
  size_t field = form->focus - 1;
  const char *text = form->values[field];
  size_t end = strlen(text), cursor = form->cursor;
  if (paste && !length)
    return SL_OK;
  if (!paste) {
    switch (key) {
    case SL_KEY_HOME:
    case SL_KEY_CTRL_A:
      form->cursor = 0;
      return SL_OK;
    case SL_KEY_END:
    case SL_KEY_CTRL_E:
      form->cursor = end;
      return SL_OK;
    case SL_KEY_LEFT:
    case SL_KEY_CTRL_B:
      form->cursor -= sl_utf8_prev_cluster_len(text, cursor);
      return SL_OK;
    case SL_KEY_RIGHT:
    case SL_KEY_CTRL_F:
      form->cursor += sl_utf8_next_cluster_len(text, end, cursor);
      return SL_OK;
    case SL_KEY_BACKSPACE:
    case 8:
      return sl_form_replace(form, field,
                             cursor - sl_utf8_prev_cluster_len(text, cursor),
                             cursor, "", 0);
    case SL_KEY_DELETE:
      return sl_form_replace(
          form, field, cursor,
          cursor + sl_utf8_next_cluster_len(text, end, cursor), "", 0);
    case SL_KEY_CTRL_U:
      return sl_form_replace(form, field, 0, end, "", 0);
    case SL_KEY_CTRL_J:
      bytes[0] = '\n';
      length = 1;
      break;
    default:
      if (key >= 32 && key < 127) {
        bytes[0] = (char)key;
        length = 1;
      }
    }
  }
  bytes[length] = '\0';
  if (!length || !sl_quoted_prompt_text_valid(bytes) ||
      (form->request->fields[field].type != SL_FORM_TEXT &&
       strpbrk(bytes, "\n\t")))
    return SL_OK;
  return sl_form_replace(form, field, cursor, cursor, bytes, length);
}

int sl_form_key(sl_t *self, int key, char *bytes, size_t length) {
  sl_impl_t *impl = self->impl;
  sl_form_live_t *form = impl->form;
  size_t count = form->button_count, fields = form->request->field_count;
  if (impl->form_paste) {
    if (key == SL_KEY_PASTE_END)
      impl->form_paste = SL_FORM_PASTE_NONE;
    else if (sl_form_editing(form))
      return sl_form_edit_key(form, key, bytes, length, 1);
    return SL_OK;
  }
  if (form->cancel &&
      (key == SL_KEY_ALT_BASE + 'c' || key == SL_KEY_ALT_BASE + 'C'))
    return sl_form_choose(form, form->cancel);
  /* A choice question keeps the write-in draft in values[0]. The
   * highlighted preset supplies its label only at submission time. */
  if (fields && form->request->fields[0].type == SL_FORM_TEXT &&
      form->request->fields[0].option_count) {
    size_t last = form->request->fields[0].option_count;
    int preset = form->focus == 1 && form->option < last;
    int previous = key == SL_KEY_BACKTAB || key == SL_KEY_UP ||
                   key == SL_KEY_CTRL_P ||
                   (preset && (key == SL_KEY_LEFT || key == 'h' || key == 'p'));
    int next = key == SL_KEY_TAB || key == SL_KEY_DOWN ||
               key == SL_KEY_CTRL_N ||
               (preset && (key == SL_KEY_RIGHT || key == 'l' || key == 'n'));
    if (preset && key == 'x') {
      size_t selected = form->option + 1;
      form->saved_preset = form->saved_preset == selected ? 0 : selected;
      return SL_OK;
    }
    /* Only host-supplied declines need buttons. Moving between those
     * buttons and the answers must not reset the write-in caret. */
    if (count && (key == SL_KEY_ALT_D || key == SL_KEY_ALT_BASE + 'D')) {
      form->focus = form->focus == 1 ? 2 : 1;
      return SL_OK;
    }
    if (previous || next) {
      if (form->focus > fields) {
        form->focus = 1;
        return SL_OK;
      }
      form->option = (form->option + (previous ? last : 1)) % (last + 1);
      sl_form_field_changed(form, 0);
      return SL_OK;
    }
  }
  switch (key) {
  case SL_KEY_ESCAPE:
    sl_form_set_active(impl, NULL);
    break;
  case SL_KEY_PASTE_BEGIN:
    impl->form_paste = SL_FORM_PASTE_EDIT;
    break;
  case SL_KEY_ENTER:
  case SL_KEY_TAB:
  case SL_KEY_BACKTAB: {
    size_t positions = fields + count;
    size_t offset = key == SL_KEY_BACKTAB ? positions - 1 : 1;
    if (key == SL_KEY_ENTER) {
      const sl_form_action_t *answer;
      if (!form->focus || form->focus > fields)
        break;
      answer = sl_form_answer_action(form->request);
      if (answer) {
        if (!form->overflow || form->overflow_written)
          return sl_form_choose(form, answer);
        break;
      }
      if (!sl_form_editing(form))
        break;
    }
    sl_form_select_focus(form, 1 + (form->focus - 1 + offset) % positions);
    break;
  }
  default:
    if (sl_form_editing(form))
      return sl_form_edit_key(form, key, bytes, length, 0);
    if (form->focus && form->focus <= fields &&
        form->request->fields[form->field].type == SL_FORM_TEXT)
      return SL_OK;
    if (form->focus && form->focus <= fields)
      return sl_form_select_key(form, form->focus - 1, key);
    if (form->focus > fields) {
      size_t index = form->focus - fields - 1;
      if (key == 'h' || key == 'l' || key == SL_KEY_LEFT ||
          key == SL_KEY_RIGHT) {
        size_t step = key == 'h' || key == SL_KEY_LEFT ? count - 1 : 1;
        form->focus = fields + 1 + (index + step) % count;
      } else if (key == 'x' && (!form->overflow || form->overflow_written))
        return sl_form_choose(form, form->buttons[index]);
    }
  }
  return SL_OK;
}

static int display_text(const char *text, size_t max) {
  return text && *text && strlen(text) <= max && !strpbrk(text, "\n\t") &&
         sl_quoted_prompt_text_valid(text);
}

int sl_form_id_valid(const char *id) {
  return id && *id && strlen(id) <= 62 &&
         id[strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                       "0123456789_-")] == '\0';
}

static int digit(char c) { return c >= '0' && c <= '9'; }

static int decimal(const char *value, int integer) {
  if (*value == '-')
    ++value;
  if (!digit(*value))
    return 0;
  if (*value++ != '0')
    while (digit(*value))
      ++value;
  if (!integer && *value == '.') {
    if (!digit(*++value))
      return 0;
    while (digit(*value))
      ++value;
  }
  if (!integer && (*value == 'e' || *value == 'E')) {
    ++value;
    if (*value == '-' || *value == '+')
      ++value;
    if (!digit(*value))
      return 0;
    while (digit(*value))
      ++value;
  }
  return *value == '\0';
}

int sl_form_contains_option(const char *value, const char *id) {
  size_t length = strlen(id);
  while (*value) {
    size_t span = strcspn(value, "\n");
    if (span == length && !memcmp(value, id, length))
      return 1;
    if (!value[span])
      break;
    value += span + 1;
  }
  return 0;
}

static int selected_options_valid(const sl_form_field_t *field,
                                  const char *value) {
  unsigned char seen[SL_FORM_OPTIONS_MAX] = {0};
  while (*value) {
    size_t span = strcspn(value, "\n");
    size_t i;
    for (i = 0; i < field->option_count; ++i)
      if (strlen(field->options[i].id) == span &&
          !memcmp(field->options[i].id, value, span))
        break;
    if (i == field->option_count || seen[i])
      return 0;
    seen[i] = 1;
    if (!value[span])
      return 1;
    if (field->type != SL_FORM_MULTI_SELECT || !value[span + 1])
      return 0;
    value += span + 1;
  }
  return 1;
}

static const char *sl_form_value_error(const sl_form_field_t *field,
                                       const char *value) {
  if (!value || !*value)
    return field->required ? "A value is required." : NULL;
  if (strlen(value) > SL_FORM_VALUE_MAX || !sl_quoted_prompt_text_valid(value))
    return "The value is too long or contains unsupported text.";
  switch (field->type) {
  case SL_FORM_TEXT:
    return NULL;
  case SL_FORM_INTEGER:
  case SL_FORM_NUMBER:
    return decimal(value, field->type == SL_FORM_INTEGER) ? NULL
           : field->type == SL_FORM_INTEGER ? "Enter a whole number."
                                            : "Enter a number.";
  case SL_FORM_BOOLEAN:
    return !strcmp(value, "true") || !strcmp(value, "false")
               ? NULL
               : "Choose True or False.";
  case SL_FORM_SELECT:
  case SL_FORM_MULTI_SELECT:
    return selected_options_valid(field, value) ? NULL
                                                : "Choose listed options.";
  }
  return "Unsupported field type.";
}

const sl_form_action_t *sl_form_actions(const sl_form_request_t *request,
                                        size_t *count) {
  static const sl_form_action_t approval[] = {
      {"accept", "Approve", SL_FORM_COLLECT},
      {"decline", "Decline", SL_FORM_DECLINE},
      {"cancel", "Cancel", SL_FORM_CANCEL}};
  static const sl_form_action_t form[] = {
      {"accept", "Submit", SL_FORM_COLLECT},
      {"decline", "Decline", SL_FORM_DECLINE},
      {"cancel", "Cancel", SL_FORM_CANCEL}};
  if (request->action_count) {
    *count = request->action_count;
    return request->actions;
  }
  *count = sizeof(form) / sizeof(*form);
  return request->field_count ? form : approval;
}

const sl_form_action_t *
sl_form_answer_action(const sl_form_request_t *request) {
  size_t i;
  for (i = 0; i < request->action_count; ++i)
    if (request->actions[i].kind == SL_FORM_ANSWER)
      return &request->actions[i];
  return NULL;
}

static int field_valid(const sl_form_field_t *field, int answer) {
  size_t i, j;
  int select =
      field->type == SL_FORM_SELECT || field->type == SL_FORM_MULTI_SELECT;
  if (!sl_form_id_valid(field->id) || !display_text(field->label, 256) ||
      field->type < SL_FORM_TEXT || field->type > SL_FORM_MULTI_SELECT ||
      (select && (!field->options || !field->option_count)) ||
      (!select && field->option_count &&
       (!answer || field->type != SL_FORM_TEXT || !field->options)) ||
      field->option_count > SL_FORM_OPTIONS_MAX)
    return 0;
  for (i = 0; i < field->option_count; ++i) {
    const char *label = field->options[i].label;
    if (!sl_form_id_valid(field->options[i].id) ||
        (answer && field->type == SL_FORM_TEXT
             ? !label || !*label || sl_form_value_error(field, label)
             : !display_text(label, 256)))
      return 0;
    for (j = 0; j < i; ++j)
      if (!strcmp(field->options[i].id, field->options[j].id))
        return 0;
  }
  return !field->initial || !*field->initial ||
         !sl_form_value_error(field, field->initial);
}

int sl_form_request_valid(const sl_form_request_t *request) {
  const sl_form_action_t *actions;
  size_t i, j, count;
  int cancel = 0, collect = 0, answer = 0;
  if (!request || !sl_form_id_valid(request->id) ||
      !display_text(request->source, 256) || !request->message ||
      strlen(request->message) > SL_FORM_MESSAGE_MAX ||
      !sl_quoted_prompt_text_valid(request->message) ||
      request->field_count > SL_FORM_FIELDS_MAX ||
      (request->field_count && !request->fields) ||
      request->action_count > SL_FORM_ACTIONS_MAX ||
      (request->action_count && !request->actions))
    return 0;
  for (i = 0; i < request->field_count; ++i) {
    if (!field_valid(&request->fields[i],
                     sl_form_answer_action(request) != NULL))
      return 0;
    for (j = 0; j < i; ++j)
      if (!strcmp(request->fields[i].id, request->fields[j].id))
        return 0;
  }
  actions = sl_form_actions(request, &count);
  for (i = 0; i < count; ++i) {
    if (!sl_form_id_valid(actions[i].id) ||
        !display_text(actions[i].label, 256) ||
        actions[i].kind < SL_FORM_COLLECT || actions[i].kind > SL_FORM_ANSWER)
      return 0;
    if (actions[i].kind == SL_FORM_CANCEL && ++cancel > 1)
      return 0;
    collect += actions[i].kind == SL_FORM_COLLECT;
    answer += actions[i].kind == SL_FORM_ANSWER;
    for (j = 0; j < i; ++j)
      if (!strcmp(actions[i].id, actions[j].id))
        return 0;
  }
  return !answer || (answer == 1 && !collect && request->field_count == 1 &&
                     request->fields[0].type == SL_FORM_TEXT);
}

int sl_form_collect(const sl_form_request_t *request,
                    const sl_form_action_t *action, const char *const *values,
                    sl_form_result_t *result, size_t *invalid_field) {
  size_t i;
  result->id = request->id;
  result->action = action->id;
  result->count = 0;
  if (action->kind != SL_FORM_COLLECT && action->kind != SL_FORM_ANSWER)
    return SL_OK;
  for (i = 0; i < request->field_count; ++i) {
    const sl_form_field_t *field = &request->fields[i];
    if (sl_form_value_error(field, values[i])) {
      *invalid_field = i;
      return SL_ERROR_INVALID;
    }
    if (values[i] && *values[i]) {
      result->values[result->count].field = field->id;
      result->values[result->count++].text = values[i];
    }
  }
  return SL_OK;
}

void sl_form_detach(sl_form_live_t *form) {
  if (form && form->editor) {
    sl_impl_t *editor = form->editor->impl;
    sl_form_live_t **slot = &editor->forms;
    while (*slot != form)
      slot = &(*slot)->next;
    *slot = form->next;
    if (editor->form == form)
      sl_form_set_active(editor, NULL);
    if (editor->form_focus_pending == form)
      editor->form_focus_pending = NULL;
    form->next = NULL;
    form->editor = NULL;
  }
}

static void close_form(sl_form_t *self) {
  sl_form_live_t *form = self->impl;
  size_t i;
  if (form->callback_active)
    return;
  /* Only host withdrawal invalidates typeahead. Normal completion detaches
   * directly, so the operator can keep typing after answering a form. */
  if (form->editor) {
    sl_impl_t *impl = form->editor->impl;
    if (impl->form == form && !sl_transcript_visible(form->editor)) {
      impl->draining_dialog = 1;
      if (impl->form_paste)
        impl->form_paste = SL_FORM_PASTE_DISCARD;
    }
  }
  sl_form_detach(form);
  for (i = 0; i < SL_FORM_FIELDS_MAX; ++i) {
    free(form->values[i]);
    free(form->errors[i]);
  }
  free(form->error);
  free(form->question_text);
  free(form);
  free(self);
}

int sl_form_error_valid(const char *message) {
  return !message ||
         (strlen(message) <= 1024 && sl_quoted_prompt_text_valid(message));
}

static int set_form_error(sl_form_live_t *form, const char *field,
                          const char *message) {
  char **slot = &form->error;
  char *copy = NULL;
  size_t index = 0;
  if (!form->editor || !sl_form_error_valid(message))
    return SL_ERROR_INVALID;
  if (field) {
    while (index < form->request->field_count &&
           strcmp(field, form->request->fields[index].id))
      ++index;
    if (index == form->request->field_count)
      return SL_ERROR_INVALID;
    slot = &form->errors[index];
  }
  if (message && *message && !(copy = strdup(message)))
    return SL_ERROR_NOMEM;
  free(*slot);
  *slot = copy;
  if (copy && field) {
    sl_form_select_focus(form, index + 1);
  }
  return SL_OK;
}

static int set_error(sl_form_t *self, const char *field, const char *message) {
  return set_form_error(self->impl, field, message);
}

static int sl_form_choose(sl_form_live_t *form,
                          const sl_form_action_t *action) {
  const char *values[SL_FORM_FIELDS_MAX];
  sl_form_result_t result;
  size_t i;
  int rc;
  for (i = 0; i < form->request->field_count; ++i)
    values[i] = form->values[i];
  if (action->kind == SL_FORM_ANSWER &&
      form->option < form->request->fields[0].option_count)
    values[0] = form->request->fields[0].options[form->option].label;
  rc = sl_form_collect(form->request, action, values, &result, &i);
  if (rc != SL_OK) {
    const sl_form_field_t *field = &form->request->fields[i];
    return set_form_error(form, field->id,
                          sl_form_value_error(field, values[i]));
  }
  free(form->error);
  form->error = NULL;
  form->callback_active = 1;
  rc = form->callback(form->context, &result);
  form->callback_active = 0;
  if (rc == SL_OK)
    sl_form_detach(form);
  else if (!form->error &&
           !(form->focus && form->focus <= form->request->field_count &&
             form->errors[form->focus - 1])) {
    form->error = strdup("The host did not accept this response.");
    if (!form->error)
      return SL_ERROR_NOMEM;
  }
  return SL_OK;
}

int sl_form_open(sl_t *editor, const sl_form_request_t *request,
                 sl_form_callback_t callback,
                 sl_form_question_renderer_t render_question, void *context,
                 sl_form_t **out) {
  sl_impl_t *impl = editor ? editor->impl : NULL;
  sl_form_t *self;
  sl_form_live_t *form, **slot;
  const sl_form_action_t *actions;
  size_t i, count;
  int presets;
  if (out)
    *out = NULL;
  if (!out || !impl || !callback || !sl_form_request_valid(request))
    return SL_ERROR_INVALID;
  if (!isatty(impl->input_fd) || !isatty(impl->output_fd))
    return SL_ERROR_UNSUPPORTED;
  for (slot = &impl->forms; *slot; slot = &(*slot)->next)
    if (!strcmp(request->id, (*slot)->request->id))
      return SL_ERROR_CONFLICT;
  self = calloc(1, sizeof(*self));
  form = calloc(1, sizeof(*form));
  if (!self || !form) {
    free(self);
    free(form);
    return SL_ERROR_NOMEM;
  }
  self->impl = form;
  self->close = close_form;
  self->set_error = set_error;
  self->focus = sl_form_focus;
  self->draft_state = sl_form_draft_state;
  form->request = request;
  form->answer = sl_form_answer_action(request);
  form->callback = callback;
  form->render_question = render_question;
  form->context = context;
  /* Key routing and rendering share one list of reachable buttons.
   * Preset questions use Enter for Answer and Alt+C for Cancel. */
  presets = form->answer && request->fields[0].option_count;
  actions = sl_form_actions(request, &count);
  for (i = 0; i < count; ++i) {
    if (actions[i].kind == SL_FORM_CANCEL)
      form->cancel = actions + i;
    if (!presets || actions[i].kind == SL_FORM_DECLINE)
      form->buttons[form->button_count++] = actions + i;
  }
  for (i = 0; i < request->field_count; ++i) {
    const char *initial = request->fields[i].initial;
    const sl_form_field_t *field = &request->fields[i];
    if (field->type == SL_FORM_TEXT && field->option_count && initial &&
        *initial) {
      while (form->option < field->option_count &&
             strcmp(initial, field->options[form->option].label))
        ++form->option;
      if (form->option < field->option_count)
        initial = NULL;
    }
    form->values[i] = strdup(initial ? initial : "");
    if (!form->values[i]) {
      close_form(self);
      return SL_ERROR_NOMEM;
    }
  }
  if (presets)
    form->cursor = strlen(form->values[0]);
  form->editor = editor;
  /* A watch may close and reopen a request with the same public ID. */
  if (!++impl->form_serial)
    ++impl->form_serial;
  form->serial = impl->form_serial;
  *slot = form;
  *out = self;
  return SL_OK;
}

void sl_form_close(sl_form_t *self) {
  if (self && self->close)
    self->close(self);
}

int sl_form_set_error(sl_form_t *self, const char *field, const char *message) {
  return self && self->set_error ? self->set_error(self, field, message)
                                 : SL_ERROR_INVALID;
}

int sl_format_answer_prompt(const char *question, const char *answer,
                            char **out) {
  const char *line, *end;
  char *text, *at;
  size_t length, answer_length;
  if (!out)
    return SL_ERROR_INVALID;
  *out = NULL;
  if (!question || !*question || !answer || !*answer)
    return SL_ERROR_INVALID;
  length = strlen(question);
  answer_length = strlen(answer);
  if (length > SL_FORM_MESSAGE_MAX || answer_length > SL_FORM_MESSAGE_MAX)
    return SL_ERROR_FULL;
  if (!sl_quoted_prompt_text_valid(question) ||
      !sl_quoted_prompt_text_valid(answer))
    return SL_ERROR_INVALID;
  length += answer_length + 4;
  for (line = question; *line; ++line)
    if (*line == '\n' && line[1])
      length += 2;
  if (length > SL_FORM_MESSAGE_MAX)
    return SL_ERROR_FULL;
  text = malloc(length + 1);
  if (!text)
    return SL_ERROR_NOMEM;
  at = text;
  for (line = question; *line; line = end) {
    size_t n = strcspn(line, "\n");
    end = line + n;
    *at++ = '>';
    if (n) {
      *at++ = ' ';
      memcpy(at, line, n);
      at += n;
    }
    *at++ = '\n';
    if (*end)
      ++end;
  }
  *at++ = '\n';
  memcpy(at, answer, answer_length + 1);
  *out = text;
  return SL_OK;
}
