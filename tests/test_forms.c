#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#include <errno.h>
#include <poll.h>
#include <softline/form.h>
#include <softline/transcript.h>
#include <softline/www.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vterm.h>

#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fprintf(stderr, "form line %d: %s\n", __LINE__, #c);                     \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static const sl_form_option_t options[] = {{"a", "Alpha"}, {"b", "Beta"}};
static const sl_form_field_t fields[] = {
    {"answer", "Branch", SL_FORM_TEXT, 1, "main", NULL, 0},
    {"amount", "Amount", SL_FORM_NUMBER, 1, "1.5", NULL, 0},
    {"count", "Count", SL_FORM_INTEGER, 0, "-2", NULL, 0},
    {"enabled", "Enabled", SL_FORM_BOOLEAN, 0, NULL, NULL, 0},
    {"platform", "Platform", SL_FORM_SELECT, 0, "a", options, 2},
    {"tags", "Tags", SL_FORM_MULTI_SELECT, 0, NULL, options, 2}};
static const sl_form_action_t actions[] = {
    {"send", "Send answer", SL_FORM_COLLECT},
    {"no", "No", SL_FORM_DECLINE},
    {"exit", "Cancel review", SL_FORM_CANCEL}};
static const char form_message[] =
    "Which branch should we target?\n"
    "Review line 02\nReview line 03\nReview line 04\nReview line 05\n"
    "Review line 06\nReview line 07\nReview line 08\nReview line 09\n"
    "Review line 10\nReview line 11\nReview line 12\nReview line 13\n"
    "Review line 14\nReview line 15\nReview line 16\n"
    "Attachment: final.pdf";
static const sl_form_request_t request = {
    "request-1", "Test server", form_message, fields, 6, actions, 3};
static const sl_form_request_t confirmation = {
    "request-2", "Other server", "Review this action.", NULL, 0, NULL, 0};
static const sl_form_action_t answer_action[] = {
    {"reply", "Send answer", SL_FORM_ANSWER}};
static const sl_form_request_t question = {
    "request-3",
    "Chat",
    "Which branch should we target?\n\nUse `trunk` if ready.",
    fields,
    1,
    answer_action,
    1};
static const sl_form_request_t other_question = {
    "request-4",
    "Chat",
    "Which shell?\n\nConfirm the **shell** name.",
    fields,
    1,
    answer_action,
    1};

static const sl_form_field_t preset_field = {
    "answer", "Branch", SL_FORM_TEXT, 1, NULL, options, 2};
static const sl_form_request_t preset_question = {
    "preset", "Chat", "Choose a branch", &preset_field, 1, answer_action, 1};

typedef struct {
  int begin, text, fields, options, actions, end, fail_after, frames;
  int saw_approve, saw_dismiss, saw_error;
  int saw_draft_check;
} wire_t;

static int wire_write(void *context, const void *data, size_t length) {
  wire_t *wire = context;
  char *text;
  if (wire->frames++ == wire->fail_after)
    return SL_ERROR_NOT_READY;
  if (!(text = malloc(length + 1)))
    return SL_ERROR_NOMEM;
  memcpy(text, data, length);
  text[length] = '\0';
  wire->begin += strstr(text, "\"type\":\"form_begin\"") != NULL;
  wire->text += strstr(text, "\"type\":\"form_text\"") != NULL;
  wire->fields += strstr(text, "\"type\":\"form_field\"") != NULL;
  wire->options += strstr(text, "\"type\":\"form_option\"") != NULL;
  wire->actions += strstr(text, "\"type\":\"form_action\"") != NULL;
  wire->end += strstr(text, "\"type\":\"form_end\"") != NULL;
  wire->saw_approve += strstr(text, "\"label\":\"Approve\"") != NULL;
  wire->saw_dismiss += strstr(text, "\"type\":\"form_dismiss\"") != NULL;
  wire->saw_error += strstr(text, "\"type\":\"form_error\"") != NULL;
  wire->saw_draft_check += strstr(text, "\"type\":\"form_draft_check\"") &&
                           strstr(text, "\"id\":\"request-3\"") &&
                           strstr(text, "\"check\":\"retire-1\"");
  free(text);
  return SL_OK;
}

typedef struct {
  int called;
  const sl_form_request_t *expected;
  const char *choice;
  size_t count;
  sl_form_draft_state_t draft;
} browser_t;

static int browser_action(void *context, const sl_www_request_t *r) {
  browser_t *browser = context;
  sl_form_result_t result;
  const char *action = sl_www_field(r, "action");
  int status;
  if (action && !strcmp(action, "form_draft")) {
    if (r->peer != context)
      return SL_ERROR_INVALID;
    return sl_www_form_draft_state(r, question.id, "retire-1", &browser->draft);
  }
  status = sl_www_form_result(r, browser->expected, &result);
  if (status != SL_OK)
    return status;
  if (r->peer != context || strcmp(result.id, browser->expected->id) ||
      strcmp(result.action, browser->choice) || result.count != browser->count)
    return SL_ERROR;
  if (result.count == 4 && (strcmp(result.values[0].field, "answer") ||
                            strcmp(result.values[0].text, "trunk") ||
                            strcmp(result.values[1].text, "1.25e2") ||
                            strcmp(result.values[2].text, "false") ||
                            strcmp(result.values[3].text, "a\nb")))
    return SL_ERROR;
  ++browser->called;
  return SL_OK;
}

static int web_action(sl_www_t *web, browser_t *browser, wire_t *wire,
                      const char *text) {
  return sl_www_message(web, browser, text, strlen(text), wire_write, wire);
}

static int web_forms(void) {
  sl_www_config_t config;
  sl_www_t *web;
  char *long_message;
  sl_form_request_t long_request = request;
  char *prompt = NULL;
  browser_t browser = {.expected = &request, .choice = "send", .count = 4};
  wire_t wire = {0};
  wire.fail_after = -1;
  CHECK(sl_www_show_form(wire_write, &wire, &request) == SL_OK);
  CHECK(wire.begin == 1 && wire.text == 1 && wire.fields == 6 &&
        wire.options == 4 && wire.actions == 3 && wire.end == 1);
  wire_t choices = {.fail_after = -1};
  CHECK(sl_www_show_form(wire_write, &choices, &preset_question) == SL_OK &&
        choices.fields == 1 && choices.options == 2 && choices.actions == 1 &&
        choices.end == 1);
  {
    char paragraph[SL_FORM_VALUE_MAX + 2];
    sl_form_option_t option = {"long", paragraph};
    sl_form_field_t field = preset_field;
    sl_form_request_t choice = preset_question;
    field.options = &option;
    field.option_count = 1;
    choice.fields = &field;
    memset(paragraph, 'x', sizeof(paragraph));
    paragraph[160] = '\n';
    paragraph[SL_FORM_VALUE_MAX] = 0;
    CHECK(sl_www_show_form(wire_write, &choices, &choice) == SL_OK);
    paragraph[SL_FORM_VALUE_MAX] = 'x';
    paragraph[SL_FORM_VALUE_MAX + 1] = 0;
    CHECK(sl_www_show_form(wire_write, &choices, &choice) == SL_ERROR_INVALID);
  }
  sl_form_request_t invalid = preset_question;
  invalid.actions = actions;
  CHECK(sl_www_show_form(wire_write, &choices, &invalid) == SL_ERROR_INVALID);
  wire.fail_after = wire.frames + 1;
  CHECK(sl_www_show_form(wire_write, &wire, &request) == SL_ERROR_NOT_READY &&
        wire.end == 1);
  wire.fail_after = -1;
  CHECK(sl_www_show_form(wire_write, &wire, &confirmation) == SL_OK &&
        wire.saw_approve == 1);
  CHECK(sl_www_dismiss_form(wire_write, &wire, request.id) == SL_OK &&
        wire.saw_dismiss == 1);
  CHECK(sl_www_form_error(wire_write, &wire, request.id, "answer",
                          "Use trunk") == SL_OK &&
        wire.saw_error == 1);
  CHECK(sl_www_check_form_draft(wire_write, &wire, question.id, "retire-1") ==
            SL_OK &&
        wire.saw_draft_check == 1);
  CHECK(sl_www_check_form_draft(wire_write, &wire, question.id, "bad token") ==
        SL_ERROR_INVALID);
  long_message = malloc(16001);
  CHECK(long_message);
  memset(long_message, 'x', 16000);
  memcpy(long_message + SL_WWW_CHUNK_MAX - strlen(request.id) - 1,
         "\342\202\254", 3);
  long_message[16000] = 0;
  long_request.message = long_message;
  CHECK(sl_www_show_form(wire_write, &wire, &long_request) == SL_OK &&
        wire.text == 4 && wire.end == 3);
  free(long_message);
  CHECK(sl_format_answer_prompt("Which branch should we target?", "trunk",
                                &prompt) == SL_OK);
  CHECK(!strcmp(prompt, "> Which branch should we target?\n\ntrunk"));
  sl_free_string(NULL, prompt);
  CHECK(sl_format_answer_prompt("Question\n\nMore detail\n", "Line 1\nLine 2",
                                &prompt) == SL_OK);
  CHECK(!strcmp(prompt, "> Question\n>\n> More detail\n\nLine 1\nLine 2"));
  sl_free_string(NULL, prompt);
  CHECK(sl_format_answer_prompt("Question", "", &prompt) == SL_ERROR_INVALID &&
        !prompt);
  sl_www_config_init(&config);
  config.enabled = 1;
  config.action = browser_action;
  config.context = &browser;
  web = sl_www_create(&config);
  CHECK(web);
  CHECK(
      web_action(web, &browser, &wire,
                 "action=form_draft&id=request-3&check=retire-1&state=draft") ==
          SL_OK &&
      browser.draft == SL_FORM_DRAFT_PRESENT);
  CHECK(
      web_action(web, &browser, &wire,
                 "action=form_draft&id=request-3&check=old&state=untouched") ==
          SL_ERROR_INVALID &&
      browser.draft == SL_FORM_DRAFT_PRESENT);
  CHECK(web_action(
            web, &browser, &wire,
            "action=form_draft&id=retired&check=retire-1&state=untouched") ==
            SL_ERROR_INVALID &&
        browser.draft == SL_FORM_DRAFT_PRESENT);
  CHECK(
      web_action(
          web, &browser, &wire,
          "action=form_draft&id=request-3&check=retire-1&state=unavailable") ==
          SL_OK &&
      browser.draft == SL_FORM_DRAFT_UNAVAILABLE);
  CHECK(web_action(
            web, &browser, &wire,
            "action=form_result&id=request-1&choice=send&view=tab"
            "&f_answer=trunk&f_amount=1.25e2&f_enabled=false&f_tags=a%0Ab") ==
        SL_OK);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=stale&choice=send&f_answer=trunk") ==
        SL_ERROR_INVALID);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=unknown") ==
        SL_ERROR_INVALID);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=send&f_answer=trunk"
                   "&f_amount=NaN") == SL_ERROR_INVALID);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=send&f_answer=trunk"
                   "&f_amount=1&f_count=1.5") == SL_ERROR_INVALID);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=send&f_answer=trunk"
                   "&f_amount=1&f_tags=a%0Aa") == SL_ERROR_INVALID);
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=send&f_answer=trunk"
                   "&f_amount=1&f_extra=forged") == SL_ERROR_INVALID);
  CHECK(
      web_action(web, &browser, &wire,
                 "action=form_result&id=request-1&choice=no&f_answer=trunk") ==
      SL_ERROR_INVALID);
  browser.choice = "no";
  browser.count = 0;
  CHECK(web_action(web, &browser, &wire,
                   "action=form_result&id=request-1&choice=no") == SL_OK &&
        browser.called == 2);
  sl_www_destroy(web);
  return 0;
}

typedef struct {
  int master, phase, calls, previews, failed, live_output;
  sl_t *editor;
  sl_form_t *form, *confirmation, *question, *other_question;
  const char *expected_answer, *expected_action;
} native_t;

static const struct {
  const char *initial, *keys, *answer;
} preset_cases[] = {{NULL, "\033a\r", "Alpha"},
                    {NULL, "\033a\033[B\r", "Beta"},
                    {NULL, "\033a\t\r", "Beta"},
                    {NULL, "\033a\033[Zcustom\r", "custom"},
                    {"custom", "\033a\033[D\t\033[Z!\r", "custo!m"},
                    {"Beta", "\033ap\r", "Alpha"},
                    {NULL, "\033ann\rnhl\033[D\020\016p\r", "nhpl"},
                    {"custom", "\033ax\r", "customx"},
                    {NULL, "\033a\033c\033d\r", "Alpha"},
                    {NULL, "\033a\033[Ahello\033a\033a!\r", "hello!"}};

static int native_action(void *context, const sl_form_result_t *result) {
  native_t *host = context;
  if (strcmp(sl_buffer(host->editor), "unsent") || sl_cursor(host->editor) != 2)
    host->failed = 1;
  if (host->expected_action || !strcmp(result->id, preset_question.id)) {
    if (host->expected_action) {
      if (strcmp(result->action, host->expected_action) || result->count)
        host->failed = 1;
    } else if (strcmp(result->action, "reply") || result->count != 1 ||
               strcmp(result->values[0].text, host->expected_answer))
      host->failed = 1;
    /* A fresh Enter after the answer must submit the preserved chat draft.
     * This also lets the next case start without waiting for an idle tick. */
    if (write(host->master, "\r", 1) != 1)
      host->failed = 1;
    ++host->calls;
    return SL_OK;
  }
  if (!strcmp(result->id, confirmation.id)) {
    if (strcmp(result->action, "cancel") || result->count)
      host->failed = 1;
    ++host->calls;
    return SL_OK;
  }
  if (!strcmp(result->id, question.id)) {
    if (strcmp(result->action, "reply") || result->count != 1 ||
        strcmp(result->values[0].text, "trunk"))
      host->failed = 1;
    ++host->calls;
    return SL_OK;
  }
  if (!strcmp(result->id, other_question.id)) {
    if (strcmp(result->action, "reply") || result->count != 1 ||
        strcmp(result->values[0].text, "shellx"))
      host->failed = 1;
    ++host->calls;
    return SL_OK;
  }
  if (strcmp(result->id, request.id) || strcmp(result->action, "send") ||
      result->count != 6 || strcmp(result->values[0].text, "trunk") ||
      strcmp(result->values[1].text, "1.25") ||
      strcmp(result->values[2].text, "-2") ||
      strcmp(result->values[3].text, "true") ||
      strcmp(result->values[4].text, "a") ||
      strcmp(result->values[5].text, "a\nb"))
    host->failed = 1;
  if (++host->calls == 1) {
    if (host->form->set_error(host->form, "answer", "Host field error") !=
        SL_OK)
      host->failed = 1;
    return SL_ERROR_INVALID;
  }
  return SL_OK;
}

static int reject_first_preset(void *context, const sl_form_result_t *result) {
  native_t *host = context;
  if (host->calls)
    return native_action(context, result);
  ++host->calls;
  if (result->count != 1 || strcmp(result->values[0].text, "Alpha") ||
      sl_form_set_error(host->form, "answer", "Try again") != SL_OK)
    host->failed = 1;
  return SL_ERROR_INVALID;
}

static int background_output(sl_t *editor, void *context, const char **text,
                             size_t *length) {
  int *wrote = context;
  (void)editor;
  *text = "Agent output during review\n";
  *length = *wrote ? 0 : strlen(*text);
  *wrote = 1;
  return SL_OK;
}

static int native_question(void *context, const char *markdown, int width,
                           sl_form_question_sink_t write, void *sink_context) {
  native_t *host = context;
  int i;
  if (width != 68 || host->previews >= 2 ||
      strcmp(markdown,
             host->previews ? other_question.message : question.message))
    host->failed = 1;
  ++host->previews;
  if (host->previews == 1) {
    for (i = 0; i < 22; ++i)
      if (write(sink_context, "Rendered question detail\n",
                sizeof("Rendered question detail\n") - 1))
        return SL_ERROR_IO;
    return write(sink_context, "Question overflow tail\n",
                 sizeof("Question overflow tail\n") - 1);
  }
  return write(sink_context, "Rendered question\n\nRendered paragraph tail\n",
               sizeof("Rendered question\n\nRendered paragraph tail\n") - 1);
}

static void native_idle(sl_t *editor, void *context) {
  native_t *host = context;
  const char *keys = NULL;
  sl_form_t *other = NULL;
  sl_prompt_queue_entry_info_t head, second;
  int wrote = 0;
  switch (host->phase++) {
  case 0:
    keys = "unsent";
    break;
  case 1:
    if (strcmp(sl_buffer(editor), "unsent") ||
        sl_set_cursor(editor, 2) != SL_OK ||
        sl_form_open(editor, &request, native_action, NULL, host, &other) !=
            SL_ERROR_CONFLICT ||
        sl_form_open(editor, &confirmation, native_action, NULL, host,
                     &host->confirmation) != SL_OK ||
        sl_form_open(editor, &question, native_action, native_question, host,
                     &host->question) != SL_OK ||
        sl_form_open(editor, &other_question, native_action, native_question,
                     host, &host->other_question) != SL_OK ||
        sl_prompt_queue_append(editor, "queued approval", 1, NULL) != SL_OK ||
        sl_prompt_queue_append(editor, "held steering", 1, NULL) != SL_OK ||
        sl_prompt_queue_set_mode(editor, 1, SL_PROMPT_QUEUE_MODE_STEER) !=
            SL_OK)
      host->failed = 1;
    if (host->live_output &&
        sl_output_stream_write(editor, "\033[3", 3) != SL_OK)
      host->failed = 1;
    /* With incomplete producer bytes, even an explicit x cannot choose
     * from an approval whose preview has yet to reach the terminal. */
    keys = host->live_output ? "\033a\033[Zx\t" : "\033a";
    break;
  case 2:
    if (host->calls || host->previews ||
        (host->live_output &&
         sl_output_stream_write(editor, "1mAgent partial seam",
                                sizeof("1mAgent partial seam") - 1) != SL_OK))
      host->failed = 1;
    keys = host->live_output ? "\033[Zx\t" : NULL;
    break;
  case 3:
    if (host->calls || host->previews ||
        (host->live_output &&
         sl_output_stream_write(editor, " continued here\n\033[0m",
                                sizeof(" continued here\n\033[0m") - 1) !=
             SL_OK))
      host->failed = 1;
    keys = "\025\033[200~trunk\033[201~\r\025oops\r\t"
           "\rl \tl \tl l \tx";
    break;
  case 4:
    if (host->calls || host->previews ||
        (host->live_output
             ? sl_output_stream_write(editor, "Agent output during review\n",
                                      sizeof("Agent output during review\n") -
                                          1)
             : sl_print_above(editor, background_output, &wrote)) != SL_OK)
      host->failed = 1;
    keys = "\0251.25\t\t\t\t\t\r \033x";
    break;
  case 5:
    if (host->calls)
      host->failed = 1;
    keys = "x";
    break;
  case 6:
    if (host->calls != 1)
      host->failed = 1;
    keys = "\t\t\t\t\t\tx";
    break;
  case 7:
    if (host->calls != 2)
      host->failed = 1;
    sl_form_close(host->form);
    host->form = NULL;
    keys = "\033a\r\033a\025tunk\001\033[C\033a\025shellx\033a\rlh \r\033x";
    break;
  case 8:
    if (host->calls != 2 || sl_prompt_queue_count(editor) != 2 ||
        sl_prompt_queue_info(editor, 0, &head) != SL_OK || !head.held)
      host->failed = 1;
    keys = "x\033a\033ar\r";
    break;
  case 9:
    if (host->calls != 3 || host->previews != 2 ||
        strcmp(sl_buffer(editor), "unsent") || sl_cursor(editor) != 2 ||
        sl_prompt_queue_count(editor) != 2 ||
        sl_prompt_queue_info(editor, 0, &head) != SL_OK || head.held ||
        sl_prompt_queue_info(editor, 1, &second) != SL_OK || !second.held ||
        second.mode != SL_PROMPT_QUEUE_MODE_STEER)
      host->failed = 1;
    keys = "\033ahx";
    break;
  case 10:
    if (host->calls != 4)
      host->failed = 1;
    keys = "\033a\r";
    break;
  case 11:
    if (host->calls != 5 || host->previews != 2)
      host->failed = 1;
    keys = "\r";
    break;
  default:
    host->failed = 1;
    (void)sl_cancel(editor);
    break;
  }
  if (host->failed || (keys && write(host->master, keys, strlen(keys)) !=
                                   (ssize_t)strlen(keys))) {
    host->failed = 1;
    (void)sl_cancel(editor);
  }
}

typedef struct {
  native_t *host;
  const char *keys;
} preset_input_t;

static void preset_idle(sl_t *editor, void *context) {
  preset_input_t *input = context;
  const char *keys = input->keys;
  if (keys && sl_set_buffer(editor, "unsent") == SL_OK &&
      sl_set_cursor(editor, 2) == SL_OK &&
      write(input->host->master, keys, strlen(keys)) == (ssize_t)strlen(keys)) {
    input->keys = NULL;
    return;
  }
  (void)sl_cancel(editor);
}

static int native_read(int master, int slave, int live_output) {
  native_t host = {0};
  sl_config_t config;
  char *line;
  sl_prompt_source_t source;
  sl_prompt_simulation_options_t simulation = {0};
  host.master = master;
  host.live_output = live_output;
  sl_config_init(&config);
  config.input_fd = slave;
  config.output_fd = slave;
  config.prompt_queue = 1;
  config.prompt_theme = SL_PROMPT_THEME_GRUVBOX;
  host.editor = sl_create_with_config(&config);
  CHECK(host.editor);
  CHECK(sl_form_open(host.editor, &request, native_action, NULL, &host,
                     &host.form) == SL_OK);
  CHECK(sl_prompt_queue_append(host.editor, "queued work", 0, NULL) == SL_OK);
  line = sl_next_prompt(host.editor, "> ", &source);
  CHECK(line && !strcmp(line, "queued work") &&
        source == SL_PROMPT_SOURCE_QUEUED);
  sl_free_string(host.editor, line);
  CHECK(sl_simulate_prompt(host.editor, "background prompt", &simulation) ==
        SL_OK);
  line = sl_readline(host.editor, "> ");
  CHECK(line && !strcmp(line, "background prompt"));
  sl_free_string(host.editor, line);
  CHECK(sl_set_idle_callback(host.editor, native_idle, &host) == SL_OK);
  if (live_output)
    CHECK(sl_output_stream_begin(host.editor) == SL_OK);
  line = sl_readline(host.editor, "> ");
  CHECK(!host.failed && host.calls == 5 && line && !strcmp(line, "unsent"));
  sl_free_string(host.editor, line);
  for (size_t i = 0; i < sizeof(preset_cases) / sizeof(*preset_cases); ++i) {
    sl_form_field_t field = preset_field;
    sl_form_request_t choice = preset_question;
    sl_form_t *form;
    preset_input_t input = {&host, preset_cases[i].keys};
    host.calls = 0;
    host.expected_answer = preset_cases[i].answer;
    field.initial = preset_cases[i].initial;
    choice.fields = &field;
    CHECK(sl_form_open(host.editor, &choice, native_action, NULL, &host,
                       &form) == SL_OK);
    CHECK(sl_set_idle_callback(host.editor, preset_idle, &input) == SL_OK);
    line = sl_readline(host.editor, "> ");
    CHECK(line && !strcmp(line, "unsent") && !host.failed && host.calls == 1);
    sl_free_string(host.editor, line);
    sl_form_close(form);
  }
  {
    /* Leave the caret between a and c while submitting Alpha. A field
     * rejection must not move it before we return to Other and insert b. */
    preset_input_t input = {&host, "\033a\033[Zac\033[D\t\r\033[Zb\r"};
    host.calls = 0;
    host.expected_answer = "abc";
    CHECK(sl_form_open(host.editor, &preset_question, reject_first_preset, NULL,
                       &host, &host.form) == SL_OK);
    CHECK(sl_set_idle_callback(host.editor, preset_idle, &input) == SL_OK);
    line = sl_readline(host.editor, "> ");
    CHECK(line && !strcmp(line, "unsent") && !host.failed && host.calls == 2);
    sl_free_string(host.editor, line);
    sl_form_close(host.form);
    host.form = NULL;
  }
  {
    static const sl_form_action_t choices[] = {
        {"skip", "Skip", SL_FORM_DECLINE},
        {"stop", "Never mind", SL_FORM_CANCEL},
        {"reply", "Send answer", SL_FORM_ANSWER},
        {"later", "Later", SL_FORM_DECLINE}};
    sl_form_request_t choice = preset_question;
    sl_form_request_t plain = question;
    sl_form_request_t edit = request;
    const struct {
      const sl_form_request_t *request;
      const char *keys, *action;
    } cases[] = {{&choice, "\033a\033c", "stop"},
                 {&choice, "\033a\033[A\r\033c", "stop"},
                 {&choice, "\033a\033[Zprivate\033C", "stop"},
                 {&choice, "\033a\033d\rx", "skip"},
                 {&choice, "\033a\033dlx", "later"},
                 {&choice,
                  "\033a\033[Zac\033[D\033d\t"
                  "b\r",
                  NULL},
                 {&plain, "\033aprivate\033c", "stop"},
                 {&edit, "\033a\033c", "exit"},
                 {&confirmation, "\033a\033c", "cancel"}};
    choice.actions = choices;
    plain.actions = choices + 1;
    plain.action_count = 2;
    edit.message = "Enter details";
    choice.action_count = sizeof(choices) / sizeof(*choices);
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
      sl_form_t *form;
      preset_input_t input = {&host, cases[i].keys};
      host.calls = 0;
      host.expected_action = cases[i].action;
      host.expected_answer = "abc";
      CHECK(sl_form_open(host.editor, cases[i].request, native_action, NULL,
                         &host, &form) == SL_OK);
      CHECK(sl_set_idle_callback(host.editor, preset_idle, &input) == SL_OK);
      line = sl_readline(host.editor, "> ");
      CHECK(line && !strcmp(line, "unsent") && !host.failed && host.calls == 1);
      sl_free_string(host.editor, line);
      sl_form_close(form);
    }
    host.expected_action = NULL;
  }
  {
    /* Open the full scrollback copy, return to chat, clear the draft and
     * edit the held entry. Reopen over a fresh draft before approving. */
    preset_input_t input = {&host, "\033a\033a\033n\033e!\rfresh\033ax\r"};
    sl_prompt_queue_entry_info_t entry;
    sl_prompt_id_t id;
    const char *long_prompt =
        "preview start\n1\n2\n3\n4\n5\n6\n7\n8\n9\n"
        "10\n11\n12\n13\n14\n15\n16\n17\n18\npreview tail";
    CHECK(sl_prompt_queue_clear(host.editor) == SL_OK);
    CHECK(sl_prompt_queue_append(host.editor, long_prompt, 1, &id) == SL_OK);
    CHECK(sl_set_idle_callback(host.editor, preset_idle, &input) == SL_OK);
    line = sl_readline(host.editor, "> ");
    CHECK(line && !strcmp(line, "fresh"));
    CHECK(sl_prompt_queue_info(host.editor, 0, &entry) == SL_OK &&
          entry.id == id && !entry.held);
    sl_free_string(host.editor, line);
  }
  if (live_output)
    CHECK(sl_output_stream_end(host.editor) == SL_OK);
  sl_destroy(host.editor);
  sl_form_close(host.confirmation);
  sl_form_close(host.question);
  sl_form_close(host.other_question);
  return 0;
}

static int native_forms(int live_output) {
  int master, slave, status;
  struct winsize size = {18, 72, 0, 0};
  char *output = malloc(128u * 1024u);
  char bytes[1024];
  size_t used = 0;
  ssize_t n;
  pid_t process;
  CHECK(output);
  CHECK(!openpty(&master, &slave, NULL, NULL, &size));
  process = fork();
  CHECK(process >= 0);
  if (!process) {
    free(output);
    _exit(native_read(master, slave, live_output));
  }
  close(slave);
  do {
    n = read(master, bytes, sizeof(bytes));
    if (n > 0) {
      CHECK(used + (size_t)n < 128u * 1024u);
      memcpy(output + used, bytes, (size_t)n);
      used += (size_t)n;
    }
  } while (n > 0 || (n < 0 && errno == EINTR));
  CHECK(n == 0 || errno == EIO);
  CHECK(waitpid(process, &status, 0) == process);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  output[used] = 0;
  {
    const char *original = strstr(output, "preview tail");
    const char *fresh = original ? strstr(original, "fresh") : NULL;
    CHECK(fresh && strstr(fresh, "preview tail!"));
  }
  {
    const char *attachment = strstr(output, "Attachment: final.pdf");
    const char *question_tail = strstr(output, "Question overflow tail");
    CHECK(attachment && !strstr(attachment + 1, "Attachment: final.pdf"));
    CHECK(question_tail &&
          !strstr(question_tail + 1, "Question overflow tail"));
  }
  if (live_output) {
    const char *agent = strstr(output, " continued here");
    const char *attachment = strstr(output, "Attachment: final.pdf");
    CHECK(agent && attachment && agent < attachment);
  }
  CHECK(strstr(output, "Alt+C cancel") && strstr(output, "Alt+D decline") &&
        strstr(output, "[ Skip ]") && strstr(output, "[ Later ]"));
  CHECK(strstr(output, "Alpha") && strstr(output, "Other…") &&
        strstr(output, "? (●) "));
  CHECK(
      strstr(output, "Test server") && strstr(output, "Full text above") &&
      strstr(output, "Agent output during review") &&
      strstr(output, "Rendered paragraph tail") && strstr(output, "x choose") &&
      strstr(output, "Space select") && strstr(output, "Enter/Tab next") &&
      strstr(output, "\033[48;2;30;30;30m") &&
      strstr(output, "\033[48;2;60;60;60m") && strstr(output, "? ") &&
      strstr(output, "[ Approve ]") && !strstr(output, "PgUp/PgDn") &&
      strstr(output, "Enter a number.") && strstr(output, "Host field error"));
  free(output);
  close(master);
  return 0;
}

static const sl_form_action_t yes_no[] = {{"no", "No", SL_FORM_DECLINE},
                                          {"yes", "Yes", SL_FORM_COLLECT}};
static const sl_form_request_t provider = {
    "provider",
    "Session setup",
    "Convert the saved session?\n"
    "Conversion may change provider features.",
    NULL,
    0,
    yes_no,
    2};
static const sl_form_request_t settings = {"settings",
                                           "Build service",
                                           "Choose the verification settings.",
                                           fields,
                                           2,
                                           actions,
                                           3};

struct focus_host {
  sl_form_t *settings, *provider, *question, *retry;
  sl_form_t *preset;
  int master;
  int responses;
  int interrupts;
  int between_reads_accepted;
};

static const char status_label[] = "Ready for the next prompt";
static const char full_status_label[] =
    "123456789012345678901234567890123456789012345678901234567890FullWidthZ";

static int focus_response(void *context, const sl_form_result_t *result) {
  struct focus_host *host = context;
  switch (host->responses++) {
  case 0:
    CHECK(!strcmp(result->id, provider.id) && !strcmp(result->action, "yes") &&
          result->count == 0);
    break;
  case 1:
    CHECK(!strcmp(result->id, settings.id) && !strcmp(result->action, "send") &&
          result->count == 2 && !strcmp(result->values[0].text, "edge") &&
          !strcmp(result->values[1].text, "1.5"));
    break;
  case 2:
    CHECK(!strcmp(result->id, question.id) &&
          !strcmp(result->action, "reply") && result->count == 1 &&
          !strcmp(result->values[0].text, "trunk"));
    break;
  case 3:
    CHECK(!strcmp(result->id, provider.id) && !strcmp(result->action, "no") &&
          result->count == 0);
    break;
  case 4:
    host->between_reads_accepted = !strcmp(result->id, provider.id) &&
                                   !strcmp(result->action, "yes") &&
                                   result->count == 0;
    break;
  default:
    CHECK(0);
  }
  return SL_OK;
}

enum boundary_kind {
  WITHDRAW_IDLE,
  WITHDRAW_OPENER,
  WITHDRAW_NEXT_FORM,
  APPEND_WHILE_CYCLING,
  SUSPEND_PASTE,
  SUSPEND_PASTE_REACQUIRE,
  CANCEL_PASTE_REACQUIRE,
  SUSPEND_ESCAPE,
  SUSPEND_CYCLE,
  SUSPEND_REPLACED,
  SUSPEND_PASTE_OPENER,
  TIMEOUT_PASTE_OPENER,
  CANCEL_PASTE_OPENER,
  CANCEL_FORM_OPENER,
  SUBMIT_FORM_OPENER,
  CLOSE_FORM_OPENER,
  SUBMIT_PASTE_OPENER,
  SUSPEND_F9,
  SUSPEND_PASTE_DELIMITER,
  CANCEL_CHAT_PASTE,
  CANCEL_CHAT_DELIMITER,
  SUBMIT_CHAT_PASTE,
  QUEUE_CHAT_PASTE,
  WITHDRAW_BETWEEN_READS,
  WITHDRAW_PASTE_TIMEOUT,
  WITHDRAW_PASTE_BETWEEN_READS
};

struct input_boundary {
  struct focus_host host;
  enum boundary_kind kind;
  int signal, slave, phase, failed, resumed;
};

static void search_paste_idle(sl_t *editor, void *context) {
  struct input_boundary *input = context;
  struct focus_host *host = &input->host;
  const char *keys = NULL;
  switch (input->phase++) {
  case 0:
    /* Allow an idle poll to apply the request before the payload arrives. */
    if (sl_history_search_active(editor) &&
        sl_form_focus(host->provider) == SL_OK)
      return;
    break;
  case 1:
    keys = "lx";
    break;
  case 2:
    if (!host->responses && sl_suspend(editor) == SL_OK)
      return;
    break;
  case 3:
    keys = "\r\003\025β\033[201~";
    break;
  case 4:
    /* Only these fresh keys may answer the form and accept the match. */
    if (!host->responses && sl_history_search_active(editor) &&
        !strcmp(sl_buffer(editor), "match lxβ"))
      keys = "lx\r!\r";
    break;
  }
  if (!keys ||
      write(host->master, keys, strlen(keys)) != (ssize_t)strlen(keys)) {
    input->failed = 1;
    (void)sl_cancel(editor);
  }
}

static int search_paste_focus(void) {
  static const char start[] = "draft\022\033[200~";
  struct input_boundary input = {0};
  struct winsize size = {18, 72, 0, 0};
  sl_config_t config;
  sl_t *editor;
  int slave;
  char *line;
  CHECK(!openpty(&input.host.master, &slave, NULL, NULL, &size));
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  editor = sl_create_with_config(&config);
  CHECK(editor && sl_output_stream_begin(editor) == SL_OK);
  CHECK(sl_history_add(editor, "match lxβ") == SL_OK);
  CHECK(sl_history_add(editor, "partial lx") == SL_OK);
  CHECK(sl_history_add(editor, "newest") == SL_OK);
  CHECK(sl_form_open(editor, &provider, focus_response, NULL, &input.host,
                     &input.host.provider) == SL_OK);
  CHECK(sl_set_idle_callback(editor, search_paste_idle, &input) == SL_OK);
  CHECK(write(input.host.master, start, sizeof(start) - 1) ==
        sizeof(start) - 1);
  CHECK(!sl_readline(editor, "> ") &&
        sl_last_readline_status(editor) == SL_READLINE_SUSPENDED);
  CHECK(!input.host.responses && !strcmp(sl_buffer(editor), "partial lx"));
  line = sl_readline(editor, "> ");
  CHECK(!input.failed && line && !strcmp(line, "match lxβ!") &&
        input.host.responses == 1);
  sl_free_string(editor, line);
  sl_form_close(input.host.provider);
  CHECK(sl_output_stream_end(editor) == SL_OK);
  sl_destroy(editor);
  close(input.host.master);
  close(slave);
  return 0;
}

static int split_f9(sl_t *editor, sl_key_t key, void *context,
                    sl_key_action_t *action) {
  (void)context;
  CHECK(key == SL_KEY_F9 && !strcmp(sl_buffer(editor), "start"));
  *action = SL_KEY_ACTION_HANDLED;
  return sl_set_buffer(editor, "F9");
}

static int lone_escape(enum boundary_kind kind) {
  return kind == SUSPEND_ESCAPE || kind == SUSPEND_CYCLE ||
         kind == SUSPEND_REPLACED;
}

static int form_opener(enum boundary_kind kind) {
  return kind == CANCEL_FORM_OPENER || kind == SUBMIT_FORM_OPENER ||
         kind == CLOSE_FORM_OPENER;
}

static int pasted_answer(void *context, const sl_form_result_t *result) {
  struct focus_host *host = context;
  CHECK(!strcmp(result->action, "reply") && result->count == 1 &&
        !strcmp(result->values[0].text, "maintest"));
  ++host->responses;
  return SL_OK;
}

static int split_escape(enum boundary_kind kind) {
  return lone_escape(kind) || form_opener(kind) ||
         kind == SUSPEND_PASTE_OPENER || kind == TIMEOUT_PASTE_OPENER ||
         kind == CANCEL_PASTE_OPENER || kind == SUBMIT_PASTE_OPENER ||
         kind == SUSPEND_F9;
}

static int cancel_read(enum boundary_kind kind) {
  return kind == CANCEL_CHAT_PASTE || kind == CANCEL_CHAT_DELIMITER ||
         kind == CANCEL_PASTE_OPENER || kind == CANCEL_FORM_OPENER ||
         kind == CLOSE_FORM_OPENER;
}

static int submit_chat_paste(enum boundary_kind kind) {
  return kind == SUBMIT_CHAT_PASTE || kind == QUEUE_CHAT_PASTE ||
         kind == SUBMIT_PASTE_OPENER || kind == SUBMIT_FORM_OPENER;
}

static int queue_paste_prefix(sl_t *sl, const char *text,
                              sl_prompt_queue_mode_t mode,
                              sl_prompt_queue_policy_t *policy,
                              void *userdata) {
  (void)sl;
  (void)mode;
  (void)userdata;
  policy->enqueue = !strcmp(text, "start");
  return SL_OK;
}

static int boundary_watch(sl_t *editor, const sl_watch_event_t *event,
                          void *context) {
  struct input_boundary *input = context;
  char ch;
  CHECK(read(event->fd, &ch, 1) == 1);
  if (ch == 'k')
    return sl_cancel(editor);
  if (ch == 'a') {
    CHECK(sl_form_open(editor, &preset_question, focus_response, NULL,
                       &input->host, &input->host.preset) == SL_OK);
    CHECK(write(input->host.master, "\033alx", 4) == 4);
    return SL_OK;
  }
  if (ch == 'c') {
    sl_form_close(input->host.question);
    input->host.question = NULL;
    CHECK(write(input->host.master, "\033a\r", 3) == 3);
    return SL_OK;
  }
  if (ch == '.')
    return SL_OK;
  CHECK(!strcmp(sl_buffer(editor), "start"));
  if (lone_escape(input->kind))
    return sl_suspend(editor);
  CHECK(sl_form_focus(input->host.provider) == SL_OK);
  if (submit_chat_paste(input->kind))
    return sl_submit(editor);
  return cancel_read(input->kind) ? sl_cancel(editor) : sl_suspend(editor);
}

static int boundary_paste(enum boundary_kind kind) {
  return kind == SUSPEND_PASTE || kind == SUSPEND_PASTE_REACQUIRE ||
         split_escape(kind) || kind == SUSPEND_PASTE_DELIMITER ||
         cancel_read(kind) || submit_chat_paste(kind);
}

static int boundary_step(sl_t *editor, struct input_boundary *input) {
  struct focus_host *host = &input->host;
  int paste = boundary_paste(input->kind);
  int opening = split_escape(input->kind);
  int split = input->kind == SUSPEND_PASTE_DELIMITER ||
              input->kind == CANCEL_CHAT_DELIMITER;
  const char *keys;
  switch (input->phase++) {
  case 0:
    keys = input->kind == APPEND_WHILE_CYCLING     ? "draft\033a\033a"
           : input->kind == WITHDRAW_OPENER        ? "draft\033a\033["
           : input->kind == CANCEL_PASTE_REACQUIRE ? "draft\033a\033[200~lost"
           : input->kind == SUSPEND_ESCAPE         ? "start\033a"
           : form_opener(input->kind)              ? "start\033a\005"
           : opening                               ? "start"
           : paste                                 ? "\033[200~start"
                                                   : "draft\033a";
    break;
  case 1:
    if (input->kind == WITHDRAW_OPENER) {
      sl_form_close(host->provider);
      host->provider = NULL;
      return 0;
    }
    if (input->kind == APPEND_WHILE_CYCLING) {
      CHECK(write(input->signal, "a", 1) == 1);
      return 0;
    }
    if (input->kind == CANCEL_PASTE_REACQUIRE) {
      CHECK(write(input->signal, "k", 1) == 1);
      return 0;
    }
    if (input->kind == WITHDRAW_NEXT_FORM) {
      CHECK(write(input->signal, "c", 1) == 1);
      return 0;
    }
    if (paste) {
      if (opening || split) {
        struct pollfd ready = {input->slave, POLLIN, 0};
        size_t len = lone_escape(input->kind) ? 1 : 4;
        CHECK(write(host->master, "\033[20", len) == (ssize_t)len);
        CHECK(poll(&ready, 1, 1000) == 1 && (ready.revents & POLLIN));
        /* With no watch, focus must wait even past the escape deadline. */
        if (input->kind == TIMEOUT_PASTE_OPENER)
          return sl_form_focus(host->provider);
        /* Dispatch one watch event per prefix byte, then end the read while
         * waiting for the next byte of the delimiter. */
        CHECK(write(input->signal, "....", len) == (ssize_t)len);
      }
      CHECK(write(input->signal, "s", 1) == 1);
      return 0;
    }
    /* A live stream retains the buffered answer even if the host ends
     * this read and only then withdraws the visible form. */
    if (input->kind == WITHDRAW_PASTE_TIMEOUT)
      keys = "\033[200~lost\033[20";
    else if (input->kind == WITHDRAW_PASTE_BETWEEN_READS)
      keys = "\033[200~x\r\033[20\033[201~\r";
    else
      keys = "x\r";
    CHECK(write(host->master, keys, strlen(keys)) == (ssize_t)strlen(keys));
    if (input->kind != WITHDRAW_IDLE)
      return sl_cancel(editor);
    sl_form_close(host->provider);
    host->provider = NULL;
    return 0;
  case 2:
    if (input->kind == WITHDRAW_OPENER) {
      /* Only an idle callback can finish this stale paste. The rest of
       * the same burst also belongs to the withdrawn dialog. */
      keys = "200~x\r\033[201~y\r";
      break;
    }
    if (input->kind == APPEND_WHILE_CYCLING) {
      /* Alt-A from the last question targeted the first confirmation
       * before the watch extended the list. Keep the following answer. */
      CHECK(host->responses == 1 && !strcmp(sl_buffer(editor), "draft"));
      keys = "!\r";
      break;
    }
    if (input->kind == WITHDRAW_PASTE_TIMEOUT) {
      /* Wait for another idle tick after the escape deadline. */
      return 0;
    }
    if (input->kind == WITHDRAW_NEXT_FORM) {
      /* No preset should have been answered. Fresh keys still address
       * the original provider dialog and then the preserved draft. */
      CHECK(!host->responses && !strcmp(sl_buffer(editor), "draft"));
      keys = "lx!\r";
      break;
    }
    if (input->kind == SUSPEND_PASTE_REACQUIRE ||
        input->kind == CANCEL_PASTE_REACQUIRE)
      return 0;
    /* Supply the suffix only after the timeout or an idle poll on resume. */
    if (input->kind == CANCEL_FORM_OPENER || input->kind == SUBMIT_FORM_OPENER)
      keys = "0~test\033[201~\r!\r";
    else if (input->kind == TIMEOUT_PASTE_OPENER ||
             input->kind == CLOSE_FORM_OPENER ||
             input->kind == CANCEL_PASTE_OPENER ||
             input->kind == SUBMIT_PASTE_OPENER)
      keys = "0~lx\033[201~";
    else if (opening)
      keys = input->kind == SUSPEND_F9 ? "~" : "0~lx\rend\033[201~";
    else
      keys = split ? "1~" : paste ? "lx\rend\033[201~" : "!\r";
    break;
  case 3:
    if (input->kind == SUSPEND_CYCLE || input->kind == SUSPEND_REPLACED) {
      CHECK(!strcmp(sl_buffer(editor), "start"));
      CHECK(host->responses == (input->kind == SUSPEND_CYCLE));
      /* Only a fresh shortcut may answer the replacement. */
      keys = host->responses ? "!\r" : "\033alx!\r";
      break;
    }
    if (input->kind == CANCEL_PASTE_REACQUIRE ||
        input->kind == WITHDRAW_OPENER) {
      keys = "!\r";
      break;
    }
    if (input->kind == WITHDRAW_PASTE_TIMEOUT) {
      keys = "1~!\r";
      break;
    }
    CHECK(paste && !host->responses);
    if (input->kind == TIMEOUT_PASTE_OPENER)
      CHECK(!strcmp(sl_buffer(editor), "startlx"));
    else if (input->kind == SUSPEND_F9)
      CHECK(!strcmp(sl_buffer(editor), "F9"));
    else if (cancel_read(input->kind) || submit_chat_paste(input->kind))
      CHECK(!*sl_buffer(editor));
    else
      CHECK(!strcmp(sl_buffer(editor), split || input->kind == SUSPEND_ESCAPE
                                           ? "start"
                                           : "startlx\nend"));
    keys = "lx!\r";
    break;
  default:
    CHECK(0);
  }
  CHECK(write(host->master, keys, strlen(keys)) == (ssize_t)strlen(keys));
  return 0;
}

static void boundary_idle(sl_t *editor, void *context) {
  struct input_boundary *input = context;
  /* The watch that suspends the read can itself trigger an idle callback. */
  if (split_escape(input->kind) && input->phase == 2 && !input->resumed)
    return;
  if (boundary_step(editor, input)) {
    input->failed = 1;
    (void)sl_cancel(editor);
  }
}

static int form_input_boundary(enum boundary_kind kind) {
  struct input_boundary input = {0};
  struct winsize size = {18, 72, 0, 0};
  sl_config_t config;
  sl_watch_id_t watch;
  int reacquire =
      kind == SUSPEND_PASTE_REACQUIRE || kind == CANCEL_PASTE_REACQUIRE;
  int cycle = kind == WITHDRAW_NEXT_FORM || kind == APPEND_WHILE_CYCLING;
  int withdraw_idle = kind == WITHDRAW_IDLE || kind == WITHDRAW_OPENER;
  int slave, signal[2], paste = boundary_paste(kind);
  const char *expected = cancel_read(kind) || submit_chat_paste(kind) ? "!"
                         : kind == SUSPEND_PASTE_DELIMITER || lone_escape(kind)
                             ? "start!"
                         : kind == TIMEOUT_PASTE_OPENER ? "startlx!"
                         : kind == SUSPEND_F9           ? "F9!"
                         : paste                        ? "startlx\nend!"
                         : withdraw_idle || cycle       ? "draft!"
                                                        : "!";
  sl_t *editor;
  char *line;
  CHECK(!openpty(&input.host.master, &slave, NULL, NULL, &size));
  input.slave = slave;
  CHECK(!pipe(signal));
  input.signal = signal[1];
  input.kind = kind;
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  config.prompt_queue = kind == QUEUE_CHAT_PASTE || kind == SUBMIT_PASTE_OPENER;
  editor = sl_create_with_config(&config);
  CHECK(editor && (reacquire || sl_output_stream_begin(editor) == SL_OK));
  if (kind == SUSPEND_F9)
    CHECK(sl_bind_key(editor, SL_KEY_F9, split_f9, NULL) == SL_OK);
  if (kind == QUEUE_CHAT_PASTE)
    CHECK(sl_set_prompt_queue_policy(editor, queue_paste_prefix, NULL) ==
          SL_OK);
  if (form_opener(kind)) {
    /* Alt-A opens the question. The watch requests provider focus while
     * the paste opener still belongs to the question's text field. */
    CHECK(sl_form_open(editor, &question, pasted_answer, NULL, &input.host,
                       &input.host.question) == SL_OK);
  }
  CHECK(sl_form_open(editor, &provider, focus_response, NULL, &input.host,
                     &input.host.provider) == SL_OK);
  if (cycle) {
    CHECK(sl_form_open(editor, &question, focus_response, NULL, &input.host,
                       &input.host.question) == SL_OK);
    if (kind == WITHDRAW_NEXT_FORM)
      CHECK(sl_form_open(editor, &preset_question, focus_response, NULL,
                         &input.host, &input.host.preset) == SL_OK);
  }
  CHECK(sl_watch_add(editor, signal[0], SL_WATCH_READ, boundary_watch, &input,
                     &watch) == SL_OK);
  CHECK(sl_set_idle_callback(editor, boundary_idle, &input) == SL_OK);
  /* The live stream already owns the TTY. Seed the first burst directly
   * instead of waiting for an idle callback before every scenario. */
  if (!reacquire)
    CHECK(!boundary_step(editor, &input));
  if (submit_chat_paste(kind) && kind != QUEUE_CHAT_PASTE) {
    line = sl_readline(editor, "> ");
    CHECK(line && !strcmp(line, "start"));
    sl_free_string(editor, line);
  } else if (paste && kind != QUEUE_CHAT_PASTE &&
             kind != TIMEOUT_PASTE_OPENER) {
    CHECK(!sl_readline(editor, "> ") &&
          sl_last_readline_status(editor) == (cancel_read(kind)
                                                  ? SL_READLINE_CANCELLED
                                                  : SL_READLINE_SUSPENDED));
  } else if (!paste && !withdraw_idle && !cycle) {
    CHECK(!sl_readline(editor, "> ") &&
          sl_last_readline_status(editor) == SL_READLINE_CANCELLED);
    sl_form_close(input.host.provider);
    input.host.provider = NULL;
  }
  if (kind == CLOSE_FORM_OPENER) {
    sl_form_close(input.host.question);
    input.host.question = NULL;
  } else if (kind == SUSPEND_CYCLE || kind == SUSPEND_REPLACED) {
    /* Finish Alt-A with a buffered answer. A reused request ID is a
     * different destination even if its message is identical. */
    CHECK(write(input.host.master, "alx", 3) == 3);
    if (kind == SUSPEND_REPLACED) {
      sl_form_close(input.host.provider);
      CHECK(sl_form_open(editor, &provider, focus_response, NULL, &input.host,
                         &input.host.provider) == SL_OK);
    }
    input.phase = 3;
  } else if (kind == SUSPEND_ESCAPE) {
    /* A fresh opener follows the interrupted Escape. The pasted x must
     * leave the confirmation active for the deliberate answer in phase 3. */
    static const char burst[] = "\033[200~x\033[201~";
    CHECK(write(input.host.master, burst, sizeof(burst) - 1) ==
          (ssize_t)sizeof(burst) - 1);
    input.phase = 3;
  } else if (reacquire) {
    /* No stream owns raw mode here. Wait until the terminal has received
     * the suffix before allowing readline to reacquire the TTY. */
    static const char suffix[] = "lx\nend\033[201~";
    struct pollfd ready = {slave, POLLIN, 0};
    CHECK(write(input.host.master, suffix, sizeof(suffix) - 1) ==
          (ssize_t)sizeof(suffix) - 1);
    CHECK(poll(&ready, 1, 1000) == 1 && (ready.revents & POLLIN));
    input.phase = 3;
  }
  input.resumed = 1;
  if (kind == SUBMIT_PASTE_OPENER) {
    /* A queued turn becomes eligible between reads. The next read must
     * reach the idle callback that supplies the rest of the paste first. */
    sl_prompt_source_t source;
    CHECK(sl_prompt_queue_append(editor, "queued", 0, NULL) == SL_OK);
    line = sl_next_prompt(editor, "> ", &source);
    CHECK(input.phase == 3 && line && !strcmp(line, "queued") &&
          source == SL_PROMPT_SOURCE_QUEUED);
    sl_free_string(editor, line);
  }
  line = sl_readline(editor, "> ");
  CHECK(!input.failed && line && !strcmp(line, expected) &&
        input.host.responses == (paste || cycle));
  sl_free_string(editor, line);
  if (kind == QUEUE_CHAT_PASTE) {
    CHECK(sl_prompt_queue_count(editor) == 1);
    CHECK(sl_prompt_queue_peek(editor, 0, &line) == SL_OK &&
          !strcmp(line, "start"));
    sl_free_string(editor, line);
  }
  sl_form_close(input.host.preset);
  sl_form_close(input.host.question);
  sl_form_close(input.host.provider);
  if (!reacquire)
    CHECK(sl_output_stream_end(editor) == SL_OK);
  sl_destroy(editor);
  close(signal[0]);
  close(signal[1]);
  close(input.host.master);
  close(slave);
  return 0;
}

static int focus_interrupt(sl_t *editor, sl_key_t key, void *context,
                           sl_key_action_t *action) {
  struct focus_host *host = context;
  CHECK(key == SL_KEY_CTRL_C && !strcmp(sl_buffer(editor), "unsent"));
  ++host->interrupts;
  *action = SL_KEY_ACTION_HANDLED;
  return SL_OK;
}

static int focus_watch(sl_t *editor, const sl_watch_event_t *event,
                       void *context) {
  struct focus_host *host = context;
  char command;
  CHECK(read(event->fd, &command, 1) == 1);
  switch (command) {
  case '.':
    return sl_set_status_message(editor, NULL);
  case 's':
    return sl_output_stream_write(editor, "Agent working\n", 14);
  case 'w':
    return sl_set_screen_width(editor, 7);
  case 'W':
    return sl_set_screen_width(editor, 0);
  case 'v':
    return sl_form_set_error(host->preset, NULL, "Rejected answer");
  case 'p':
    CHECK(sl_form_open(editor, &preset_question, focus_response, NULL, host,
                       &host->preset) == SL_OK);
    return sl_form_focus(host->preset);
  case 'e':
  case 'i':
  case 'b':
  case 'm': {
    /* A watch and terminal input can become ready in one poll. Deliver
     * the bytes before the post-watch terminal readiness check. */
    const char *input = command == 'e'   ? "x\r"
                        : command == 'i' ? "lost\003tail"
                        : command == 'b' ? "é\033[200~lost\003\r\033[201~\r"
                                         : "tail\r\033[201~x\r";
    sl_form_close(host->preset);
    host->preset = NULL;
    CHECK(sl_form_focus(host->provider) == SL_OK);
    CHECK(write(host->master, input, strlen(input)) == (ssize_t)strlen(input));
    return SL_OK;
  }
  case 'o':
    CHECK(sl_set_buffer(editor, "unsent") == SL_OK &&
          sl_set_cursor(editor, 2) == SL_OK);
    CHECK(sl_form_open(editor, &settings, focus_response, NULL, host,
                       &host->settings) == SL_OK);
    CHECK(sl_form_open(editor, &provider, focus_response, NULL, host,
                       &host->provider) == SL_OK);
    CHECK(sl_form_open(editor, &question, focus_response, NULL, host,
                       &host->question) == SL_OK);
    return SL_OK;
  case 'c':
    CHECK(sl_form_focus(host->provider) == SL_OK);
    return host->provider->focus(host->provider);
  case 'f':
    CHECK(host->responses == 1);
    CHECK(sl_set_status_element(editor, 0, full_status_label) == SL_OK);
    return host->settings->focus(host->settings);
  case 'q': {
    static const char in_flight[] = "z\033[200~PASTE\033[201~";
    CHECK(host->responses == 2);
    CHECK(sl_set_status_element(editor, 0, status_label) == SL_OK);
    CHECK(sl_form_focus(host->question) == SL_OK);
    CHECK(write(host->master, in_flight, sizeof(in_flight) - 1) ==
          (ssize_t)(sizeof(in_flight) - 1));
    return SL_OK;
  }
  case 'n':
    CHECK(host->responses == 3);
    CHECK(sl_form_open(editor, &provider, focus_response, NULL, host,
                       &host->retry) == SL_OK);
    CHECK(sl_form_focus(host->retry) == SL_OK);
    CHECK(sl_form_focus(host->provider) == SL_ERROR_NOT_READY);
    /* Ctrl+Space is ignored, but its NUL byte does not end the input drain. */
    CHECK(write(host->master, "\0x\030", 3) == 3);
    return SL_OK;
  default:
    return SL_ERROR_INVALID;
  }
}

static int read_focused_forms(int master, int slave, int commands,
                              int live_output) {
  static const char log[] = "Verification output";
  sl_config_t config;
  sl_t *editor;
  sl_watch_id_t watch;
  sl_transcript_id_t transcript;
  struct focus_host host = {0};
  char *line;
  host.master = master;
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  editor = sl_create_with_config(&config);
  CHECK(editor);
  CHECK(sl_set_statusline(editor, 1, 0) == SL_OK);
  CHECK(sl_set_status_element(editor, 0, status_label) == SL_OK);
  CHECK(sl_transcript_add(editor, "Verification log", 1, 72, &transcript) ==
        SL_OK);
  CHECK(sl_transcript_write(editor, transcript, SL_TRANSCRIPT_TEXT, log,
                            sizeof(log) - 1) == SL_OK);
  if (live_output)
    CHECK(sl_output_stream_begin(editor) == SL_OK);
  CHECK(sl_form_focus(NULL) == SL_ERROR_INVALID);
  CHECK(sl_bind_key(editor, SL_KEY_CTRL_C, focus_interrupt, &host) == SL_OK);
  CHECK(sl_watch_add(editor, commands, SL_WATCH_READ, focus_watch, &host,
                     &watch) == SL_OK);
  line = sl_readline(editor, "> ");
  CHECK(host.interrupts == (live_output ? 3 : 1));
  CHECK(line && !strcmp(line, "unzPASTExZXsent") && host.responses == 4);
  sl_free_string(editor, line);
  if (live_output) {
    sl_form_close(host.retry);
    CHECK(sl_form_open(editor, &provider, focus_response, NULL, &host,
                       &host.retry) == SL_OK);
    CHECK(sl_form_focus(host.retry) == SL_OK);
    line = sl_readline(editor, "> ");
    CHECK(line && !strcmp(line, "xnext") && host.responses == 5 &&
          host.between_reads_accepted);
    sl_free_string(editor, line);
    CHECK(sl_output_stream_end(editor) == SL_OK);
  }
  sl_destroy(editor);
  sl_form_close(host.settings);
  sl_form_close(host.provider);
  sl_form_close(host.question);
  sl_form_close(host.retry);
  return 0;
}

struct form_screen {
  int master;
  VTerm *terminal;
};

static int read_frame(struct form_screen *screen, const char *last,
                      const char *also, const char *absent) {
  char output[8192];
  struct pollfd fd = {0};
  size_t used = 0;
  fd.fd = screen->master;
  fd.events = POLLIN;
  while (used < sizeof(output) - 1 && poll(&fd, 1, 1500) == 1) {
    ssize_t n = read(screen->master, output + used, sizeof(output) - used - 1);
    if (n <= 0)
      break;
    vterm_input_write(screen->terminal, output + used, (size_t)n);
    used += (size_t)n;
    output[used] = '\0';
    CHECK(!absent || !strstr(output, absent));
    if (strstr(output, last)) {
      CHECK(!also || strstr(output, also));
      return 0;
    }
  }
  fprintf(stderr, "form render did not contain %s\n", last);
  return 1;
}

static int expect_frame(struct form_screen *screen, const char *last,
                        const char *also) {
  return read_frame(screen, last, also, NULL);
}

/* expect_frame can return before the last rows or cursor positioning. */
static int finish_frame(struct form_screen *screen) {
  struct pollfd fd = {screen->master, POLLIN, 0};
  struct timespec start, now;
  char bytes[4096];
  CHECK(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
  do {
    int ready = poll(&fd, 1, 20);
    if (!ready)
      return 0;
    if (ready > 0) {
      ssize_t n = read(screen->master, bytes, sizeof(bytes));
      CHECK(n > 0);
      vterm_input_write(screen->terminal, bytes, (size_t)n);
    } else {
      CHECK(errno == EINTR);
    }
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  } while ((now.tv_sec - start.tv_sec) * 1000 +
               (now.tv_nsec - start.tv_nsec) / 1000000 <
           1500);
  fprintf(stderr, "terminal output did not become idle after the form frame\n");
  return 1;
}

static int expect_idle_screen(struct form_screen *screen) {
  struct pollfd fd = {screen->master, POLLIN, 0};
  CHECK(!finish_frame(screen));
  CHECK(poll(&fd, 1, 230) == 0);
  return 0;
}

static int expect_row_tail_background(struct form_screen *screen,
                                      const char *label, int is_default) {
  VTermScreen *cells = vterm_obtain_screen(screen->terminal);
  int rows, cols, row;
  vterm_get_size(screen->terminal, &rows, &cols);
  for (row = 0; row < rows; ++row) {
    char text[512];
    VTermRect rect = {row, row + 1, 0, cols};
    size_t used = vterm_screen_get_text(cells, text, sizeof(text) - 1, rect);
    text[used] = '\0';
    if (strstr(text, label)) {
      VTermScreenCell cell;
      VTermPos tail = {row, cols - 1};
      CHECK(vterm_screen_get_cell(cells, tail, &cell));
      if (VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) != is_default) {
        fprintf(stderr, "unexpected background after %s\n", label);
        return 1;
      }
      return 0;
    }
  }
  fprintf(stderr, "missing terminal row containing %s\n", label);
  return 1;
}

static int expect_rejection_cleared(struct form_screen *screen) {
  VTermScreen *cells = vterm_obtain_screen(screen->terminal);
  int rows, cols;
  char text[8192];
  CHECK(!finish_frame(screen));
  vterm_get_size(screen->terminal, &rows, &cols);
  VTermRect rect = {0, rows, 0, cols};
  size_t used = vterm_screen_get_text(cells, text, sizeof(text) - 1, rect);
  text[used] = '\0';
  if (strstr(text, "Rejected answer")) {
    fprintf(stderr, "stale rejection on screen:\n%s\n", text);
    return 1;
  }
  return 0;
}

static int resize_burst(struct form_screen *screen, int commands,
                        int live_output) {
  static const int widths[] = {68, 64, 66, 62, 62};
  struct pollfd fd = {screen->master, POLLIN, 0};
  struct winsize size = {18, 72, 0, 0};
  int i;
  CHECK(!finish_frame(screen));
  /* Wake the editor on each step. Even a height-only change should restart
   * the quiet interval, and the final paint must need no further event. */
  for (i = 0; i < 5; ++i) {
    size.ws_col = widths[i];
    if (i == 4)
      ++size.ws_row;
    vterm_set_size(screen->terminal, size.ws_row, size.ws_col);
    CHECK(!ioctl(screen->master, TIOCSWINSZ, &size));
    CHECK(write(commands, live_output ? "s" : ".", 1) == 1);
    if (live_output) {
      CHECK(!read_frame(screen, "Agent working", NULL, "Choose a branch"));
      CHECK(!finish_frame(screen));
    }
    CHECK(poll(&fd, 1, i == 4 ? 60 : 50) == 0);
  }
  CHECK(!expect_frame(screen, "(●) \033[1mAlpha", NULL));
  return expect_idle_screen(screen);
}

static int exercise_host_focus(struct form_screen *screen, int commands,
                               int live_output) {
  int master = screen->master;
  CHECK(!expect_frame(screen, "\033[?2004h", NULL));
  CHECK(write(commands, "o", 1) == 1);
  CHECK(!expect_frame(screen, "unsent", NULL));
  CHECK(!expect_row_tail_background(screen, status_label, 1));
  {
    const char *scenario;
    for (scenario = "eibm"; *scenario; ++scenario) {
      CHECK(write(commands, "p", 1) == 1);
      CHECK(!expect_frame(screen, "Choose a branch", NULL));
      if (*scenario == 'e') {
        struct winsize size = {18, 7, 0, 0};
        CHECK(!resize_burst(screen, commands, live_output));
        /* The two-cell marker and Alpha fill a seven-column terminal.
         * Check the final screen after the next row has been painted. */
        vterm_set_size(screen->terminal, size.ws_row, size.ws_col);
        CHECK(!ioctl(master, TIOCSWINSZ, &size));
        CHECK(write(master, "\t", 1) == 1);
        CHECK(!expect_frame(screen, "● \033[1mBeta", NULL));
        CHECK(!expect_row_tail_background(screen, "Alpha", 0));
        size.ws_col = 72;
        vterm_set_size(screen->terminal, size.ws_row, size.ws_col);
        CHECK(!ioctl(master, TIOCSWINSZ, &size));
        CHECK(write(master, "\033[Z", 3) == 3);
        CHECK(!expect_frame(screen, "(●) \033[1mAlpha", NULL));
        if (live_output) {
          struct pollfd fd = {master, POLLIN, 0};
          CHECK(!expect_idle_screen(screen));
          /* A host callback requests layout without changing the form. */
          CHECK(write(commands, "W", 1) == 1);
          CHECK(poll(&fd, 1, 150) == 0);
        } else {
          /* A full logical row still paints to the physical right edge. */
          CHECK(write(commands, "w", 1) == 1);
          CHECK(!expect_frame(screen, "○ Beta", NULL));
          CHECK(!expect_row_tail_background(screen, "Alpha", 0));
          CHECK(write(commands, "W", 1) == 1);
          CHECK(!expect_frame(screen, "(●) \033[1mAlpha", NULL));
        }
      }
      if (*scenario == 'i' || *scenario == 'b') {
        int custom = *scenario == 'b';
        if (custom) {
          CHECK(write(master, "\033[AZ", 4) == 4);
          CHECK(!expect_frame(screen, "Z", NULL));
        }
        CHECK(write(commands, "v", 1) == 1);
        CHECK(!expect_frame(screen, "Rejected answer", NULL));
        CHECK(write(master, custom ? "Q" : "\t", 1) == 1);
        CHECK(!expect_frame(screen, custom ? "ZQ" : "(●) \033[1mBeta", NULL));
        CHECK(!expect_rejection_cleared(screen));
      }
      if (*scenario == 'm') {
        static const char start[] = "\033[A\033[200~prefix";
        CHECK(write(master, start, sizeof(start) - 1) == sizeof(start) - 1);
        CHECK(!expect_frame(screen, "prefix", NULL));
      }
      CHECK(write(commands, scenario, 1) == 1);
      CHECK(!expect_frame(screen, "[ Yes ]", NULL));
      CHECK(write(master, "\033", 1) == 1);
      CHECK(!expect_frame(screen, "unsent", status_label));
      if (live_output && *scenario == 'e')
        CHECK(!expect_idle_screen(screen));
    }
  }
  CHECK(write(master, "\024", 1) == 1);
  CHECK(!expect_frame(screen, "Verification output", NULL));
  CHECK(write(commands, "c", 1) == 1);
  /* The watch can reveal the form and leave the transcript on its own. */
  CHECK(!expect_frame(screen, "[ Yes ]", "Conversion may change provider"));
  CHECK(!expect_row_tail_background(screen, "Convert the saved session?", 0));
  if (live_output) {
    /* A fresh Escape starts a paste even after a stalled CSI. Ctrl-C
     * must reach its binding after both a partial CSI and a lone Escape. */
    static const char burst[] = "\033[200~x\033[201~\033[20\003\033\003";
    CHECK(write(master, "\033[", 2) == 2);
    CHECK(!expect_idle_screen(screen));
    CHECK(write(master, burst, sizeof(burst) - 1) == sizeof(burst) - 1);
  }
  CHECK(write(master, "l", 1) == 1);
  CHECK(!expect_frame(screen, "\033[1m[ Yes ]", NULL));
  CHECK(write(master, "\024", 1) == 1);
  CHECK(!expect_frame(screen, "Verification output", NULL));
  CHECK(write(commands, "c", 1) == 1);
  CHECK(!expect_frame(screen, "\033[?1049l", NULL));
  CHECK(!expect_row_tail_background(screen, "Convert the saved session?", 0));
  CHECK(write(master, "\033a", 2) == 2);
  CHECK(!expect_frame(screen, "Use `trunk` if ready.", NULL));
  CHECK(write(master, "\025tunk\001\006\033a", 9) == 9);
  CHECK(!expect_frame(screen, "Choose the verification settings.", NULL));
  CHECK(write(commands, "c", 1) == 1);
  CHECK(!expect_frame(screen, "\033[1m[ Yes ]", NULL));
  CHECK(write(master, "x", 1) == 1);
  CHECK(!expect_frame(screen, "unsent", status_label));
  CHECK(!expect_row_tail_background(screen, status_label, 1));
  CHECK(write(commands, "f", 1) == 1);
  CHECK(!expect_frame(screen, "Choose the verification settings.", NULL));
  CHECK(write(master, "\025edge\r\rx", 8) == 8);
  CHECK(!expect_frame(screen, "unsent", full_status_label));
  CHECK(!expect_row_tail_background(screen, full_status_label, 1));
  CHECK(write(commands, "q", 1) == 1);
  CHECK(!expect_frame(screen, "tunk", "Use `trunk` if ready."));
  CHECK(write(master, "r\r", 2) == 2);
  CHECK(!expect_frame(screen, "unzPASTEsent", NULL));
  CHECK(write(commands, "n", 1) == 1);
  CHECK(!expect_frame(screen, "[ Yes ]", "\033[1m[ No ]"));
  CHECK(write(master, "\033", 1) == 1);
  CHECK(!expect_frame(screen, "unzPASTExsent", status_label));
  CHECK(!expect_row_tail_background(screen, status_label, 1));
  /* The Ctrl-X prefix from before focus must not consume the next key. */
  CHECK(write(master, "Z\033a", 3) == 3);
  CHECK(!expect_frame(screen, "[ Yes ]", "\033[1m[ No ]"));
  CHECK(write(master, "x", 1) == 1);
  CHECK(!expect_frame(screen, "unzPASTExZsent", NULL));
  if (live_output) {
    /* Submit chat and leave a decision key buffered for the next read. */
    CHECK(write(master, "X\rx", 3) == 3);
    CHECK(!expect_frame(screen, "[ Yes ]", "\033[1m[ No ]"));
    CHECK(write(master, "l", 1) == 1);
    CHECK(!expect_frame(screen, "\033[1m[ Yes ]", NULL));
    CHECK(write(master, "xnext\r", 6) == 6);
  } else
    CHECK(write(master, "X\r", 2) == 2);
  return 0;
}

static int shrink_during_layout(void *context, const char *markdown, int width,
                                sl_form_question_sink_t sink, void *target) {
  struct focus_host *host = context;
  struct winsize size = {18, 80, 0, 0};
  CHECK(width == 36);
  CHECK(!ioctl(host->master, TIOCSWINSZ, &size));
  CHECK(write(host->master, "\025trunk\r\004", 8) == 8);
  return sink(target, markdown, strlen(markdown));
}

static int fixed_width_dialog_resize(int pinned) {
  struct focus_host host = {0};
  struct winsize size = {18, 100, 0, 0};
  sl_config_t config;
  sl_t *editor;
  int slave;
  char output[8192], spaces[82];
  size_t used = 0;
  ssize_t n;
  CHECK(!openpty(&host.master, &slave, NULL, NULL, &size));
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  config.live_scroll_region = pinned;
  config.screen_width = 40;
  host.responses = 2; /* focus_response expects the branch question next. */
  editor = sl_create_with_config(&config);
  CHECK(editor);
  CHECK(sl_form_open(editor, &question, focus_response, shrink_during_layout,
                     &host, &host.question) == SL_OK);
  CHECK(sl_form_focus(host.question) == SL_OK);
  CHECK(!sl_readline(editor, "> "));
  CHECK(sl_last_readline_status(editor) == SL_READLINE_EOF);
  CHECK(host.responses == 3);
  sl_form_close(host.question);
  sl_destroy(editor);
  close(slave);
  while ((n = read(host.master, output + used, sizeof(output) - used - 1)) > 0)
    used += (size_t)n;
  close(host.master);
  output[used] = 0;
  /* The blank separator fills the physical row. A stale 100-cell row
   * wraps before the next row even if a later paint repairs the screen. */
  memset(spaces, ' ', sizeof(spaces));
  spaces[81] = 0;
  CHECK(!strstr(output, spaces));
  spaces[80] = 0;
  CHECK(strstr(output, spaces) && strstr(output, "Which branch"));
  return 0;
}

static int host_form_focus(int live_output) {
  int master, slave, commands[2], failed, status;
  struct form_screen screen;
  struct winsize size = {18, 72, 0, 0};
  pid_t process;
  CHECK(!openpty(&master, &slave, NULL, NULL, &size));
  CHECK(!pipe(commands));
  process = fork();
  CHECK(process >= 0);
  if (!process) {
    close(commands[1]);
    _exit(read_focused_forms(master, slave, commands[0], live_output));
  }
  close(slave);
  close(commands[0]);
  screen.master = master;
  screen.terminal = vterm_new(size.ws_row, size.ws_col);
  CHECK(screen.terminal);
  vterm_set_utf8(screen.terminal, 1);
  vterm_screen_enable_altscreen(vterm_obtain_screen(screen.terminal), 1);
  vterm_screen_reset(vterm_obtain_screen(screen.terminal), 1);
  failed = exercise_host_focus(&screen, commands[1], live_output);
  vterm_free(screen.terminal);
  if (failed) {
    close(commands[1]);
    close(master);
  }
  CHECK(waitpid(process, &status, 0) == process);
  if (!failed) {
    close(commands[1]);
    close(master);
  }
  CHECK(!failed && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  return 0;
}

struct suspended_focus {
  struct focus_host host;
  int slave, phase, failed;
};

static void suspend_before_focus(sl_t *editor, void *context) {
  struct suspended_focus *input = context;
  struct focus_host *host = &input->host;
  struct pollfd ready = {input->slave, POLLIN, 0};
  switch (input->phase++) {
  case 0:
    if (write(host->master, "abc", 3) == 3 && poll(&ready, 1, 1000) == 1 &&
        (ready.revents & POLLIN) && sl_form_focus(host->provider) == SL_OK &&
        sl_suspend(editor) == SL_OK)
      return;
    break;
  case 1:
    if (!host->responses && write(host->master, "lx", 2) == 2)
      return;
    break;
  case 2:
    if (host->responses == 1 && write(host->master, "\r", 1) == 1)
      return;
    break;
  }
  input->failed = 1;
  (void)sl_cancel(editor);
}

static int buffered_focus_after_suspend(void) {
  struct suspended_focus input = {0};
  struct winsize size = {24, 80, 0, 0};
  sl_config_t config;
  sl_t *editor;
  char *line;
  CHECK(!openpty(&input.host.master, &input.slave, NULL, NULL, &size));
  sl_config_init(&config);
  config.input_fd = config.output_fd = input.slave;
  editor = sl_create_with_config(&config);
  CHECK(editor);
  CHECK(sl_form_open(editor, &provider, focus_response, NULL, &input.host,
                     &input.host.provider) == SL_OK);
  CHECK(sl_set_idle_callback(editor, suspend_before_focus, &input) == SL_OK);
  CHECK(!sl_readline(editor, "> ") &&
        sl_last_readline_status(editor) == SL_READLINE_SUSPENDED);
  line = sl_readline(editor, "> ");
  CHECK(!input.failed && input.host.responses == 1 && line &&
        !strcmp(line, "abc"));
  sl_free_string(editor, line);
  sl_form_close(input.host.provider);
  sl_destroy(editor);
  close(input.host.master);
  close(input.slave);
  return 0;
}

static void check_draft_state(sl_t *editor, void *context) {
  static const struct {
    sl_form_draft_state_t state;
    const char *keys;
  } steps[] = {
      {SL_FORM_DRAFT_UNTOUCHED, "\033a\033[B"},
      {SL_FORM_DRAFT_UNTOUCHED, ""},
      {SL_FORM_DRAFT_UNTOUCHED, "x\033a"},
      {SL_FORM_DRAFT_PRESENT, "\033"},
      {SL_FORM_DRAFT_PRESENT, "\033ax"},
      {SL_FORM_DRAFT_UNTOUCHED, "\033[B\033[200~ac\033[201~\033[D\033a"},
      {SL_FORM_DRAFT_PRESENT, "\033a\025"},
      {SL_FORM_DRAFT_UNTOUCHED, "\033[200~ac\033[201~\033[D\033a"},
      {SL_FORM_DRAFT_PRESENT, ""},
      {SL_FORM_DRAFT_PRESENT, "\033ab\r"},
  };
  native_t *host = context;
  struct winsize size = {22, 76, 0, 0};
  sl_form_draft_state_t state;
  size_t phase = (size_t)host->phase++;
  const char *keys;

  if (phase >= sizeof(steps) / sizeof(*steps) || host->calls ||
      host->form->draft_state(host->form, &state) != SL_OK ||
      state != steps[phase].state ||
      (host->question &&
       (sl_form_draft_state(host->question, &state) != SL_OK ||
        state != SL_FORM_DRAFT_UNTOUCHED)))
    goto failed;
  if (phase == 0 && (sl_set_buffer(editor, "unsent") != SL_OK ||
                     sl_set_cursor(editor, 2) != SL_OK))
    goto failed;
  if (phase == 1) {
    struct form_screen screen = {host->master, vterm_new(24, 48)};
    int bad;
    if (!screen.terminal)
      goto failed;
    vterm_set_utf8(screen.terminal, 1);
    bad = expect_frame(&screen, "Enter send · Alt+D decline · Alt+C cancel",
                       NULL);
    vterm_free(screen.terminal);
    if (bad || ioctl(host->master, TIOCSWINSZ, &size))
      goto failed;
  }
  if (phase == 8) {
    sl_form_close(host->question);
    host->question = NULL;
  }
  keys = steps[phase].keys;
  if (!*keys ||
      write(host->master, keys, strlen(keys)) == (ssize_t)strlen(keys))
    return;
failed:
  fprintf(stderr, "form draft state phase %zu failed\n", phase);
  host->failed = 1;
  (void)sl_cancel(editor);
}

static int native_draft_state(void) {
  static const sl_form_action_t choices[] = {
      {"reply", "Send answer", SL_FORM_ANSWER},
      {"skip", "Skip", SL_FORM_DECLINE},
      {"stop", "Cancel", SL_FORM_CANCEL}};
  native_t host = {.expected_answer = "abc"};
  struct winsize size = {24, 48, 0, 0};
  sl_config_t config;
  sl_form_field_t field = preset_field;
  sl_form_request_t preset = preset_question;
  sl_form_draft_state_t state;
  char *line;
  int slave;
  CHECK(!openpty(&host.master, &slave, NULL, NULL, &size));
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  host.editor = sl_create_with_config(&config);
  CHECK(host.editor);
  field.initial = "Alpha";
  preset.fields = &field;
  preset.actions = choices;
  preset.action_count = sizeof(choices) / sizeof(*choices);
  CHECK(sl_form_open(host.editor, &preset, native_action, NULL, &host,
                     &host.form) == SL_OK);
  CHECK(sl_form_open(host.editor, &question, native_action, NULL, &host,
                     &host.question) == SL_OK);
  CHECK(sl_set_idle_callback(host.editor, check_draft_state, &host) == SL_OK);
  line = sl_readline(host.editor, "> ");
  CHECK(!host.failed && host.calls == 1 && line && !strcmp(line, "unsent"));
  CHECK(sl_form_draft_state(host.form, &state) == SL_OK &&
        state == SL_FORM_DRAFT_UNAVAILABLE);
  sl_free_string(host.editor, line);
  sl_form_close(host.form);
  sl_destroy(host.editor);
  close(host.master);
  close(slave);
  return 0;
}

int main(void) {
  int failures = form_input_boundary(WITHDRAW_IDLE);
  failures += search_paste_focus();
  failures += buffered_focus_after_suspend();
  failures += form_input_boundary(WITHDRAW_OPENER);
  failures += fixed_width_dialog_resize(1);
  failures += fixed_width_dialog_resize(0);
  failures += form_input_boundary(WITHDRAW_NEXT_FORM);
  failures += form_input_boundary(APPEND_WHILE_CYCLING);
  failures += form_input_boundary(SUSPEND_PASTE);
  failures += form_input_boundary(SUSPEND_PASTE_REACQUIRE);
  failures += form_input_boundary(CANCEL_PASTE_REACQUIRE);
  failures += form_input_boundary(SUSPEND_ESCAPE);
  failures += form_input_boundary(SUSPEND_CYCLE);
  failures += form_input_boundary(SUSPEND_REPLACED);
  failures += form_input_boundary(SUSPEND_PASTE_OPENER);
  failures += form_input_boundary(TIMEOUT_PASTE_OPENER);
  failures += form_input_boundary(CANCEL_PASTE_OPENER);
  failures += form_input_boundary(CANCEL_FORM_OPENER);
  failures += form_input_boundary(SUBMIT_FORM_OPENER);
  failures += form_input_boundary(CLOSE_FORM_OPENER);
  failures += form_input_boundary(SUBMIT_PASTE_OPENER);
  failures += form_input_boundary(SUSPEND_F9);
  failures += form_input_boundary(SUSPEND_PASTE_DELIMITER);
  failures += form_input_boundary(CANCEL_CHAT_PASTE);
  failures += form_input_boundary(CANCEL_CHAT_DELIMITER);
  failures += form_input_boundary(SUBMIT_CHAT_PASTE);
  failures += form_input_boundary(QUEUE_CHAT_PASTE);
  failures += form_input_boundary(WITHDRAW_BETWEEN_READS);
  failures += form_input_boundary(WITHDRAW_PASTE_BETWEEN_READS);
  failures += form_input_boundary(WITHDRAW_PASTE_TIMEOUT);
  return failures || web_forms() || native_draft_state() || native_forms(0) ||
         native_forms(1) || host_form_focus(1) || host_form_focus(0);
}
