#ifndef SOFTLINE_CHAT_COMMANDS_H
#define SOFTLINE_CHAT_COMMANDS_H
#include <string.h>

static int is_shell_command(const char *text) {
  return !strcmp(text, "!sh") || !strcmp(text, "/shell");
}

static int is_terminal_only_command(const char *text) {
  return is_shell_command(text) || !strcmp(text, "/quit");
}
#endif
