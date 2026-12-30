#include "remote_chat_owner.h"
#include "terminal_pause.h"
#include "vte_test.h"

struct chat {
  struct screen screen;
  pid_t child, worker;
};
static struct snapshot frame(struct chat *c, char *buffer) {
  /* This regression observes physical rows through the hardware cursor. */
  return snapshot(&c->screen, 0, buffer);
}
static struct snapshot visible_frame(struct chat *c, char *buffer) {
  struct snapshot result;
  long first = (long)v.adjustment_value(v.adjustment(c->screen.terminal));
  char *text = v.text(c->screen.terminal, first, 0,
                      first + v.rows(c->screen.terminal) - 1,
                      v.columns(c->screen.terminal), NULL, NULL, NULL);
  result.text = buffer;
  result.text[0] = 0;
  v.cursor(c->screen.terminal, &result.column, &result.row);
  if (text) {
    snprintf(result.text, SNAPSHOT_CAP, "%s", text);
    v.free(text);
  }
  return result;
}
static const char *last_row(const char *text) {
  const char *line = text, *at;
  for (at = text; *at; ++at)
    if (*at == '\n' && at[1])
      line = at + 1;
  return line;
}
static int idle(const struct snapshot *s) {
  return !strstr(s->text, "Thinking") && !strstr(s->text, "Reasoning");
}
static int wait_frame(struct chat *c, const char *marker, const char *prompt,
                      int complete, double timeout) {
  double deadline = now() + timeout;
  do {
    struct snapshot s = frame(c, frames->probe);
    const char *tail = last_row(s.text);
    if ((!marker || strstr(s.text, marker)) &&
        (!prompt || !strcmp(tail, prompt)) &&
        (complete == 0 || (complete > 0 ? idle(&s) : !idle(&s))))
      return 0;
    pump_once();
  } while (now() < deadline);
  fprintf(stderr, "Chat frame did not settle: %s\n",
          marker   ? marker
          : prompt ? prompt
                   : "requested busy/idle state");
  return 1;
}
static int wait_bottom_prompt(struct chat *c, const char *prompt) {
  double deadline = now() + 2;
  do {
    struct snapshot s = frame(c, frames->probe);
    long first = (long)v.adjustment_value(v.adjustment(c->screen.terminal));
    if (s.row == first + v.rows(c->screen.terminal) - 1 &&
        !strcmp(last_row(s.text), prompt))
      return 0;
    pump_once();
  } while (now() < deadline);
  fprintf(stderr, "Resized chat did not render its prompt at the bottom\n");
  return 1;
}
static int wait_visible(struct chat *c, const char *marker) {
  double deadline = now() + 2;
  do {
    struct snapshot s = visible_frame(c, frames->probe);
    if (strstr(s.text, marker))
      return 0;
    pump_once();
  } while (now() < deadline);
  return 1;
}
/* Wait for the shortcuts to reach the new right margin. The old frame
 * can still be visible after GTK has resized the terminal. */
static int wait_dialog_width(struct chat *c, int columns) {
  double deadline = now() + 2;
  do {
    long first = (long)v.adjustment_value(v.adjustment(c->screen.terminal));
    long row;
    for (row = first; row < first + v.rows(c->screen.terminal); ++row) {
      char *text = v.text(c->screen.terminal, row, columns - 10, row, columns,
                          NULL, NULL, NULL);
      int found = text && !strncmp(text, "Esc chat", 8);
      if (text)
        v.free(text);
      if (found)
        return 0;
    }
    pump_once();
  } while (now() < deadline);
  return 1;
}

static int wait_column(struct chat *c, long column) {
  double deadline = now() + 2;
  do {
    struct snapshot s = frame(c, frames->probe);
    if (s.column == column)
      return 0;
    pump_once();
  } while (now() < deadline);
  return 1;
}
static int drain(void *context) {
  struct chat *c = (struct chat *)context;
  int status;
  pid_t event;
  pump_once();
  event = waitpid(c->child, &status, WNOHANG);
  if (event == c->child) {
    c->child = -1;
    return 1;
  }
  return event < 0;
}
static int pause_producer(struct chat *c) {
  if (!remote_owner)
    return pause_worker(c->child, drain, c, &c->worker);
  if (kill(remote_owner_pid, SIGUSR1))
    return 1;
  c->worker = remote_owner_pid;
  return drain(c);
}
static int resume_producer(struct chat *c) {
  return kill(c->worker, remote_owner ? SIGUSR2 : SIGCONT);
}
static void close_chat(struct chat *c) {
  int status;
  if (c->worker > 0)
    resume_producer(c);
  if (c->child > 0) {
    kill(-c->child, SIGTERM);
    kill(c->child, SIGCONT);
    waitpid(c->child, &status, 0);
  }
  v.destroy(c->screen.window);
  stop_remote_owner();
  pump();
}
static int start_chat_with_scrollback(struct chat *c, const char *example,
                                      const char *theme, int height, int delay,
                                      int prior_rows) {
  struct winsize size;
  void *pty;
  int master, slave, index;
  char prior[4096], milliseconds[32];
  size_t used = 0;
  c->child = c->worker = -1;
  if (start_remote_owner())
    return 1;
  if (remote_owner && getenv("SOFTLINE_CHAT_TEST_OFFLINE"))
    stop_remote_owner();
  c->screen = create();
  resize(&c->screen, 97, height);
  for (index = 0; index < prior_rows; ++index)
    used += (size_t)snprintf(prior + used, sizeof(prior) - used,
                             "existing terminal row %03d\r\n", index);
  v.feed(c->screen.terminal, prior, (long)used);
  pump();
  memset(&size, 0, sizeof(size));
  size.ws_col = 97;
  size.ws_row = (unsigned short)height;
  if (openpty(&master, &slave, NULL, NULL, &size))
    return 1;
  pty = v.pty(master, NULL, NULL);
  if (!pty) {
    close(master);
    close(slave);
    return 1;
  }
  v.set_pty(c->screen.terminal, pty);
  v.unref(pty);
  snprintf(milliseconds, sizeof(milliseconds), "%d", delay);
  c->child = fork();
  if (c->child == 0) {
    close(master);
    setsid();
    ioctl(slave, TIOCSCTTY, 0);
    dup2(slave, 0);
    dup2(slave, 1);
    dup2(slave, 2);
    if (slave > 2)
      close(slave);
    setenv("TERM", "xterm-256color", 1);
    setenv("SOFTLINE_CHAT_CHAR_MS", milliseconds, 1);
    setenv("SOFTLINE_PROMPT_THEME", theme, 1);
    if (remote_owner)
      execl(example, example, "127.0.0.1", remote_owner_port, (char *)NULL);
    else
      execl(example, example, (char *)NULL);
    _exit(127);
  }
  close(slave);
  return c->child < 0 || wait_frame(c, NULL, "> \n", 0, 8);
}
static int start_chat(struct chat *c, const char *example, const char *theme,
                      int height, int delay) {
  return start_chat_with_scrollback(c, example, theme, height, delay, 100);
}
static void send_input(struct chat *c, const char *bytes) {
  v.send(c->screen.terminal, bytes, (long)strlen(bytes));
}
static void settle(double seconds) {
  double deadline = now() + seconds;
  do {
    pump_once();
  } while (now() < deadline);
}
static int window_resize(struct chat *c, int columns, int rows) {
  double deadline = now() + 5;
  int x = v.width(c->screen.terminal) +
          (columns - (int)v.columns(c->screen.terminal)) *
              (int)v.char_width(c->screen.terminal);
  int y =
      v.height(c->screen.terminal) + (rows - (int)v.rows(c->screen.terminal)) *
                                         (int)v.char_height(c->screen.terminal);
  v.resize(c->screen.window, x, y);
  do {
    pump_once();
  } while ((v.columns(c->screen.terminal) != columns ||
            v.rows(c->screen.terminal) != rows) &&
           now() < deadline);
  return v.columns(c->screen.terminal) != columns ||
         v.rows(c->screen.terminal) != rows;
}
static int coordinated_resize(struct chat *c, int columns, int rows,
                              int worker_already_paused) {
  int failed;
  if (!worker_already_paused && pause_producer(c))
    return 1;
  if (pause_editor(c->child, drain, c)) {
    if (c->worker > 0)
      resume_producer(c);
    c->worker = -1;
    return 1;
  }
  failed = window_resize(c, columns, rows);
  kill(c->child, SIGCONT);
  if (!worker_already_paused && c->worker > 0) {
    resume_producer(c);
    c->worker = -1;
  }
  return failed;
}
static int transcript_part(const struct snapshot *s, char *result) {
  const char *begin = strstr(s->text, "> p[oj\n"), *line, *last = NULL;
  if (!begin)
    return 1;
  for (line = begin; *line;) {
    const char *end = strchr(line, '\n');
    if (!strncmp(line, "+ streaming demo", 16))
      last = line;
    if (!end)
      break;
    line = end + 1;
  }
  if (!last)
    return 1;
  memcpy(result, begin, (size_t)(last - begin));
  result[last - begin] = 0;
  return 0;
}
static int row_distance(const char *text, const char *first,
                        const char *second) {
  const char *a = strstr(text, first),
             *b = *second ? strstr(text, second) : text + strlen(text);
  int count = 0;
  if (!a || !b || b < a)
    return -1;
  while (a < b)
    if (*a++ == '\n')
      ++count;
  return count;
}
static void compact(const char *text, char *result) {
  while (*text) {
    if (*text != ' ' && *text != '\t' && *text != '\n' && *text != '\r')
      *result++ = *text;
    ++text;
  }
  *result = 0;
}
#define REQUIRE(cnd)                                                           \
  do {                                                                         \
    if (!(cnd)) {                                                              \
      struct snapshot s = transcript(&c.screen, frames->diagnostic);           \
      fprintf(stderr, "Chat VTE assertion: %s\n%s\n", #cnd, s.text);           \
      failed = 1;                                                              \
      goto cleanup;                                                            \
    }                                                                          \
  } while (0)
static int submit(struct chat *c, const char *message, const char *ending) {
  send_input(c, message);
  send_input(c, "\r");
  return wait_frame(c, ending, "> \n", 1, 8);
}
/* Observe the actual terminal cells: earlier redraws in the byte transcript
 * must not make a vanished approval or a discarded edit look present. */
static int approval_case(const char *example, const char *kind) {
  struct chat c;
  struct snapshot s;
  const char *panel;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_MS", "100", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 10) == 0);
  if (!strcmp(kind, "empty") || !strcmp(kind, "discard")) {
    send_input(&c, "start-response\r");
    REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", -1, 2) == 0);
    send_input(&c, "\033a");
    REQUIRE(wait_visible(&c, "Alt-Y approve / Alt-N reject") == 0);
    send_input(&c, "\033e");
    REQUIRE(wait_frame(&c, "H editing: approval required", NULL, -1, 2) == 0);
    if (!strcmp(kind, "discard")) {
      REQUIRE(wait_visible(&c, "Alt-N discard") == 0);
      send_input(&c, "\033n");
    } else
      send_input(&c, "\025\r");
    REQUIRE(wait_frame(&c, "A 3 awaiting approval / Alt-A focus", "> \n", -1,
                       2) == 0);
    s = frame(&c, frames->observed[0]);
    REQUIRE(!strstr(s.text, "Demo queued request #1:"));
    REQUIRE(strstr(s.text, "  Demo steering request #2:"));
    REQUIRE(wait_frame(&c, "Try another prompt.", "> \n", 1, 3) == 0);
    send_input(&c, "\033a");
    REQUIRE(wait_visible(&c, "Alt-Y approve / Alt-N reject") == 0);
    send_input(&c, "\033n");
    /* The demo can replenish the backlog while the response finishes. Check
     * the next FIFO head rather than assuming no new requests arrived. */
    REQUIRE(wait_frame(&c, "  Demo queued request #3:", "> \n", 1, 2) == 0);
    s = frame(&c, frames->observed[0]);
    REQUIRE(strstr(s.text, "Alt-E edit / Queued:"));
    REQUIRE(strstr(s.text, "  Demo queued request #3:"));
  } else if (!strcmp(kind, "queue")) {
    send_input(&c, "start-response\r");
    REQUIRE(wait_frame(&c, "> start-response", "> \n", -1, 2) == 0);
    REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", -1, 2) == 0);
    send_input(&c, "ordinary-queued\r");
    REQUIRE(wait_frame(&c, "ordinary-queued", "> \n", -1, 2) == 0);
    send_input(&c, "second-queued\r");
    REQUIRE(wait_frame(&c, "Q 6. second-queued", "> \n", -1, 2) == 0);
    s = frame(&c, frames->observed[0]);
    REQUIRE(strstr(s.text, "Q 5. ordinary-queued\n"));
    REQUIRE(strstr(s.text, "Q 6. second-queued\n"));
    REQUIRE(strstr(s.text, "  Demo queued request #1:"));
    REQUIRE(strstr(s.text, "A 4 awaiting approval / Alt-A focus"));
    REQUIRE(row_distance(s.text, "Q 5. ordinary-queued",
                         "Q 6. second-queued") == 1);
    REQUIRE(row_distance(s.text, "Q 6. second-queued",
                         "A 4 awaiting approval") == 1);
    REQUIRE(row_distance(s.text, "  Demo queued request #1:", "Reasoning...") ==
            1);
    REQUIRE(row_distance(s.text, "Reasoning...", "streaming demo") == 1);
    send_input(&c, "\033a");
    REQUIRE(wait_frame(&c, "Alt-Y approve", NULL, 0, 2) == 0);
    s = visible_frame(&c, frames->observed[0]);
    REQUIRE(strstr(s.text, "Q 5. ordinary-queued\n"));
    REQUIRE(strstr(s.text, "Q 6. second-queued\n"));
    REQUIRE(row_distance(s.text, "  Demo queued request #1:", "Reasoning...") ==
            1);
    REQUIRE(row_distance(s.text, "Reasoning...", "streaming demo") == 1);
    REQUIRE(strstr(strstr(s.text, "streaming demo"), "\n>"));
  } else {
    REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", 0, 2) == 0);
    if (!strcmp(kind, "idle")) {
      const char *blank;
      s = frame(&c, frames->observed[0]);
      REQUIRE(row_distance(s.text, "  Demo queued request #1:",
                           "+ streaming demo") == 2);
      blank = strchr(strstr(s.text, "  Demo queued request #1:"), '\n') + 1;
      while (*blank == ' ')
        ++blank;
      REQUIRE(*blank == '\n');
    } else if (!strcmp(kind, "typing")) {
      send_input(&c, "draft");
      REQUIRE(wait_frame(&c, NULL, "> draft\n", 0, 2) == 0);
      s = frame(&c, frames->observed[0]);
      REQUIRE(strstr(s.text, "A 4 awaiting approval / Alt-A focus"));
      REQUIRE(strstr(s.text, "  Demo queued request #1:"));
      REQUIRE(s.column == 7);
      send_input(&c, "\002\002");
      REQUIRE(wait_column(&c, 5) == 0);
      send_input(&c, "\033a");
      REQUIRE(wait_frame(&c, "x choose", NULL, 0, 2) == 0);
      REQUIRE(coordinated_resize(&c, 89, 24, 1) == 0);
      REQUIRE(wait_dialog_width(&c, 89) == 0);
      REQUIRE(coordinated_resize(&c, 97, 24, 1) == 0);
      REQUIRE(wait_dialog_width(&c, 97) == 0);
      /* VTE can paint the shortcut row before the approval body. */
      REQUIRE(wait_visible(&c, "Demo queued request #1:") == 0);
      send_input(&c, "\033");
      REQUIRE(wait_frame(&c, "A 4 awaiting approval / Alt-A focus", "> draft\n",
                         0, 2) == 0);
      s = transcript(&c.screen, frames->observed[0]);
      REQUIRE(s.column == 5);
      REQUIRE(!strstr(s.text, "x choose"));
      send_input(&c, "\033n!");
      REQUIRE(wait_frame(&c, NULL, "> !\n", 0, 2) == 0);
      s = frame(&c, frames->observed[0]);
      REQUIRE(strstr(s.text, "A 4 awaiting approval / Alt-A focus"));
      REQUIRE(strstr(s.text, "  Demo queued request #1:"));
      REQUIRE(!strstr(s.text, "> Demo queued request #1:"));
      /* Unfocused Alt-N clears only the ordinary draft. Undo typing and then
       * the clear without approving/rejecting the visible queued request. */
      send_input(&c, "\037\037");
      REQUIRE(wait_frame(&c, NULL, "> draft\n", 0, 2) == 0);
      send_input(&c, "\005\025");
      REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", 0, 2) == 0);
    } else {
      int edit;
      for (edit = 0; edit < 2; ++edit) {
        send_input(&c, "\033e");
        REQUIRE(wait_frame(&c, "H editing: approval required",
                           edit ? "> edited-again\n" : NULL, 0, 2) == 0);
        send_input(&c, "\025edited-again\r");
        REQUIRE(wait_frame(&c, "  edited-again\n", "> \n", 0, 2) == 0);
        s = frame(&c, frames->observed[0]);
        panel = strstr(s.text, "A 4 awaiting approval");
        REQUIRE(panel &&
                strstr(panel, "Alt-E edit / Queued:\n  edited-again\n"));
        REQUIRE(!strstr(s.text, "> edited-again\n"));
      }
      send_input(&c, "\033a");
      REQUIRE(wait_visible(&c, "Alt-Y approve / Alt-N reject") == 0);
      /* Cancellation and the next readline still offer the first ID. */
      send_input(&c, "\033e");
      REQUIRE(wait_frame(&c, "H editing: approval required", "> edited-again\n",
                         0, 2) == 0);
      send_input(&c, "\025discarded-edit\003");
      REQUIRE(wait_frame(&c, "  edited-again\n", "> \n", 0, 2) == 0);
      s = frame(&c, frames->observed[0]);
      REQUIRE(strstr(s.text, "Alt-E edit / Queued:\n  edited-again\n"));
      REQUIRE(!strstr(s.text, "Demo steering request #2:"));
      send_input(&c, "\033a\033y");
      REQUIRE(wait_frame(&c, "Q 1. edited-again", "> \n", 0, 2) == 0);
      REQUIRE(wait_frame(&c, "Alt-E edit / Steering:", "> \n", 0, 2) == 0);
      /* Cancellation still keeps delivery manual until a user turn. */
      s = frame(&c, frames->observed[0]);
      REQUIRE(!strstr(s.text, "> edited-again\n"));
    }
  }
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_APPROVAL_MS");
  return failed || errors;
}
static int approval_resize_case(const char *example) {
  struct chat c;
  struct snapshot s;
  char *before = frames->baseline, *after = frames->normalized;
  char *panel;
  long input_row;
  int height, failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_MS", "100", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_SEED", "1", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 10) == 0);
  send_input(&c, "start-response\r");
  REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", -1, 2) == 0);
  REQUIRE(pause_producer(&c) == 0 && c.worker > 0);
  send_input(&c, "ordinary-first\rordinary-second\r");
  REQUIRE(wait_frame(&c, "Q 6. ordinary-second", "> \n", -1, 2) == 0);
  /* Each decision belongs to the displayed head, including over TCP. */
  send_input(&c, "\033a\033n");
  REQUIRE(wait_frame(&c, "Demo steering request #2:", "> \n", -1, 2) == 0);
  send_input(&c, "\033a\033n");
  REQUIRE(wait_frame(&c, "Demo queued request #3:", "> \n", -1, 2) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  input_row = s.row;
  panel = strstr(s.text, "\nQ ");
  REQUIRE(panel);
  *panel = 0;
  compact(s.text, before);
  REQUIRE(strstr(before, "start-response"));
  send_input(&c, "\033a");
  REQUIRE(wait_visible(&c, "Alt-Y approve / Alt-N reject") == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.row == input_row && s.column == 2 &&
          !strcmp(last_row(s.text), "> \n"));
  /* Shrink only the bottom edge, with no concurrent producer bytes. Every
   * preceding transcript character must survive the focused panel repaint. */
  for (height = 23; height >= 12; --height) {
    REQUIRE(coordinated_resize(&c, 97, height, 1) == 0);
    settle(.12);
    s = transcript(&c.screen, frames->observed[0]);
    panel = strstr(s.text, "\nQ ");
    REQUIRE(panel);
    REQUIRE(strstr(panel, "ordinary-first") &&
            strstr(panel, "ordinary-second") &&
            strstr(panel, "Demo queued request #3:") &&
            strstr(panel, "Alt-Y approve / Alt-N reject"));
    *panel = 0;
    compact(s.text, after);
    if (strcmp(before, after))
      fprintf(stderr, "Focused approval overwrote transcript at height %d\n",
              height);
    REQUIRE(!strcmp(before, after));
    s = frame(&c, frames->observed[0]);
    REQUIRE(!strcmp(last_row(s.text), "> \n") && s.column == 2);
  }
  REQUIRE(coordinated_resize(&c, 97, 24, 1) == 0);
  REQUIRE(wait_frame(&c, "Alt-Y approve / Alt-N reject", "> \n", -1, 2) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  panel = strstr(s.text, "\nQ ");
  REQUIRE(panel);
  *panel = 0;
  compact(s.text, after);
  REQUIRE(!strcmp(before, after));
  send_input(&c, "\033a");
  REQUIRE(wait_frame(&c, "Alt-A focus", "> \n", -1, 2) == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_frame(&c, "Alt-Y approve / Alt-N reject", "> \n", -1, 2) == 0);
  send_input(&c, "\033n");
  REQUIRE(wait_frame(&c, "Demo steering request #4:", "> \n", -1, 2) == 0);
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_APPROVAL_MS");
  unsetenv("SOFTLINE_CHAT_APPROVAL_SEED");
  return failed || errors;
}
static int multiline_approval_case(const char *example) {
  struct chat c;
  struct snapshot s;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_MS", "100", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_SEED", "1", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 10) == 0);
  send_input(&c, "start-response\r");
  REQUIRE(wait_frame(&c, "A 4 awaiting approval", "> \n", -1, 2) == 0);
  REQUIRE(pause_producer(&c) == 0 && c.worker > 0);
  send_input(&c, "ordinary-first\rordinary-second\r");
  REQUIRE(wait_frame(&c, "Q 6. ordinary-second", "> \n", -1, 2) == 0);
  send_input(&c, "\033a\033n");
  REQUIRE(wait_frame(&c, "Verification plan:", "> \n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(row_distance(s.text, "  Demo steering request #2:", "Reasoning...") ==
          3);
  REQUIRE(strstr(s.text, "  02. Keep ordinary input responsive....\n"));
  REQUIRE(strstr(s.text, "ordinary-first") &&
          strstr(s.text, "ordinary-second"));
  REQUIRE(!strstr(s.text, "03. Preserve FIFO") &&
          !strstr(s.text, "End of verification plan.") &&
          !strstr(s.text, "Demo queued request #3:"));
  send_input(&c, "\033e");
  REQUIRE(wait_visible(&c, "H editing: approval required") == 0);
  REQUIRE(wait_visible(&c, "End of verification plan.") == 0);
  send_input(&c, "\r");
  REQUIRE(wait_frame(&c, "Verification plan:", "> \n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(!strstr(s.text, "End of verification plan.") &&
          !strstr(s.text, "Demo queued request #3:"));
  send_input(&c, "\033a\033n");
  REQUIRE(wait_frame(&c, "Demo queued request #3:", "> \n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(row_distance(s.text, "  Demo queued request #3:", "Reasoning...") ==
          3);
  REQUIRE(!strstr(s.text, "Paragraph complete."));
  REQUIRE(strstr(s.text,
                 "  Demo queued request #3: Check the complete behavior before "
                 "proceeding: confirm that ordinary\n"
                 "  user input stays responsive while output is streaming, "
                 "that queued and steering messages keep\n"
                 "  their original destination, and that approval decisions "
                 "remain in arrival order through...\n"));
  REQUIRE(coordinated_resize(&c, 130, 24, 1) == 0);
  REQUIRE(wait_visible(&c, "uncertainty,...\n") == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text,
                 "  Demo queued request #3: Check the complete behavior before "
                 "proceeding: confirm that ordinary user input stays "
                 "responsive while\n"
                 "  output is streaming, that queued and steering messages "
                 "keep their original destination, and that approval decisions "
                 "remain in\n"
                 "  arrival order through editing and requeueing. Include the "
                 "evidence from focused tests, describe any remaining "
                 "uncertainty,...\n"));
  REQUIRE(row_distance(s.text, "  Demo queued request #3:", "Reasoning...") ==
          3);
  REQUIRE(strstr(s.text, "ordinary-first") &&
          strstr(s.text, "ordinary-second"));
  send_input(&c, "\033a\033n");
  REQUIRE(wait_frame(&c, "Demo steering request #4:", "> \n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text, "  Check the public API and the tests.\n"));
  REQUIRE(strstr(s.text, "  Report any remaining risks.\n"));
  REQUIRE(row_distance(s.text, "  Demo steering request #4:", "Reasoning...") ==
          3);
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_APPROVAL_MS");
  unsetenv("SOFTLINE_CHAT_APPROVAL_SEED");
  return failed || errors;
}
static int blank_case(const char *example, const char *theme, int height) {
  struct chat c;
  struct snapshot s;
  char *baseline = frames->baseline, *actual = frames->normalized;
  int failed = 0, width, index;
  const int widths[] = {96, 97, 96, 97, 95, 97, 98, 96, 97};
  const int later[] = {96, 97, 95, 97, 96, 97};
  REQUIRE(start_chat(&c, example, theme, height, 0) == 0);
  REQUIRE(submit(&c, "p[oj", "  Try another prompt.\n") == 0);
  REQUIRE(submit(&c, "oijh", "  The stream is still live.\n") == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(transcript_part(&s, baseline) == 0);
  REQUIRE(row_distance(baseline, "> oijh\n", "  ## A longer answer\n") == 2);
  REQUIRE(row_distance(baseline, "  The stream is still live.\n",
                       baseline + strlen(baseline)) == 3);
  for (index = 0; index < 50; ++index) {
    width = index < 9    ? widths[index]
            : index < 30 ? 110 - (index - 9)
                         : 91 + (index - 30);
    resize(&c.screen, width, height);
    REQUIRE(wait_frame(&c, NULL, "> \n", 0, 8) == 0);
    pump();
    s = frame(&c, frames->observed[0]);
    REQUIRE(transcript_part(&s, actual) == 0);
    REQUIRE(!strcmp(actual, baseline));
  }
  REQUIRE(submit(&c, "café",
                 "  A single line can be italic, bold, or code.\n") == 0);
  resize(&c.screen, 97, height);
  s = frame(&c, frames->observed[0]);
  REQUIRE(transcript_part(&s, baseline) == 0);
  REQUIRE(strstr(baseline, "> café\n") && strstr(baseline, "  # Notes\n"));
  for (index = 0; index < 6; ++index) {
    resize(&c.screen, later[index], height);
    REQUIRE(wait_frame(&c, NULL, "> \n", 0, 8) == 0);
    pump();
    s = frame(&c, frames->observed[0]);
    REQUIRE(transcript_part(&s, actual) == 0);
    REQUIRE(!strcmp(actual, baseline));
  }
cleanup:
  close_chat(&c);
  return failed || errors;
}
/* Pause across both resizes: waiting until the next feed to drop a clipped
 * reflow coordinate can overwrite the transcript after growth. */
static int tiny_case(const char *example, int feed_small, int small_columns) {
  struct chat c;
  struct snapshot before, after;
  char *prefix = frames->baseline;
  const char *at;
  size_t length, anchor;
  int failed = 0;
  REQUIRE(start_chat(&c, example, "default", 80, 5) == 0);
  send_input(&c, "one\r");
  REQUIRE(wait_frame(&c, "Here is", "> \n", 0, 8) == 0);
  REQUIRE(pause_producer(&c) == 0 && c.worker > 0);
  REQUIRE(coordinated_resize(&c, small_columns, 3, 1) == 0);
  settle(.2);
  if (feed_small) {
    REQUIRE(resume_producer(&c) == 0);
    c.worker = -1;
    REQUIRE(wait_frame(&c, "italic", "> \n", 0, 8) == 0);
    REQUIRE(pause_producer(&c) == 0 && c.worker > 0);
  }
  REQUIRE(coordinated_resize(&c, 97, 80, 1) == 0);
  settle(.2);
  before = frame(&c, frames->reference[0]);
  at = strstr(before.text, feed_small ? "italic" : "Here is");
  REQUIRE(at != NULL);
  anchor = (size_t)(at - before.text);
  length = anchor + strlen(feed_small ? "italic" : "Here is");
  memcpy(prefix, before.text, length);
  prefix[length] = 0;
  REQUIRE(resume_producer(&c) == 0);
  c.worker = -1;
  REQUIRE(wait_frame(&c, "Try another prompt.", "> \n", 0, 8) == 0);
  after = frame(&c, frames->observed[0]);
  if (strncmp(after.text, prefix, length))
    fprintf(stderr, "Before continuation:\n%s\n", before.text);
  REQUIRE(!strncmp(after.text, prefix, length));
  REQUIRE(strstr(after.text + anchor,
                 "italic context, bold emphasis, and code in one paragraph.") !=
          NULL);
  if (feed_small)
    REQUIRE(!strncmp(after.text + anchor, "italic context,", 15));
cleanup:
  close_chat(&c);
  return failed || errors;
}

static int streaming_case(const char *example, const char *theme) {
  struct chat c;
  struct snapshot s;
  char *normalized = frames->normalized, expected[256];
  int failed = 0, turn, dimension;
  const int dimensions[][2] = {
      {45, 24}, {30, 18}, {80, 28}, {40, 12}, {97, 24}};
  const char *messages[] = {"p[oj", "oijh", "café"};
  const char *headings[] = {"  # A short answer\n", "  ## A longer answer\n",
                            "  # Notes\n"};
  const char *endings[] = {"  Try another prompt.\n",
                           "  The stream is still live.\n",
                           "  A single line can be italic, bold, or code.\n"};
  const char *sentences[] = {
      "Here is italic context, bold emphasis, and code in one paragraph.",
      "Then use code for the operation; bold marks the result and italic marks "
      "a caveat.",
      "A single line can be italic, bold, or code."};
  REQUIRE(start_chat(&c, example, theme, 24, 8) == 0);
  for (turn = 0; turn < 3; ++turn) {
    send_input(&c, "\025");
    send_input(&c, messages[turn]);
    send_input(&c, "\r");
    REQUIRE(wait_frame(&c, headings[turn], NULL, -1, 8) == 0);
    send_input(&c, "draft");
    for (dimension = 0; dimension < 5; ++dimension) {
      REQUIRE(coordinated_resize(&c, dimensions[dimension][0],
                                 dimensions[dimension][1], 0) == 0);
      REQUIRE(wait_frame(&c, NULL, "> draft\n", 0, 8) == 0);
    }
    REQUIRE(wait_frame(&c, endings[turn], "> draft\n", 1, 8) == 0);
    s = frame(&c, frames->observed[0]);
    compact(s.text, normalized);
    compact(sentences[turn], expected);
    REQUIRE(strstr(normalized, expected));
    REQUIRE(!strcmp(last_row(s.text), "> draft\n"));
  }
cleanup:
  close_chat(&c);
  return failed || errors;
}
static int occurrences(const char *text, const char *needle) {
  int count = 0;
  while ((text = strstr(text, needle)) != NULL) {
    ++count;
    text += strlen(needle);
  }
  return count;
}

static int wait_blank_draft(struct chat *c, int rows_below_caret) {
  double deadline = now() + 1;
  do {
    struct snapshot s = visible_frame(c, frames->probe);
    long first = (long)v.adjustment_value(v.adjustment(c->screen.terminal));
    if (s.row == first + v.rows(c->screen.terminal) - 1 - rows_below_caret &&
        s.column == 2 && occurrences(s.text, "streaming demo") == 1 &&
        occurrences(s.text, "\n> \n") == 1)
      return 0;
    pump_once();
  } while (now() < deadline);
  return 1;
}

static int multiline_resize_case(const char *example, int approvals,
                                 int prior_rows) {
  struct chat c;
  const int sizes[][2] = {{82, 12}, {82, 24}, {55, 24}, {40, 12}, {97, 24}};
  int failed = 0;
  size_t i;
  if (approvals) {
    setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
    setenv("SOFTLINE_CHAT_APPROVAL_MS", "75", 1);
    setenv("SOFTLINE_CHAT_APPROVAL_SEED", "1", 1);
  }
  REQUIRE(start_chat_with_scrollback(&c, example, "plain", 24, 10,
                                     prior_rows) == 0);
  if (approvals)
    REQUIRE(wait_visible(&c, "4 awaiting approval") == 0);
  send_input(&c, "\n\n\n\033[A\033[A");
  REQUIRE(wait_blank_draft(&c, 2) == 0);
  for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    struct snapshot s;
    char *text = frames->normalized;
    REQUIRE(coordinated_resize(&c, sizes[i][0], sizes[i][1], 1) == 0);
    /* A marker on the caret's row proves the editor has repainted. */
    send_input(&c, "z");
    REQUIRE(wait_visible(&c, "\n  z") == 0);
    s = visible_frame(&c, frames->observed[0]);
    if (approvals)
      REQUIRE(occurrences(s.text, "awaiting approval") == 1);
    REQUIRE(occurrences(s.text, "streaming demo") == 1);
    REQUIRE(occurrences(s.text, "\n> \n") == 1);
    s = transcript(&c.screen, frames->observed[0]);
    compact(s.text, text);
    if (approvals)
      REQUIRE(strstr(text, "/approveon|offsetsit.") != NULL);
    else
      REQUIRE(strstr(text, "Hyperlinkdemo(https://pkt.systems).") != NULL);
    send_input(&c, "\177");
    REQUIRE(wait_blank_draft(&c, approvals && sizes[i][0] == 40 ? 1 : 2) == 0);
  }
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_APPROVAL_MS");
  unsetenv("SOFTLINE_CHAT_APPROVAL_SEED");
  return failed || errors;
}

static int width_case(const char *example, const char *theme) {
  struct chat c;
  struct snapshot s;
  char *normalized = frames->normalized, expected[256], message[64], typing[64];
  const char *documents[][4] = {
      {"# A short answer",
       "Here is italic context, bold emphasis, and code in one paragraph.",
       "## Next step", "Try another prompt."},
      {"## A longer answer", "First, inspect the input.",
       "Then use code for the operation; bold marks the result and italic "
       "marks a caveat.",
       "# Summary"},
      {"# Notes", "A single line can be italic, bold, or code.", NULL, NULL}};
  const int widths2[] = {80, 64, 45, 30, 44, 80, 97};
  const int widths3[] = {96, 93, 97, 100, 95, 97};
  const int prompt_widths[] = {40, 30, 80, 30, 80};
  const char *position;
  int failed = 0, turn, length, stage, width, count, prior, row;
  double started;
  REQUIRE(start_chat(&c, example, theme, 24, 2) == 0);
  for (turn = 0; turn < 4; ++turn) {
    snprintf(message, sizeof(message), "hello%d\r", turn);
    send_input(&c, message);
    REQUIRE(wait_frame(&c, NULL, NULL, -1, 5) == 0);
    if (turn == 0)
      REQUIRE(wait_frame(&c, "Here is", NULL, 0, 5) == 0);
    else {
      snprintf(message, sizeof(message), "> hello%d\n", turn);
      REQUIRE(wait_frame(&c, message, NULL, 0, 5) == 0);
    }
    if (turn == 0) {
      for (length = 1; length <= 6; ++length) {
        started = now();
        typing[0] = "typing"[length - 1];
        typing[1] = 0;
        send_input(&c, typing);
        snprintf(typing, sizeof(typing), "> %.*s\n", length, "typing");
        REQUIRE(wait_frame(&c, NULL, typing, 0, .1) == 0);
        REQUIRE(now() - started < .15);
      }
      send_input(&c, "\025");
    } else {
      send_input(&c, "draft");
      REQUIRE(wait_frame(&c, NULL, "> draft\n", 0, .1) == 0);
      REQUIRE(pause_producer(&c) == 0);
      count = turn == 1 ? 161 : turn == 2 ? 14 : 12;
      for (stage = 0; stage < count; ++stage) {
        width = turn == 1   ? (stage < 80 ? 110 - stage : 30 + stage - 80)
                : turn == 2 ? widths2[stage % 7]
                            : widths3[stage % 6];
        REQUIRE(coordinated_resize(&c, width, 24, 1) == 0);
        REQUIRE(wait_bottom_prompt(&c, "> draft\n") == 0);
      }
      if (c.worker > 0) {
        resume_producer(&c);
        c.worker = -1;
      }
    }
    REQUIRE(wait_frame(&c, NULL, turn ? "> draft\n" : "> \n", 1, 7) == 0);
    if (turn) {
      send_input(&c, "\025");
      REQUIRE(wait_frame(&c, NULL, "> \n", 0, 5) == 0);
    }
    s = frame(&c, frames->observed[0]);
    compact(s.text, normalized);
    for (prior = 0; prior <= turn; ++prior)
      for (row = 0; row < 4; ++row) {
        if (!documents[prior % 3][row])
          continue;
        compact(documents[prior % 3][row], expected);
        count = 0;
        for (stage = 0; stage <= turn; ++stage)
          if (stage % 3 == prior % 3)
            ++count;
        REQUIRE(occurrences(normalized, expected) == count);
      }
    if (turn >= 1) {
      compact("The stream is still live.", expected);
      REQUIRE(occurrences(normalized, expected) == 1);
    }
    REQUIRE(occurrences(s.text, "> hello") == turn + 1);
  }
  memset(typing, 'a', 60);
  typing[60] = 0;
  send_input(&c, typing);
  REQUIRE(
      wait_frame(
          &c, NULL,
          "> aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n", 0,
          5) == 0);
  for (stage = 0; stage < 5; ++stage) {
    REQUIRE(window_resize(&c, prompt_widths[stage], 24) == 0);
    settle(.15);
    s = frame(&c, frames->observed[0]);
    REQUIRE(occurrences(s.text, "streaming demo") == 1);
    position = strstr(s.text, "> aaa");
    REQUIRE(position);
    compact(position, normalized);
    strcpy(expected, ">");
    strcat(expected, typing);
    REQUIRE(!strcmp(normalized, expected));
    REQUIRE(s.row == (long)occurrences(s.text, "\n") - 1);
  }
  send_input(&c, "\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 5) == 0);
  send_input(&c, "/quit\r");
  REQUIRE(wait_frame(&c, "Goodbye.", NULL, 0, 5) == 0);
cleanup:
  close_chat(&c);
  return failed || errors;
}
/* Exercise the actual demo's native prompt and hardware cursor, rather than
 * relying only on returned buffers from a minimal readline fixture. */
static int line_keys_case(const char *example, const char *theme, int busy) {
  struct chat c;
  struct snapshot s;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_MS", "100", 1);
  REQUIRE(start_chat(&c, example, theme, 24, 10) == 0);
  if (busy) {
    send_input(&c, "hello\r");
    REQUIRE(wait_frame(&c, NULL, "> \n", -1, 3) == 0);
  }
  send_input(&c, "ordinary");
  REQUIRE(wait_frame(&c, NULL, "> ordinary\n", 0, 2) == 0);
  send_input(&c, "\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);

  send_input(&c, "alpha\n\nomega");
  REQUIRE(wait_visible(&c, "  omega") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(row_distance(s.text, "> alpha", "  omega") == 2);
  send_input(&c, "\033[A\025");
  REQUIRE(wait_visible(&c, "> alpha\n  omega") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(s.column == 7);
  send_input(&c, "\025\033[B\005\025\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);

  send_input(&c, "alpha beta\nomega\001\027");
  REQUIRE(wait_frame(&c, NULL, "> alpha betaomega\n", 0, 2) == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(s.column == 12);
  send_input(&c, "\027");
  REQUIRE(wait_frame(&c, NULL, "> alpha omega\n", 0, 2) == 0);
  send_input(&c, "\027\005\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);

  send_input(&c, "tail\n");
  REQUIRE(wait_visible(&c, "> tail") == 0);
  send_input(&c, "\025");
  REQUIRE(wait_frame(&c, NULL, "> tail\n", 0, 2) == 0);
  send_input(&c, "\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);

  send_input(&c, "one two\001\033f!");
  REQUIRE(wait_frame(&c, NULL, "> one! two\n", 0, 2) == 0);
  send_input(&c, "\005\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
  send_input(&c, "café—中文\001\033d\031\037\031");
  REQUIRE(wait_frame(&c, NULL, "> café—中文\n", 0, 2) == 0);
  send_input(&c, "\005\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
  send_input(&c, "abcdefghij\nx\nabcdefghij\001"
                 "\006\006\006\006\006\006\006\006\033[A\033[A!");
  REQUIRE(wait_visible(&c, "> abcdefgh!ij\n  x\n  abcdefghij") == 0);
  send_input(&c, "\037\033[B\033[B\005\025\025\025\025\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
  send_input(&c, "ab\002\033[200~x\ny\033[201~\037!");
  REQUIRE(wait_frame(&c, NULL, "> a!b\n", 0, 2) == 0);
  send_input(&c, "\005\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
  send_input(&c, "abc\002\006X\030");
  REQUIRE(wait_frame(&c, NULL, "> abcX\n", 0, 2) == 0);
  settle(.15);
  send_input(&c, "\025");
  REQUIRE(wait_frame(&c, NULL, "> abc\n", 0, 2) == 0);
  send_input(&c, "\005\025");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_APPROVAL_MS");
  return failed || errors;
}

static int reconnect_case(const char *example) {
  struct chat c;
  struct snapshot s;
  long column, row;
  double deadline;
  int cycle, failed = 0;
  REQUIRE(remote_owner != NULL);
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "0", 1);
  setenv("SOFTLINE_CHAT_RECONNECT_MS", "100", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 20) == 0);
  send_input(&c, "start\r");
  REQUIRE(wait_frame(&c, "Thinking...", "> \n", -1, 2) == 0);
  send_input(&c, "queued-before-restart\r");
  REQUIRE(wait_frame(&c, "Q 1. queued-before-restart", "> \n", -1, 2) == 0);
  send_input(&c, "\033[200~draft café\nsecond tail\033[201~\002\002\002\002");
  REQUIRE(wait_frame(&c, NULL, "  second tail\n", 0, 2) == 0);
  deadline = now() + 2;
  do {
    s = frame(&c, frames->observed[0]);
    if (s.column == 9)
      break;
    pump_once();
  } while (now() < deadline);
  REQUIRE(s.column == 9);
  for (cycle = 0; cycle < 2; ++cycle) {
    if (!cycle) {
      /* Kill an owner with one acknowledged entry and one request still
       * unobserved in its socket. Neither may be reoffered after restart. */
      REQUIRE(kill(remote_owner_pid, SIGSTOP) == 0);
      send_input(&c, "\033kuncertain-before-restart\r\033j\002\002\002\002");
      REQUIRE(wait_frame(&c, "P 1 pending", "  second tail\n", 0, 2) == 0);
      deadline = now() + 2;
      do {
        s = frame(&c, frames->observed[0]);
        if (s.column == 9)
          break;
        pump_once();
      } while (now() < deadline);
      REQUIRE(s.column == 9);
    }
    s = frame(&c, frames->observed[0]);
    column = s.column;
    row = s.row - (long)v.adjustment_value(v.adjustment(c.screen.terminal));
    if (!cycle) {
      int status;
      REQUIRE(kill(remote_owner_pid, SIGKILL) == 0);
      REQUIRE(waitpid(remote_owner_pid, &status, 0) == remote_owner_pid);
      remote_owner_pid = 0;
    } else
      stop_remote_owner();
    REQUIRE(wait_frame(&c, "Disconnected;", "  second tail\n", 1, 2) == 0);
    s = frame(&c, frames->observed[0]);
    REQUIRE(s.column == column &&
            s.row - (long)v.adjustment_value(v.adjustment(c.screen.terminal)) ==
                row);
    REQUIRE(!strstr(s.text, "Thinking...") && !strstr(s.text, "Reasoning..."));
    /* Multiple failed attempts leave the editor live and the draft intact. */
    settle(.35);
    REQUIRE(start_remote_owner_at(remote_owner_port) == 0);
    REQUIRE(wait_frame(&c, NULL, "  second tail\n", 1, 2) == 0);
    {
      deadline = now() + 2;
      do {
        s = frame(&c, frames->observed[0]);
        if (!strstr(s.text, "Disconnected") &&
            !strstr(s.text, "Reconnecting") &&
            !strstr(s.text, "Q 1. queued-before-restart"))
          break;
        send_input(&c, "x\177");
        pump_once();
      } while (now() < deadline);
    }
    REQUIRE(wait_frame(&c, NULL, "  second tail\n", 1, 2) == 0);
    s = frame(&c, frames->observed[0]);
    REQUIRE(!strstr(s.text, "Disconnected") && !strstr(s.text, "Reconnecting"));
    REQUIRE(!strstr(s.text, "Q 1. queued-before-restart"));
    REQUIRE(strstr(s.text, "1 unknown"));
    REQUIRE(!strstr(s.text, "> uncertain-before-restart"));
    REQUIRE(s.column == column &&
            s.row - (long)v.adjustment_value(v.adjustment(c.screen.terminal)) ==
                row);
    send_input(&c, "X");
    REQUIRE(wait_frame(&c, NULL, "  second Xtail\n", 1, 2) == 0);
    send_input(&c, "\037");
    REQUIRE(wait_frame(&c, NULL, "  second tail\n", 1, 2) == 0);
  }
  /* A restarted volatile owner has no accepted work to replay. New input
   * must run normally, with the old draft still available through undo. */
  send_input(&c, "\033nnew-after-reconnect\r");
  REQUIRE(wait_frame(&c, "> new-after-reconnect", "> \n", -1, 2) == 0);
  REQUIRE(wait_frame(&c, "Try another prompt.", "> \n", 1, 5) == 0);
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_RECONNECT_MS");
  return failed || errors;
}

static int offline_case(const char *example) {
  struct chat c;
  struct snapshot s;
  double deadline;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "0", 1);
  setenv("SOFTLINE_CHAT_RECONNECT_MS", "100", 1);
  setenv("SOFTLINE_CHAT_TEST_OFFLINE", "1", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 1) == 0);
  REQUIRE(wait_frame(&c, "Disconnected;", "> \n", 1, 2) == 0);
  send_input(&c, "offline draft\r");
  REQUIRE(wait_frame(&c, "Disconnected;", "> offline draft\n", 1, 2) == 0);
  settle(.25);
  REQUIRE(start_remote_owner_at(remote_owner_port) == 0);
  deadline = now() + 2;
  do {
    s = frame(&c, frames->observed[0]);
    if (!strstr(s.text, "Disconnected") && !strstr(s.text, "Reconnecting") &&
        !strstr(s.text, "P "))
      break;
    pump_once();
  } while (now() < deadline);
  REQUIRE(!strstr(s.text, "Disconnected") && !strstr(s.text, "Reconnecting"));
  REQUIRE(!strcmp(last_row(s.text), "> offline draft\n"));
  send_input(&c, "\r");
  REQUIRE(wait_frame(&c, "Try another prompt.", "> \n", 1, 3) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  {
    const char *at = strstr(s.text, "> offline draft\n");
    REQUIRE(at && !strstr(at + 1, "> offline draft\n"));
  }
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_RECONNECT_MS");
  unsetenv("SOFTLINE_CHAT_TEST_OFFLINE");
  return failed || errors;
}

static int stalled_case(const char *example) {
  struct chat c;
  struct snapshot s;
  double deadline;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "0", 1);
  setenv("SOFTLINE_CHAT_RECONNECT_MS", "100", 1);
  setenv("SOFTLINE_CHAT_TEST_STALL_HELLO", "1", 1);
  REQUIRE(start_chat(&c, example, "plain", 24, 1) == 0);
  deadline = now() + 4;
  do {
    s = frame(&c, frames->observed[0]);
    if (!strstr(s.text, "P ") && !strstr(s.text, "Reconnecting") &&
        !strstr(s.text, "Disconnected"))
      break;
    pump_once();
  } while (now() < deadline);
  REQUIRE(!strstr(s.text, "P ") && !strstr(s.text, "Reconnecting") &&
          !strstr(s.text, "Disconnected"));
  /* The fixture never answers the first HELLO: successful submission proves
   * a timed retry occurred, without a key requesting reconnection. */
  send_input(&c, "after-stalled-handshake\r");
  REQUIRE(wait_frame(&c, "Try another prompt.", "> \n", 1, 3) == 0);
cleanup:
  close_chat(&c);
  unsetenv("SOFTLINE_CHAT_APPROVAL_DEMO");
  unsetenv("SOFTLINE_CHAT_RECONNECT_MS");
  unsetenv("SOFTLINE_CHAT_TEST_STALL_HELLO");
  return failed || errors;
}

static int completion_case(const char *example, const char *theme) {
  struct chat c;
  struct snapshot s;
  int failed = 0;
  setenv("SOFTLINE_CHAT_APPROVAL_DEMO", "1", 1);
  setenv("SOFTLINE_CHAT_APPROVAL_MS", "100", 1);
  REQUIRE(start_chat(&c, example, theme, 24, 10) == 0);
  REQUIRE(wait_frame(&c, "Completion demo:", "> \n", 0, 2) == 0);
  send_input(&c, "/");
  REQUIRE(wait_frame(&c, NULL, "> /status\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 3) == 0);
  send_input(&c, "\033n/status later\001\033f");
  REQUIRE(wait_column(&c, 9) == 0);
  send_input(&c, "\006\033[C!");
  REQUIRE(wait_frame(&c, NULL, "> /status !later\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 11) == 0);
  send_input(&c, "\033n@only");
  REQUIRE(wait_frame(&c, NULL, "> @only/\n", 0, 2) == 0);
  send_input(&c, "\t\033[C");
  REQUIRE(wait_frame(&c, NULL, "> @only/file.txt\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 8) == 0);
  send_input(&c, "\033nhello @only");
  REQUIRE(wait_frame(&c, NULL, "> hello @only/\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 13) == 0);
  send_input(&c, "\t\006");
  REQUIRE(wait_frame(&c, NULL, "> hello @only/file.txt\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 14) == 0);
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, NULL, "> hello @only/file.txt\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 22) == 0);
  send_input(&c, "\033n");
  send_input(&c, "h");
  REQUIRE(wait_frame(&c, NULL, "> hello world\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 3) == 0);
  send_input(&c, "el");
  REQUIRE(wait_frame(&c, NULL, "> hello world\n", 0, 2) == 0);
  REQUIRE(wait_column(&c, 5) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 5 && !strstr(s.text, "T hello"));
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, NULL, "> hello world\n", 0, 2) == 0);
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, NULL, "> hello there\n", 0, 2) == 0);
  send_input(&c, "\t\nsay ver");
  REQUIRE(wait_frame(&c, NULL, "  say verification\n", 0, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 9);
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, NULL, "  say verification\n", 0, 2) == 0);
  REQUIRE(coordinated_resize(&c, 24, 24, 1) == 0);
  send_input(&c, "\033nsay say say say ver");
  REQUIRE(wait_visible(&c, "> say say say say verifi\n  cation") == 0);
  REQUIRE(wait_column(&c, 21) == 0);
  REQUIRE(coordinated_resize(&c, 97, 24, 1) == 0);
  send_input(&c, "\033n@CTestTestfile.cm");
  REQUIRE(wait_frame(&c, NULL, "> @CTestTestfile.cmake\n", 0, 2) == 0);
  send_input(&c, "\t ");
  REQUIRE(wait_frame(&c, NULL, "> CTestTestfile.cmake \n", 0, 2) == 0);
  send_input(&c, "\033n@tree/ne");
  REQUIRE(wait_frame(&c, NULL, "> @tree/ne\n", 0, 2) == 0);
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, NULL, "> @tree/nested/\n", 0, 2) == 0);
  send_input(&c, "\t\t");
  REQUIRE(wait_frame(&c, NULL, "> @tree/nested/\n", 0, 2) == 0);
  send_input(&c, "\006source.\t");
  REQUIRE(wait_frame(&c, NULL, "> @tree/nested/source.c\n", 0, 2) == 0);
  send_input(&c, " ");
  REQUIRE(wait_frame(&c, NULL, "> tree/nested/source.c \n", 0, 2) == 0);
  send_input(&c, "\033n");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 2) == 0);
  send_input(&c, "hello\r");
  REQUIRE(wait_frame(&c, "Demo queued request #1:", "> \n", -1, 3) == 0);
  REQUIRE(pause_producer(&c) == 0 && c.worker > 0);
  send_input(&c, "ordinary-one\rordinary-two\rver");
  REQUIRE(wait_frame(&c, NULL, "> verification\n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 5 && !strstr(s.text, "T verification"));
  REQUIRE(strstr(s.text, "\nQ "));
  REQUIRE(row_distance(s.text, "ordinary-two", "\nA ") >= 0);
  REQUIRE(row_distance(s.text, "\nA ",
                       strstr(s.text, "Reasoning...") ? "Reasoning..."
                                                      : "Thinking...") > 0);
  REQUIRE(coordinated_resize(&c, 52, 18, 1) == 0);
  REQUIRE(wait_frame(&c, NULL, "> verification\n", -1, 2) == 0);
  send_input(&c, "\t");
  REQUIRE(wait_frame(&c, "ordinary-two", "> verification\n", -1, 2) == 0);
  REQUIRE(wait_column(&c, 14) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(!strstr(s.text, "T verification"));
  REQUIRE(strstr(s.text, "\nA ") &&
          (strstr(s.text, "Reasoning...") || strstr(s.text, "Thinking...")) &&
          s.column == 14);
  send_input(&c, "\033n/app");
  REQUIRE(wait_frame(&c, NULL, "> /approve\n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 6);
  send_input(&c, "\t\006");
  REQUIRE(wait_frame(&c, NULL, "> /approve on\n", -1, 2) == 0);
  REQUIRE(wait_column(&c, 10) == 0);
  send_input(&c, "\t\t");
  REQUIRE(wait_frame(&c, NULL, "> /approve off\n", -1, 2) == 0);
  send_input(&c, "\177");
  REQUIRE(wait_frame(&c, NULL, "> /approve off\n", -1, 2) == 0);
  REQUIRE(wait_column(&c, 13) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 13);
  REQUIRE(coordinated_resize(&c, 97, 24, 1) == 0);
  REQUIRE(wait_frame(&c, NULL, "> /approve off\n", -1, 2) == 0);
  send_input(&c, "\t\037");
  REQUIRE(wait_frame(&c, NULL, "> /approve off\n", -1, 2) == 0);
  s = frame(&c, frames->observed[0]);
  REQUIRE(s.column == 13);
cleanup:
  if (failed) {
    s = frame(&c, frames->observed[0]);
    fprintf(stderr, "Completion terminal frame:\n%s\n", s.text);
  }
  close_chat(&c);
  return failed || errors;
}

static int dialog_resize_case(const char *example, const char *command,
                              const char *keys, const char *marker) {
  static const int sizes[][2] = {{99, 27}, {93, 27},  {110, 27}, {109, 27},
                                 {93, 25}, {110, 29}, {99, 27},  {110, 27}};
  struct chat c;
  struct snapshot s;
  long caret;
  int failed = 0;
  size_t i;
  REQUIRE(start_chat(&c, example, "gruvbox", 27, 4) == 0);
  REQUIRE(window_resize(&c, 110, 27) == 0);
  REQUIRE(wait_bottom_prompt(&c, "> \n") == 0);
  send_input(&c, command);
  REQUIRE(wait_visible(&c, "1 pending") == 0);
  send_input(&c, "unsent draft\002\002");
  REQUIRE(wait_bottom_prompt(&c, "> unsent draft\n") == 0);
  REQUIRE(wait_column(&c, 12) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  compact(s.text, frames->reference[0]);
  REQUIRE(strstr(s.text, "existing terminal row 099"));
  REQUIRE(strstr(s.text, "Hyperlink demo"));
  send_input(&c, "\033a");
  REQUIRE(wait_dialog_width(&c, 110) == 0);
  if (keys)
    send_input(&c, keys);
  REQUIRE(wait_visible(&c, marker) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  caret = s.column;
  compact(s.text, frames->baseline);
  REQUIRE(occurrences(frames->baseline, "Alt+Anext") == 1);
  /* Reverse direction mid-drag without waiting for an intermediate paint.
   * Check the resulting screen and scrollback at the first settled size. */
  REQUIRE(coordinated_resize(&c, 83, 27, 1) == 0);
  REQUIRE(coordinated_resize(&c, 105, 27, 1) == 0);
  for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
    REQUIRE(coordinated_resize(&c, sizes[i][0], sizes[i][1], 1) == 0);
    REQUIRE(wait_dialog_width(&c, sizes[i][0]) == 0);
    /* VTE can process the shortcut row before the remaining PTY writes.
     * Wait for the answer and restored caret before comparing the frame. */
    REQUIRE(wait_visible(&c, marker) == 0);
    REQUIRE(wait_column(&c, caret) == 0);
    s = visible_frame(&c, frames->observed[0]);
    REQUIRE(strstr(s.text, marker));
    REQUIRE(strstr(s.text, "Hyperlink demo"));
    REQUIRE(!strstr(s.text, "unsent draft"));
    REQUIRE(s.column == caret);
    /* Compare history too. Reflow may split a stale header across rows
     * or move it above the viewport. */
    s = transcript(&c.screen, frames->observed[0]);
    compact(s.text, frames->normalized);
    REQUIRE(occurrences(frames->normalized, "Alt+Anext") == 1);
    REQUIRE(!strcmp(frames->baseline, frames->normalized));
  }
  send_input(&c, "\033");
  REQUIRE(wait_bottom_prompt(&c, "> unsent draft\n") == 0);
  s = transcript(&c.screen, frames->observed[0]);
  REQUIRE(s.column == 12);
  compact(s.text, frames->normalized);
  REQUIRE(!strcmp(frames->reference[0], frames->normalized));
  /* The restored ordinary prompt must reflow independently again. */
  REQUIRE(coordinated_resize(&c, 93, 27, 1) == 0);
  REQUIRE(wait_bottom_prompt(&c, "> unsent draft\n") == 0);
  send_input(&c, "!");
  REQUIRE(wait_bottom_prompt(&c, "> unsent dra!ft\n") == 0);
  s = transcript(&c.screen, frames->observed[0]);
  REQUIRE(!strstr(s.text, "Esc chat"));
cleanup:
  if (failed)
    fprintf(stderr, "Resize failed for %s\n", command);
  close_chat(&c);
  return failed || errors;
}

static int streaming_dialog_case(const char *example) {
  struct chat c;
  struct snapshot s;
  int failed = 0;
  REQUIRE(start_chat(&c, example, "gruvbox", 24, 8) == 0);
  send_input(&c, "/form fields\r");
  REQUIRE(wait_visible(&c, "1 pending") == 0);
  send_input(&c, "hello\r");
  REQUIRE(wait_visible(&c, "A short answer") == 0);
  send_input(&c, "draft\033a");
  REQUIRE(wait_visible(&c, "? Smoke check") == 0);
  REQUIRE(coordinated_resize(&c, 76, 24, 0) == 0);
  REQUIRE(wait_visible(&c, "italic context") == 0);
  REQUIRE(coordinated_resize(&c, 66, 23, 0) == 0);
  REQUIRE(coordinated_resize(&c, 82, 25, 0) == 0);
  REQUIRE(coordinated_resize(&c, 89, 26, 0) == 0);
  REQUIRE(wait_dialog_width(&c, 89) == 0);
  REQUIRE(wait_visible(&c, "Try another prompt.") == 0);
  s = transcript(&c.screen, frames->observed[0]);
  compact(s.text, frames->normalized);
  REQUIRE(occurrences(frames->normalized, "Alt+Anext") == 1);
  REQUIRE(occurrences(frames->normalized, "Buildservice(demo)") == 1);
  REQUIRE(strstr(frames->normalized,
                 "Hereisitaliccontext,boldemphasis,andcodeinoneparagraph."));
  REQUIRE(!strncmp(last_row(s.text), "? Smoke check", 13) && s.column == 13);
  send_input(&c, "\033");
  REQUIRE(wait_bottom_prompt(&c, "> draft\n") == 0);
  s = transcript(&c.screen, frames->observed[0]);
  REQUIRE(!strstr(s.text, "Build service"));
cleanup:
  if (failed) {
    s = visible_frame(&c, frames->observed[0]);
    fprintf(stderr, "Streaming dialog frame:\n%s\n", s.text);
  }
  close_chat(&c);
  return failed || errors;
}

static int dialog_case(const char *example) {
  struct chat c;
  struct snapshot s;
  int failed = 0;
  REQUIRE(start_chat(&c, example, "gruvbox", 24, 4) == 0);
  send_input(&c, "/form choice\r");
  REQUIRE(wait_visible(&c, "1 pending") == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_visible(&c, "? ( ) Other…") == 0);
  REQUIRE(window_resize(&c, 48, 4) == 0);
  send_input(&c, "\t");
  REQUIRE(wait_visible(&c, "(●) Use the maintenance") == 0);
  send_input(&c, "\t");
  REQUIRE(wait_visible(&c, "? (●) Other…") == 0);
  REQUIRE(window_resize(&c, 48, 3) == 0);
  send_input(&c, "\033[Z");
  REQUIRE(wait_visible(&c, "(●) Use the maintenance") == 0);
  send_input(&c, "\033[Z");
  REQUIRE(wait_visible(&c, "(●) Use trunk") == 0);
  REQUIRE(window_resize(&c, 48, 24) == 0);
  REQUIRE(wait_visible(&c, "? ( ) Other…") == 0);
  REQUIRE(wait_visible(&c, "Alt+C cancel") == 0);
  send_input(&c, "\033[B");
  REQUIRE(wait_visible(&c, "(●) Use the maintenance") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text, "( ) Use trunk") && strstr(s.text, "macOS.") &&
          strstr(s.text, "changes.") && strstr(s.text, "? ( ) Other…"));
  send_input(&c, "\033[Bcustom branch with the latest changes from "
                 "the stable release");
  REQUIRE(wait_visible(&c, "stable release") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text, "( ) Use trunk") && strstr(s.text, "macOS.") &&
          strstr(s.text, "( ) Use the maintenance") &&
          strstr(s.text, "changes.") && strstr(s.text, "? (●) custom") &&
          !strstr(s.text, "Other"));
  /* Inspect physical rows for the continuation indent. */
  s = frame(&c, frames->observed[0]);
  REQUIRE(!strncmp(last_row(s.text), "      the stable release", 24));
  send_input(&c, "\t");
  REQUIRE(wait_visible(&c, "(●) Use trunk") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text, "? ( ) custom") && !strstr(s.text, "Send answer") &&
          !strstr(s.text, "[ Cancel ]"));
  send_input(&c, "\033[Z");
  REQUIRE(wait_visible(&c, "? (●) custom") == 0);
  REQUIRE(window_resize(&c, 97, 24) == 0);
  send_input(&c, "\020");
  REQUIRE(wait_visible(&c, "(●) Use the maintenance") == 0);
  REQUIRE(wait_visible(&c, "? ( ) custom") == 0);
  send_input(&c, "\016");
  REQUIRE(wait_visible(&c, "? (●) custom") == 0);
  send_input(&c, "\r");
  REQUIRE(wait_frame(&c, NULL, "> \n", 0, 3) == 0);
  send_input(&c, "/form choice\r");
  REQUIRE(wait_visible(&c, "1 pending") == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_visible(&c, "Alt+C cancel") == 0);
  send_input(&c, "\033c");
  REQUIRE(wait_visible(&c, "Demo form decision: cancel.") == 0);
  send_input(&c, "/form approval\r/form question\r");
  REQUIRE(wait_frame(&c, "2 pending", "> \n", 0, 3) == 0);
  send_input(&c, "unsent draft");
  REQUIRE(wait_frame(&c, "2 pending", "> unsent draft\n", 0, 3) == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_visible(&c, "? [ Approve send ]") == 0);
  s = visible_frame(&c, frames->observed[0]);
  REQUIRE(strstr(s.text,
                 "Alt+A next · h/l move · x choose · Alt+C cancel · Esc chat"));
  REQUIRE(strstr(s.text, "Attachment: agenda.pdf"));
  REQUIRE(!strstr(s.text, "ctx 36%"));
  REQUIRE(!strstr(s.text, "Reasoning"));
  send_input(&c, " \r");
  REQUIRE(wait_visible(&c, "? [ Approve send ]") == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_visible(&c, "Which branch should we target") == 0);
  REQUIRE(wait_visible(&c, "I need the branch name") == 0);
  send_input(&c, "truk\033[D\033a");
  REQUIRE(wait_visible(&c, "? [ Approve send ]") == 0);
  REQUIRE(window_resize(&c, 97, 20) == 0);
  send_input(&c, "\033a");
  REQUIRE(wait_visible(
              &c, "Alt+A next · Enter send · Alt+C cancel · Esc chat") == 0);
  REQUIRE(wait_visible(&c, "? truk") == 0);
  REQUIRE(wait_column(&c, 5) == 0);
  send_input(&c, "n");
  REQUIRE(wait_visible(&c, "? trunk") == 0);
  REQUIRE(wait_column(&c, 6) == 0);
  if (wait_visible(&c, "Try another prompt") != 0) {
    s = transcript(&c.screen, frames->observed[0]);
    REQUIRE(strstr(s.text, "Try another prompt"));
  }
  send_input(&c, "\r");
  REQUIRE(wait_frame(&c, NULL, "> unsent draft\n", 0, 3) == 0);
  s = transcript(&c.screen, frames->observed[0]);
  REQUIRE(!strstr(s.text, "Nordhamn"));
  REQUIRE(!strstr(s.text, "Attachment: agenda.pdf"));
cleanup:
  if (failed) {
    s = visible_frame(&c, frames->observed[0]);
    fprintf(stderr, "Review dialog terminal frame:\n%s\n", s.text);
  }
  close_chat(&c);
  return failed || errors;
}

int main(int argc, char **argv) {
  const char *themes[] = {"plain", "default", "gruvbox"};
  int theme, height, busy;
  remote_owner = getenv("SOFTLINE_CHAT_TEST_OWNER");
  if (argc < 3 || load())
    return 2;
  if (!strcmp(argv[1], "reconnect"))
    return reconnect_case(argv[2]);
  if (!strcmp(argv[1], "offline"))
    return offline_case(argv[2]);
  if (!strcmp(argv[1], "stalled"))
    return stalled_case(argv[2]);
  if (!strcmp(argv[1], "dialog")) {
    int failed = dialog_case(argv[2]);
    failed |= streaming_dialog_case(argv[2]);
    failed |= dialog_resize_case(argv[2], "/form fields\r", " 42",
                                 "? Smoke check 42");
    failed |= dialog_resize_case(argv[2], "/form approval\r", NULL,
                                 "[ Approve send ]");
    failed |= dialog_resize_case(argv[2], "/form yes-no\r", NULL, "[ Yes ]");
    failed |= dialog_resize_case(argv[2], "/form choice\r", "\t",
                                 "(●) Use the maintenance");
    failed |= dialog_resize_case(argv[2], "/form choice\r", "\t\tcustom",
                                 "? (●) custom");
    failed |= dialog_resize_case(argv[2], "/form question\r", "branch-東京",
                                 "? branch-東京");
    return failed;
  }
  if (!strcmp(argv[1], "completion"))
    return completion_case(argv[2], "plain") ||
           completion_case(argv[2], "default");
  if (!strcmp(argv[1], "multiline-resize"))
    return multiline_resize_case(argv[2], 1, 0) ||
           multiline_resize_case(argv[2], 0, 0) ||
           multiline_resize_case(argv[2], 1, 100);
  if (!strcmp(argv[1], "line-keys")) {
    for (theme = 0; theme < 2; ++theme)
      for (busy = 0; busy < 2; ++busy)
        if (line_keys_case(argv[2], themes[theme], busy))
          return 1;
  } else if (!strcmp(argv[1], "blank")) {
    for (theme = 0; theme < 3; ++theme)
      for (height = 24; height <= 40; height += 16)
        if (blank_case(argv[2], themes[theme], height))
          return 1;
  } else if (!strcmp(argv[1], "tiny")) {
    return tiny_case(argv[2], 0, 12) || tiny_case(argv[2], 1, 12);
  } else if (!strcmp(argv[1], "streaming")) {
    for (theme = 0; theme < 3; theme += 2)
      if (streaming_case(argv[2], themes[theme]))
        return 1;
  } else if (!strcmp(argv[1], "approval") && argc == 4)
    return !strcmp(argv[3], "multiline") ? multiline_approval_case(argv[2])
           : !strcmp(argv[3], "resize")  ? approval_resize_case(argv[2])
                                         : approval_case(argv[2], argv[3]);
  else if (!strcmp(argv[1], "width") && argc == 4)
    return width_case(argv[2], argv[3]);
  else
    return 2;
  return errors != 0;
}
