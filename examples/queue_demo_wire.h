#ifndef SOFTLINE_QUEUE_DEMO_WIRE_H
#define SOFTLINE_QUEUE_DEMO_WIRE_H
#include "softline/softline.h"

/* Example-only bounded framing. This is not a Softline wire protocol/API. */
#define DEMO_OUT_MAX 16
#define DEMO_ITEM_MAX 64
#define DEMO_PROMPT_MAX (128u * 1024u)
/* A full accepted queue snapshot, with bounded per-entry metadata. */
#define DEMO_FRAME_MAX (DEMO_ITEM_MAX * (DEMO_PROMPT_MAX + 1024u) + 4096u)
#define DEMO_QUEUED_BYTES_MAX (DEMO_FRAME_MAX + 2u * DEMO_PROMPT_MAX)
#define DEMO_IMAGE_CHUNK_MAX 16384u
/* Private demo use of SET_INTENT.enabled for a browser's paused Send action. */
#define DEMO_SET_INTENT_IF_PAUSED 1
enum demo_message {
  DEMO_HELLO = 1,
  DEMO_REQUEST,
  DEMO_RESULT,
  DEMO_CHANGE,
  DEMO_PROMPT,
  DEMO_OUTPUT,
  DEMO_OUTPUT_END,
  DEMO_CANCEL,
  DEMO_RESPONSE_BEGIN,
  DEMO_SEGMENT_END,
  DEMO_MESSAGE,
  DEMO_NOTE,
  DEMO_SHELL,
  DEMO_QUIT,
  DEMO_IDLE,
  DEMO_SHELL_BEGIN,
  DEMO_PTY_OPEN,
  DEMO_PTY_READY,
  DEMO_PTY_DATA,
  DEMO_PTY_RESIZE,
  DEMO_PTY_EXIT, /* Exit code 0..255, or 256 when unavailable. */
  DEMO_IMAGE_BEGIN,
  DEMO_IMAGE_DATA,
  DEMO_IMAGE_END,
  DEMO_IMAGE_ABORT,
  DEMO_IMAGE_DONE,
  DEMO_IMAGE_READY,
  DEMO_IMAGE_RESULT,
  DEMO_TERMINAL_STATE, /* Text: conversation handoff count and prompt policy. */
  DEMO_FORM_RESULT,
  DEMO_FORM_SNAPSHOT,
  DEMO_FORM_ERROR,
  DEMO_CANCEL_RESULT
};
#ifdef SOFTLINE_CBOR_TCP
#include <softline/cbor.h>
#include <sys/uio.h>

#define DEMO_INLINE_FIELDS 12
#define DEMO_SEND_SPANS 16
typedef struct demo_field {
  c89cbor_type type;
  uint64_t value;
  const void *bytes;
} demo_field_t;
typedef struct demo_packet {
  demo_field_t fields[DEMO_INLINE_FIELDS], *heap;
  size_t count, capacity, offset, body_size;
  sl_queue_request_lease_t *lease;
  int failed;
} demo_packet_t;
typedef struct demo_link {
  int fd;
  unsigned char header[4];
  struct iovec send_spans[DEMO_SEND_SPANS];
  unsigned char send_headers[DEMO_SEND_SPANS][9];
  size_t send_count, send_pos, send_field;
  int send_borrowed, send_finished;
  c89cbor_encoder encoder;
  c89cbor_reader reader;
  unsigned char buffer[C89CBOR_CHUNK];
  size_t buffered, consumed, remaining, frame_size, string_read, item_count;
  int send_phase, read_phase, reading_string, writer_live, reader_live;
  demo_packet_t input;
  demo_packet_t output[DEMO_OUT_MAX];
  size_t count, queued_bytes, input_limit;
} demo_link_t;
void demo_packet_free(demo_packet_t *packet);
int demo_packet_done(const demo_packet_t *packet);
void demo_put_number(demo_packet_t *packet, unsigned long number);
void demo_put_string(demo_packet_t *packet, const char *text);
void demo_put_bytes(demo_packet_t *packet, const char *bytes, size_t length);
const char *demo_bytes(demo_packet_t *packet, size_t *length);
void demo_put_image_bytes(demo_packet_t *packet, const unsigned char *bytes,
                          size_t length);
const unsigned char *demo_image_bytes(demo_packet_t *packet, size_t *length);
unsigned long demo_number(demo_packet_t *packet);
const char *demo_string(demo_packet_t *packet);
void demo_put_request(demo_packet_t *packet, const sl_queue_request_t *request);
void demo_put_pinned_request(demo_packet_t *, sl_t *,
                             const sl_queue_request_t *);
void demo_get_request(demo_packet_t *packet, sl_queue_request_t *request);
void demo_put_result(demo_packet_t *packet, const sl_queue_result_t *result);
void demo_get_result(demo_packet_t *packet, sl_queue_result_t *result);
void demo_put_entry(demo_packet_t *packet, const sl_queue_entry_t *entry);
void demo_get_entry(demo_packet_t *packet, sl_queue_entry_t *entry);
void demo_put_change(demo_packet_t *packet, const sl_queue_change_t *change);
int demo_get_change(demo_packet_t *packet, sl_queue_change_t *change,
                    sl_queue_entry_t *entries, size_t capacity);
void demo_link_init(demo_link_t *link, int fd);
void demo_link_close(demo_link_t *link);
int demo_link_queue(demo_link_t *link, demo_packet_t *packet);
int demo_link_flush(demo_link_t *link);
/* Return one for a complete frame, zero for EAGAIN, minus one for loss/error.
 * Reads never fetch bytes belonging to a second frame. */
int demo_link_read(demo_link_t *link, demo_packet_t *packet);
int demo_nonblock(int fd);
#endif
#endif
