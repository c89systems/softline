#define _POSIX_C_SOURCE 200809L
#include "chat_forms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct example_form {
  demo_forms_t *demo;
  sl_form_t *view;
  sl_form_request_t request;
  unsigned long serial;
  size_t sample;
  char id[64];
  int completed, responding;
};

struct demo_forms {
  sl_t *editor;
  demo_web_chat_t *web;
  sl_form_question_renderer_t render_question;
  demo_form_reply_t reply;
  demo_form_change_t change;
  sl_form_callback_t forward;
  void *context;
  struct example_form forms[DEMO_FORM_COUNT];
  unsigned long serial;
  unsigned int seed;
  char scope[25];
  int automatic;
  double due;
};

static const char branch_question[] =
    "Which branch should we target for the release?\n\n"
    "I need the branch name before I can pin the source tree for the final "
    "build.\n\n"
    "The maintenance branch already contains the packaging fix. If we use "
    "`trunk`, I'll include the fix and rerun the checks.";
static const sl_form_field_t branch_answer[] = {
    {"answer", "Branch", SL_FORM_TEXT, 1, NULL, NULL, 0}};
static const sl_form_option_t branches[] = {
    {"trunk", "Use trunk and apply the packaging fix before running the "
              "release checks on Linux and macOS."},
    {"maintenance", "Use the maintenance branch so we can ship the existing "
                    "fix without including newer changes."}};
static const sl_form_field_t branch_choice[] = {
    {"answer", "Branch", SL_FORM_TEXT, 1, NULL, branches, 2}};
static const sl_form_action_t answer_choices[] = {
    {"answer", "Send answer", SL_FORM_ANSWER},
    {"cancel", "Cancel", SL_FORM_CANCEL}};
static const sl_form_action_t send_choices[] = {
    {"accept", "Approve send", SL_FORM_COLLECT},
    {"decline", "Decline", SL_FORM_DECLINE},
    {"cancel", "Cancel", SL_FORM_CANCEL}};
static const sl_form_action_t yes_no[] = {{"yes", "Yes", SL_FORM_COLLECT},
                                          {"no", "No", SL_FORM_DECLINE}};
static const sl_form_option_t platforms[] = {
    {"linux", "Linux"}, {"macos", "macOS"}, {"other", "Other"}};
static const sl_form_field_t dry_run_fields[] = {
    {"name", "Run name", SL_FORM_TEXT, 1, "Smoke check", NULL, 0},
    {"workers", "Workers", SL_FORM_INTEGER, 1, "2", NULL, 0},
    {"delay", "Delay (seconds)", SL_FORM_NUMBER, 0, "0.5", NULL, 0},
    {"verbose", "Verbose output", SL_FORM_BOOLEAN, 0, "false", NULL, 0},
    {"primary", "Primary platform", SL_FORM_SELECT, 1, "linux", platforms, 3},
    {"also", "Also check", SL_FORM_MULTI_SELECT, 0, "macos", platforms, 3}};
static const sl_form_request_t samples[] = {
    {NULL, "Nordhamn (demo)",
     "To: review@example.com\nSubject: Friday handover\n\n"
     "Here is the handover draft for Friday. Please review the agenda before "
     "the meeting.\n\nAttachment: agenda.pdf (24 KiB, application/pdf)\n\n"
     "This is a preview. The demo does not send mail.",
     NULL, 0, send_choices, 3},
    {NULL, "Chat (demo)", branch_question, branch_answer, 1, answer_choices, 2},
    {NULL, "Build service (demo)", "Configure a simulated verification run.",
     dry_run_fields, 6, NULL, 0},
    {NULL, "Build service (demo)", "Run the simulated check again?", NULL, 0,
     yes_no, 2},
    {NULL, "Chat (demo)", "Which branch should we target for the release?",
     branch_choice, 1, answer_choices, 2}};

static int form_reply(void *context, const sl_form_result_t *result) {
  struct example_form *form = context;
  demo_forms_t *demo = form->demo;
  char *answer = NULL;
  int status;
  if (!form->request.id || form->completed || strcmp(form->id, result->id))
    return SL_ERROR_CONFLICT;
  if (form->request.actions == answer_choices && result->count) {
    char *formatted;
    status = sl_format_answer_prompt(form->request.message,
                                     result->values[0].text, &formatted);
    if (status != SL_OK)
      return status;
    answer = sl_prepare_prompt(demo->editor, formatted);
    sl_free_string(NULL, formatted);
    if (!answer)
      return SL_ERROR_NOMEM;
  }
  status = demo->reply(demo->context, answer, result->action);
  sl_free_string(demo->editor, answer);
  if (status == SL_OK) {
    form->completed = 1;
    demo_web_dismiss_form(demo->web, (size_t)(form - demo->forms));
    if (demo->change)
      demo->change(demo->context);
  }
  return status;
}

static int forward_reply(struct example_form *form,
                         const sl_form_result_t *result) {
  int status;
  if (form->responding)
    return SL_ERROR_NOT_READY;
  status = form->demo->forward(form->demo->context, result);
  form->responding = status == SL_OK;
  return status;
}

static int terminal_form_reply(void *context, const sl_form_result_t *result) {
  struct example_form *form = context;
  if (!form->demo->forward)
    return form_reply(form, result);
  (void)forward_reply(form, result);
  (void)sl_form_set_error(form->view, NULL,
                          form->responding
                              ? "Sending response..."
                              : "Queue owner unavailable. Try again.");
  /* The owner's next snapshot removes the request after accepting it. */
  return SL_ERROR_NOT_READY;
}

static int web_form_reply(void *context, const sl_form_result_t *result) {
  struct example_form *form = context;
  int status;
  if (form->demo->forward)
    return forward_reply(form, result);
  status = form_reply(form, result);
  if (status == SL_OK) {
    sl_form_close(form->view);
    form->view = NULL;
  }
  return status;
}

static int render_question(void *context, const char *markdown, int width,
                           sl_form_question_sink_t write, void *sink_context) {
  struct example_form *form = context;
  return form->demo->render_question(form->demo->context, markdown, width,
                                     write, sink_context);
}

static int show_form(demo_forms_t *demo, unsigned long serial, size_t variant) {
  struct example_form *form;
  size_t slot;
  int status = SL_OK;
  for (slot = 0; slot < DEMO_FORM_COUNT && demo->forms[slot].request.id; ++slot)
    ;
  if (slot == DEMO_FORM_COUNT)
    return SL_ERROR_NOT_READY;
  form = &demo->forms[slot];
  form->demo = demo;
  form->serial = serial;
  form->sample = variant;
  form->request = samples[variant];
  if (*demo->scope)
    (void)snprintf(form->id, sizeof(form->id), "chat-form-%s-%lu", demo->scope,
                   serial);
  else
    (void)snprintf(form->id, sizeof(form->id), "chat-form-%lu", serial);
  form->request.id = form->id;
  if (demo->render_question)
    status = sl_form_open(demo->editor, &form->request, terminal_form_reply,
                          render_question, form, &form->view);
  if (status != SL_OK) {
    form->request.id = NULL;
    return status;
  }
  demo_web_form(demo->web, slot, &form->request, web_form_reply, form);
  return SL_OK;
}

static int publish(demo_forms_t *demo, size_t variant) {
  int status = show_form(demo, demo->serial + 1, variant);
  if (status == SL_OK) {
    ++demo->serial;
    if (demo->change)
      demo->change(demo->context);
  }
  return status;
}

static size_t random_form(demo_forms_t *demo) {
  return (size_t)rand_r(&demo->seed) % (sizeof(samples) / sizeof(*samples));
}

static double random_due(demo_forms_t *demo, double now) {
  return now + 10.0 + (double)(rand_r(&demo->seed) % 10001) / 1000.0;
}

demo_forms_t *demo_forms_open(sl_t *editor, demo_web_chat_t *web, double now,
                              sl_form_question_renderer_t renderer,
                              demo_form_reply_t reply, void *context) {
  const char *setting = getenv("SOFTLINE_CHAT_FORM_DEMO");
  demo_forms_t *demo = calloc(1, sizeof(*demo));
  if (!demo)
    return NULL;
  demo->editor = editor;
  demo->web = web;
  demo->render_question = renderer;
  demo->reply = reply;
  demo->context = context;
  demo->automatic = setting && !strcmp(setting, "1");
  demo->seed = (unsigned int)time(NULL) ^ (unsigned int)getpid();
  if (!web)
    demo_forms_start(demo, now);
  return demo;
}

void demo_forms_close(demo_forms_t *demo) {
  size_t slot;
  if (!demo)
    return;
  for (slot = 0; slot < DEMO_FORM_COUNT; ++slot) {
    demo_web_dismiss_form(demo->web, slot);
    sl_form_close(demo->forms[slot].view);
  }
  free(demo);
}

void demo_forms_remote(demo_forms_t *demo, sl_form_callback_t forward) {
  demo->automatic = 0;
  demo->forward = forward;
}

void demo_forms_owner(demo_forms_t *demo, demo_form_change_t change) {
  struct timespec now;
  if (clock_gettime(CLOCK_REALTIME, &now)) {
    now.tv_sec = time(NULL);
    now.tv_nsec = 0;
  }
  (void)snprintf(demo->scope, sizeof(demo->scope), "%08x%08x%08x",
                 (unsigned int)now.tv_sec, (unsigned int)now.tv_nsec,
                 (unsigned int)getpid());
  demo->change = change;
  demo->due = 0;
}

const char *demo_forms_scope(const demo_forms_t *demo) { return demo->scope; }

size_t demo_forms_snapshot(const demo_forms_t *demo, demo_form_ref_t *refs) {
  size_t slot, count = 0;
  for (slot = 0; slot < DEMO_FORM_COUNT; ++slot) {
    const struct example_form *form = &demo->forms[slot];
    size_t i = count;
    if (!form->request.id || form->completed)
      continue;
    while (i && refs[i - 1].serial > form->serial) {
      refs[i] = refs[i - 1];
      --i;
    }
    refs[i].serial = form->serial;
    refs[i].sample = form->sample;
    ++count;
  }
  return count;
}

int demo_forms_sync(demo_forms_t *demo, const char *scope,
                    const demo_form_ref_t *refs, size_t count) {
  size_t slot, i;
  unsigned int present = 0;
  int same_scope = scope && !strcmp(demo->scope, scope);
  if (count > DEMO_FORM_COUNT || (!scope && count) ||
      (scope && (strlen(scope) != sizeof(demo->scope) - 1 ||
                 strspn(scope, "0123456789abcdef") != sizeof(demo->scope) - 1)))
    return SL_ERROR_INVALID;
  for (i = 0; i < count; ++i)
    if (!refs[i].serial || (i && refs[i].serial <= refs[i - 1].serial) ||
        refs[i].sample >= sizeof(samples) / sizeof(*samples))
      return SL_ERROR_INVALID;
  for (slot = 0; slot < DEMO_FORM_COUNT; ++slot) {
    struct example_form *form = &demo->forms[slot];
    if (!form->request.id)
      continue;
    for (i = 0; i < count && refs[i].serial != form->serial; ++i)
      ;
    if (same_scope && i < count && refs[i].sample == form->sample) {
      present |= 1u << i;
      continue;
    }
    demo_web_dismiss_form(demo->web, slot);
    sl_form_close(form->view);
    memset(form, 0, sizeof(*form));
  }
  if (scope)
    memcpy(demo->scope, scope, sizeof(demo->scope));
  for (i = 0; i < count; ++i)
    if (!(present & (1u << i))) {
      int status = show_form(demo, refs[i].serial, refs[i].sample);
      if (status != SL_OK)
        return status;
    }
  return SL_OK;
}

static struct example_form *find_form(demo_forms_t *demo, const char *id) {
  size_t slot;
  for (slot = 0; slot < DEMO_FORM_COUNT; ++slot) {
    struct example_form *form = &demo->forms[slot];
    if (form->request.id && !form->completed && !strcmp(form->id, id))
      return form;
  }
  return NULL;
}

void demo_forms_retry(demo_forms_t *demo, const char *id, const char *message) {
  struct example_form *form = find_form(demo, id);
  if (!form)
    return;
  form->responding = 0;
  (void)sl_form_set_error(form->view, NULL, message);
  demo_web_form_error(demo->web, (size_t)(form - demo->forms), message);
}

int demo_forms_respond(demo_forms_t *demo, const sl_form_result_t *decision) {
  sl_www_field_t fields[SL_WWW_FIELDS_MAX];
  char names[SL_FORM_FIELDS_MAX][65];
  sl_www_request_t request;
  sl_form_result_t result;
  struct example_form *form = find_form(demo, decision->id);
  size_t i;
  if (!form)
    return SL_ERROR_CONFLICT;
  memset(fields, 0, sizeof(fields));
  fields[0].name = "action";
  fields[0].value = "form_result";
  fields[1].name = "id";
  fields[1].value = decision->id;
  fields[2].name = "choice";
  fields[2].value = decision->action;
  for (i = 0; i < decision->count; ++i) {
    const sl_form_value_t *value = &decision->values[i];
    if (strlen(value->field) > sizeof(names[i]) - 3)
      return SL_ERROR_INVALID;
    (void)snprintf(names[i], sizeof(names[i]), "f_%s", value->field);
    fields[3 + i].name = names[i];
    fields[3 + i].value = value->text;
  }
  memset(&request, 0, sizeof(request));
  request.fields = fields;
  request.count = 3 + decision->count;
  if (sl_www_form_result(&request, &form->request, &result) != SL_OK)
    return SL_ERROR_INVALID;
  return form_reply(form, &result);
}

int demo_forms_enabled(const demo_forms_t *demo) {
  return demo && demo->automatic;
}

double demo_forms_due(const demo_forms_t *demo) {
  return demo_forms_enabled(demo) ? demo->due : 0;
}

void demo_forms_start(demo_forms_t *demo, double now) {
  if (demo_forms_enabled(demo) && !demo->due)
    demo->due = random_due(demo, now);
}

int demo_forms_tick(demo_forms_t *demo, double now) {
  size_t slot;
  int status;
  if (!demo)
    return SL_OK;
  for (slot = 0; slot < DEMO_FORM_COUNT; ++slot) {
    struct example_form *form = &demo->forms[slot];
    if (!form->completed)
      continue;
    sl_form_close(form->view);
    memset(form, 0, sizeof(*form));
  }
  if (!demo_forms_due(demo) || now < demo->due)
    return SL_OK;
  status = publish(demo, random_form(demo));
  demo->due = status == SL_ERROR_NOT_READY ? now + 1.0 : random_due(demo, now);
  return status == SL_ERROR_NOT_READY ? SL_OK : status;
}

int demo_forms_command(demo_forms_t *demo, const char *text,
                       demo_form_notice_t notice) {
  size_t variant;
  if (!demo)
    return SL_ERROR_UNSUPPORTED;
  if (!strcmp(text, "/form"))
    variant = random_form(demo);
  else if (!strcmp(text, "/form approval"))
    variant = 0;
  else if (!strcmp(text, "/form question"))
    variant = 1;
  else if (!strcmp(text, "/form fields"))
    variant = 2;
  else if (!strcmp(text, "/form yes-no"))
    variant = 3;
  else if (!strcmp(text, "/form choice"))
    variant = 4;
  else
    return notice(demo->context,
                  "Usage: /form [approval|question|choice|fields|yes-no]");
  return publish(demo, variant) == SL_OK
             ? SL_OK
             : notice(demo->context, "A form cannot open right now.");
}
