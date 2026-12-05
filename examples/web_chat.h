#ifndef SOFTLINE_WEB_CHAT_H
#define SOFTLINE_WEB_CHAT_H
#include "www_mock.h"
typedef struct demo_web_chat demo_web_chat_t;
#define DEMO_FORM_COUNT 4u
/* Local Edit → Send committed the edit but could not start the response. */
#define DEMO_WEB_EDIT_SAVED 1
/* The remote response owner will report the Stop outcome. */
#define DEMO_WEB_CANCEL_PENDING 2
typedef struct demo_web_ops {
  /* A nonzero backend request defers the browser acknowledgement until the
   * editor mirror reports its actual outcome. Local admission leaves zero. */
  int (*submit)(void *, const char *, int steer, sl_queue_request_id_t *);
  int (*control)(void *, const char *action, const char *id,
                 const char *revision, sl_queue_request_id_t *);
  int (*cancel)(void *, const char *generation, unsigned long token);
  /* Optimistic replacement. Remote adapters acquire/release an edit token
   * during save; token==NULL begins, non-NULL commits the same identity.
   * With a token and text==NULL, abort the acquired hold. Explicit promotion
   * releases only this entry's stop and preserves any approval hold. */
  int (*edit)(void *, const char *id, const char *revision, const char *text,
              const char *token, sl_prompt_queue_mode_t, int promote,
              sl_queue_request_id_t *);
  int (*image)(void *, sl_t *source, const sl_image_paste_event_t *);
  void (*snapshot)(void *, demo_web_chat_t *);
  int terminal;
  const char *terminal_unlock_command;
} demo_web_ops_t;
/* NULL with enabled=0 is normal. errno is set on configuration/listen failure.
 * SOFTLINE_WEB defaults off; SOFTLINE_WEB_PORT defaults to the caller's port.
 */
demo_web_chat_t *demo_web_open(sl_t *, const demo_web_ops_t *, void *,
                               unsigned short default_port, int *enabled);
void demo_web_close(demo_web_chat_t *);
int demo_web_tick(demo_web_chat_t *);
int demo_web_simulate_prompt(demo_web_chat_t *, const char *,
                             const sl_prompt_simulation_options_t *);
/* The host dismisses the request when its callback accepts a response. */
void demo_web_form(demo_web_chat_t *, size_t, const sl_form_request_t *,
                   sl_form_callback_t, void *);
void demo_web_dismiss_form(demo_web_chat_t *, size_t);
void demo_web_form_error(demo_web_chat_t *, size_t, const char *);
void demo_web_result(demo_web_chat_t *, const sl_queue_result_t *);
void demo_web_cancel_result(demo_web_chat_t *, unsigned long token,
                            const char *error);
void demo_web_cancel_disconnected(demo_web_chat_t *);
int demo_web_timeout(demo_web_chat_t *, int timeout_ms);
unsigned short demo_web_port(demo_web_chat_t *);
demo_www_t *demo_web_listener(demo_web_chat_t *);
void demo_web_queue(demo_web_chat_t *);
void demo_web_queue_begin(demo_web_chat_t *);
void demo_web_queue_entry(demo_web_chat_t *, const char *id,
                          const char *revision, const char *text, int steer,
                          int held, int stopped);
void demo_web_queue_end(demo_web_chat_t *);
void demo_web_status(demo_web_chat_t *, const char *, int busy,
                     const char *generation);
/* Feed the same raw source bytes as the ANSI renderer, never ANSI output. */
void demo_web_message(demo_web_chat_t *, const char *role, const char *text);
void demo_web_response(demo_web_chat_t *, const void *, size_t);
void demo_web_response_end(demo_web_chat_t *);
#endif
