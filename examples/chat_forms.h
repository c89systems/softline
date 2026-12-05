#ifndef SOFTLINE_CHAT_FORMS_H
#define SOFTLINE_CHAT_FORMS_H

#include "web_chat.h"

typedef struct demo_forms demo_forms_t;
typedef int (*demo_form_reply_t)(void *context, const char *answer,
                                 const char *choice);
typedef int (*demo_form_notice_t)(void *context, const char *message);
typedef void (*demo_form_change_t)(void *context);
typedef struct demo_form_ref {
  unsigned long serial;
  size_t sample;
} demo_form_ref_t;

demo_forms_t *demo_forms_open(sl_t *editor, demo_web_chat_t *web, double now,
                              sl_form_question_renderer_t render_question,
                              demo_form_reply_t reply, void *context);
void demo_forms_close(demo_forms_t *demo);
int demo_forms_enabled(const demo_forms_t *demo);
double demo_forms_due(const demo_forms_t *demo);
void demo_forms_start(demo_forms_t *demo, double now);
int demo_forms_tick(demo_forms_t *demo, double now);
int demo_forms_command(demo_forms_t *demo, const char *text,
                       demo_form_notice_t notice);
/* A remote client displays the owner's pending set and forwards decisions. */
void demo_forms_remote(demo_forms_t *, sl_form_callback_t);
int demo_forms_sync(demo_forms_t *, const char *scope, const demo_form_ref_t *,
                    size_t);
void demo_forms_retry(demo_forms_t *, const char *id, const char *message);
void demo_forms_owner(demo_forms_t *, demo_form_change_t);
const char *demo_forms_scope(const demo_forms_t *);
size_t demo_forms_snapshot(const demo_forms_t *, demo_form_ref_t *);
int demo_forms_respond(demo_forms_t *, const sl_form_result_t *);

#endif
