# Changelog

## 0.25.0

- Hosts can check whether pending conversational questions have unsubmitted
  answers. The TUI exposes the current state on its owner thread. The WebUI
  provides an ordered snapshot for each connection. Answer text stays local.
- Operators can save a highlighted preset with `x` and clear it by pressing
  `x` again. The WebUI also exposes a save control. Browsing leaves the draft
  state unchanged, and Enter still sends the selected or typed answer.
- Shared-library ABI 9 replaces ABI 8. Rebuild C and Lua consumers against
  the matching headers and library. The form receiver gains `draft_state`.

## 0.24.0

- Hosts can focus pending terminal forms, questions, and confirmations while
  preserving chat drafts and in-flight input. Conversational questions can
  offer wrapped preset answers and an inline write-in in both frontends.
  Alt+C selects the request's Cancel action when available.
- Applications can supply a multiline startup banner through
  `sl_config_t.startup_banner` or the Lua constructor. The first live TTY
  output session emits it.
- Queue review preserves drafts and ties decisions to the displayed revision.
  Alt+Return saves and approves a recalled held edit. Remote queue handling
  reconciles acknowledged saves and releases abandoned edit holds across
  delayed results, reconnects, and bounded-window eviction.
- Terminal dialogs retain their frame during background activity and rebuild
  after resize settles. Form and queue input stays with its original view
  during asynchronous focus changes, suspension, and bracketed paste.
- `make run-chat-remote-demo` launches the queue owner, remote TUI, and both
  WebUIs together. The chat examples and tests use libmdf 0.24.0, and the
  optional TCP demos and tests use libcbor 0.5.0.
- Release checks validate the selected Darwin SDK and arm64 binaries, verify
  extracted CMake and pkg-config consumers, and load the Lua source rock
  against the extracted SDK.
- Shared-library ABI 8 replaces ABI 7. Rebuild C and Lua consumers against
  the matching headers and library. The form receiver gains `focus` and
  `sl_config_t` gains `startup_banner`.
