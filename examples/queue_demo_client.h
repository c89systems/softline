#ifndef SOFTLINE_QUEUE_DEMO_CLIENT_H
#define SOFTLINE_QUEUE_DEMO_CLIENT_H
#include "softline/form.h"
#include "softline/softline.h"
typedef struct demo_client demo_client_t;
struct demo_packet;
/* Adapter-local notifications on the same owner-thread event callback as
 * content. Image notifications are deferred until the acquisition callback
 * returns. Only the host chooses status presentation. These are not wire
 * messages or Softline UI primitives. */
enum demo_connection_event {
  DEMO_DISCONNECTED = 100,
  DEMO_CONNECTING,
  DEMO_SYNCHRONIZING,
  DEMO_READY,
  DEMO_PAUSED,
  DEMO_IMAGE_STARTED,
  DEMO_IMAGE_STORING,
  DEMO_IMAGE_FINISHED,
  DEMO_IMAGE_FAILED
};
typedef int (*demo_event_fn)(void *context, int kind, const char *text);
typedef void (*demo_result_fn)(void *, const sl_queue_result_t *);
typedef void (*demo_cancel_result_fn)(void *, unsigned long, int);
void demo_client_results(demo_client_t *, demo_result_fn, demo_cancel_result_fn,
                         void *);
void demo_client_events(demo_client_t *client, demo_event_fn handler,
                        void *context);
void demo_client_form_events(demo_client_t *,
                             int (*)(void *, int, struct demo_packet *));
int demo_client_form_result(demo_client_t *, const sl_form_result_t *);
void demo_client_options(demo_client_t *client, unsigned int delay_us,
                         int approvals, unsigned int interval_ms,
                         unsigned int seed);
int demo_client_idle(demo_client_t *client);
void demo_client_pause(demo_client_t *client);
int demo_client_shell_begin(demo_client_t *client);
int demo_client_terminal(demo_client_t *client, sl_t *editor, int *exit_status);
int demo_client_service(demo_client_t *client, int timeout_ms);
demo_client_t *demo_client_create(const char *host, unsigned short port);
const sl_queue_backend_t *demo_client_backend(demo_client_t *client);
int demo_client_attach(demo_client_t *client, sl_t *editor);
/* Register image handover before creating the editor. Uses the same bounded
 * connection as the queue, without saving image bytes on the frontend. */
int demo_client_image_config(demo_client_t *client, sl_config_t *config);
/* The same upload adapter for independent browser/editor sources. */
int demo_client_image_event(demo_client_t *, sl_t *,
                            const sl_image_paste_event_t *);
/* Explicit reconnect resolves original request identities; it never reoffers.
 */
int demo_client_reconnect(demo_client_t *client);
int demo_client_cancel(demo_client_t *client, const char *generation,
                       unsigned long token);
void demo_client_destroy(demo_client_t *client);
#endif
