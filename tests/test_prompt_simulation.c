#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#include <errno.h>
#include <softline/form.h>
#include <softline/softline.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fprintf(stderr, "simulation line %d: %s\n", __LINE__, #c);               \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static const char text[] = "e\314\201x";
typedef struct {
  double start, first, full, deadline;
  int steered, master, send_manual, paste_phase;
  sl_form_t *form;
  int focus_phase;
} probe_t;

static double milliseconds(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec * 1000.0 + now.tv_nsec / 1000000.0;
}

static int unexpected_answer(void *context, const sl_form_result_t *result) {
  probe_t *probe = context;
  (void)result;
  probe->focus_phase = -1;
  return SL_OK;
}

static void try_hidden_prompt(sl_t *sl, void *userdata) {
  int *result = userdata;
  *result = sl_simulate_prompt(sl, "hidden", NULL);
  (void)sl_cancel(sl);
}

static void observe(sl_t *sl, void *userdata) {
  probe_t *probe = userdata;
  const char *draft = sl_buffer(sl);
  if (!probe->first && !strcmp(draft, "e\314\201"))
    probe->first = milliseconds();
  if (!probe->full && !strcmp(draft, text))
    probe->full = milliseconds();
  if (probe->form) {
    if (!probe->focus_phase && !strcmp(draft, "a")) {
      probe->focus_phase = sl_form_focus(probe->form) == SL_OK ? 1 : -1;
      probe->first = milliseconds();
    } else if (probe->focus_phase == 1 && milliseconds() > probe->first + 250) {
      /* Wait past both the next character and the submission deadline. */
      probe->focus_phase = write(probe->master, "\033", 1) == 1 ? 2 : -1;
    } else if (probe->focus_phase == 2)
      probe->focus_phase = write(probe->master, "!\r", 2) == 2 ? 3 : -1;
  }
  if (probe->send_manual == 1)
    probe->send_manual = write(probe->master, "manual\r", 7) == 7 ? 0 : -1;
  if (probe->deadline && milliseconds() >= probe->deadline)
    (void)sl_cancel(sl);
}

static void delayed_paste(sl_t *sl, void *userdata) {
  probe_t *probe = userdata;
  if (milliseconds() >= probe->deadline) {
    (void)sl_cancel(sl);
    return;
  }
  if (!probe->paste_phase) {
    probe->paste_phase = write(probe->master, "\033[20", 4) == 4 ? 1 : -1;
  } else if (probe->paste_phase == 1 && milliseconds() >= probe->start + 350) {
    /* A new simulation must also be refused while the opener is pending. */
    if (sl_simulate_prompt(sl, "second", NULL) != SL_ERROR_NOT_READY ||
        sl_prompt_queue_insert(sl, 0, "queued", 0, NULL) != SL_OK)
      probe->paste_phase = -1;
    else
      probe->paste_phase = 2;
  } else if (probe->paste_phase == 2) {
    static const char suffix[] = "0~pasted\033[201~\r";
    probe->paste_phase =
        write(probe->master, suffix, sizeof(suffix) - 1) == sizeof(suffix) - 1
            ? 3
            : -1;
  }
}

static int complete(sl_t *sl, char trigger, sl_completion_emit_t emit,
                    void *context, void *userdata) {
  (void)sl;
  (void)trigger;
  (void)userdata;
  return emit("@abc", context);
}

static int admit(sl_t *sl, const char *draft, sl_prompt_queue_mode_t mode,
                 sl_prompt_queue_policy_t *policy, void *userdata) {
  probe_t *probe = userdata;
  (void)sl;
  if (!strcmp(draft, "steering"))
    probe->steered += mode == SL_PROMPT_QUEUE_MODE_STEER;
  policy->enqueue = mode == SL_PROMPT_QUEUE_MODE_STEER;
  policy->executable = 1;
  return SL_OK;
}

static int simulate(int master, int slave) {
  static const sl_form_request_t request = {
      "confirm", "Service", "Proceed?", NULL, 0, NULL, 0};
  sl_config_t config;
  sl_prompt_simulation_options_t options = {40, 30, 50,
                                            SL_PROMPT_QUEUE_MODE_QUEUED};
  sl_completion_provider_t provider = {
      '@', SL_COMPLETION_WORD, 1, complete, NULL, NULL};
  sl_t *sl;
  char *line;
  probe_t probe = {0};
  int hidden = SL_OK;
  sl_prompt_source_t source;
  probe.master = master;
  sl_config_init(&config);
  config.input_fd = config.output_fd = slave;
  config.prompt_queue = 1;
  sl = sl_create_with_config(&config);
  CHECK(sl);
  CHECK(sl_set_idle_callback(sl, observe, &probe) == SL_OK);
  CHECK(sl_set_prompt_queue_policy(sl, admit, &probe) == SL_OK);
  CHECK(sl_set_prompt_queue_profile(sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS) ==
        SL_OK);
  CHECK(sl_set_prompt_queue_delivery(sl, SL_PROMPT_QUEUE_DELIVERY_AUTO) ==
        SL_OK);
  CHECK(sl_set_buffer(sl, "preserve this") == SL_OK &&
        sl_simulate_prompt(sl, text, &options) == SL_ERROR_NOT_READY &&
        !strcmp(sl_buffer(sl), "preserve this") &&
        sl_set_buffer(sl, "") == SL_OK);
  probe.start = milliseconds();
  CHECK(sl->simulate_prompt(sl, text, &options) == SL_OK &&
        sl_simulate_prompt(sl, text, &options) == SL_ERROR_NOT_READY);
  line = sl->readline(sl, "> ");
  CHECK(line && !strcmp(line, text) && probe.first >= probe.start + 35 &&
        probe.full >= probe.first + 25 && milliseconds() >= probe.full + 45);
  sl_free_string(sl, line);
  CHECK(sl_set_completion_providers(sl, &provider, 1) == SL_OK);
  options.start_delay_ms = 0;
  options.character_delay_ms = 5;
  probe.deadline = milliseconds() + 2000;
  CHECK(sl_simulate_prompt(sl, "@abc def @missing @abc tail", &options) ==
        SL_OK);
  line = sl_readline(sl, "> ");
  CHECK(line && !strcmp(line, "abc def @missing abc tail"));
  sl_free_string(sl, line);
  probe.deadline = 0;
  memset(&options, 0, sizeof(options));
  options.mode = SL_PROMPT_QUEUE_MODE_STEER;
  CHECK(sl_simulate_prompt(sl, "steering", &options) == SL_OK);
  line = sl_next_prompt(sl, "> ", &source);
  CHECK(line && !strcmp(line, "steering") && probe.steered == 1 &&
        source == SL_PROMPT_SOURCE_PROMOTED);
  sl_free_string(sl, line);
  options.start_delay_ms = 10000;
  options.mode = SL_PROMPT_QUEUE_MODE_QUEUED;
  CHECK(sl_simulate_prompt(sl, "cancel when typing", &options) == SL_OK);
  probe.send_manual = 1;
  line = sl->readline(sl, "> ");
  CHECK(!probe.send_manual && line && !strcmp(line, "manual"));
  sl_free_string(sl, line);
  CHECK(sl_cancel_prompt_simulation(sl) == SL_OK);
  /* Hold the rest of the opener until after the simulated submission. */
  options.start_delay_ms = 300;
  probe.start = milliseconds();
  probe.deadline = probe.start + 2000;
  CHECK(sl_set_idle_callback(sl, delayed_paste, &probe) == SL_OK);
  CHECK(sl_simulate_prompt(sl, "automatic", &options) == SL_OK);
  line = sl_next_prompt(sl, "> ", &source);
  CHECK(probe.paste_phase == 3 && source == SL_PROMPT_SOURCE_DIRECT && line &&
        !strcmp(line, "pasted"));
  sl_free_string(sl, line);
  line = sl_next_prompt(sl, "> ", &source);
  CHECK(source == SL_PROMPT_SOURCE_QUEUED && line && !strcmp(line, "queued"));
  sl_free_string(sl, line);
  CHECK(sl_set_idle_callback(sl, observe, &probe) == SL_OK);
  CHECK(sl_form_open(sl, &request, unexpected_answer, NULL, &probe,
                     &probe.form) == SL_OK);
  options.start_delay_ms = 0;
  options.character_delay_ms = 100;
  options.submit_delay_ms = 50;
  probe.deadline = milliseconds() + 2000;
  CHECK(sl_simulate_prompt(sl, "ab", &options) == SL_OK);
  line = sl_readline(sl, "> ");
  CHECK(probe.focus_phase == 3 && line && !strcmp(line, "a!"));
  sl_free_string(sl, line);
  CHECK(sl_form_focus(probe.form) == SL_OK);
  CHECK(sl_set_idle_callback(sl, try_hidden_prompt, &hidden) == SL_OK);
  CHECK(!sl_readline(sl, "> ") && hidden == SL_ERROR_NOT_READY);
  sl_form_close(probe.form);
  sl_destroy(sl);
  return 0;
}

int main(void) {
  int master, slave, status;
  struct winsize size = {24, 80, 0, 0};
  char bytes[4096];
  ssize_t n;
  pid_t process;
  CHECK(!openpty(&master, &slave, NULL, NULL, &size));
  process = fork();
  CHECK(process >= 0);
  if (!process)
    _exit(simulate(master, slave));
  close(slave);
  /* Keep the terminal writable through every render and mode transition. */
  do {
    n = read(master, bytes, sizeof(bytes));
  } while (n > 0 || (n < 0 && errno == EINTR));
  CHECK(n == 0 || errno == EIO);
  CHECK(waitpid(process, &status, 0) == process);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  close(master);
  return 0;
}
