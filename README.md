# softline

softline is a C89 multiline prompt editor derived from [linenoise](https://github.com/antirez/linenoise).
It is meant for shells, chat prompts, REPLs, and other readline-like
interfaces where Enter submits and `Ctrl-J` inserts a newline.

Create one `sl_t` for each editor. It owns the draft, history, terminal
state, rendering and callbacks. Receiver methods and the matching `sl_*`
functions use the same contracts.

```c
#include <softline/softline.h>
#include <stdio.h>

int main(void) {
  sl_t *sl = sl_create();
  char *line;
  int result;
  if (!sl)
    return 1;
  line = sl->readline(sl, "softline> ");
  if (line) {
    puts(line);
    sl->free_string(sl, line);
  }
  result = sl->last_readline_status(sl) == SL_READLINE_ERROR;
  sl->destroy(sl);
  return result;
}
```

Pass `NULL` as the prompt to use the default prompt, `"> "`.

## Editing and integration

Enter submits and Ctrl+J inserts a newline. Ctrl+D exits an empty prompt or
deletes forward within text. Ctrl+C interrupts the editor unless it is
cancelling an image upload or leaving a transcript. Alt+K stashes a draft
with content, Alt+J appends the stash, and Ctrl+_ undoes draft edits.
Up/Down navigate visual rows and history. Ctrl+R searches history and Enter
selects the match for editing.

Submissions trim leading and trailing Unicode whitespace by default. The live
draft and its interior whitespace are preserved. Set `disable_prompt_trim` in
`sl_config_t` or call `sl_set_prompt_trim()` on the owner thread to change the
policy. Hosts with another input source can apply the same policy through
`sl_prepare_prompt()`, as the browser chat does before admission.

The editor supports multiline UTF-8, bracketed paste, inline completion,
host-owned status messages and a prompt queue. Hooks run on the editor's
owner thread. When either descriptor is redirected, input falls back to a
silent line reader. Use `sl_last_readline_status()` to distinguish EOF,
cancellation, interruption, suspension and errors.

| Guide | Use it for |
| --- | --- |
| [Editor behavior](docs/softline-spec.md) | Keyboard editing, completion providers, local queue policy, history, and OSC 8 hyperlinks |
| [Live output](docs/softline-mdf-stream-design.md) | Streaming an external renderer above the prompt and handling terminal resize |
| [Queue backends](docs/queue-backends.md) | An external queue authority, reconnects, and the opt-in libcbor integration |
| [Image paste](docs/image-paste.md) | Linux Ctrl+V, streaming uploads, and host acknowledgement |
| [Terminal handoff](docs/terminal-handoff-design.md) | Local and remote shells, PTY sessions, and raw-mode recovery |
| [Transcripts](docs/transcripts.md) | Background output with native pager search and browser scrollback |
| [Web frontend](docs/web-frontend.md) and [browser terminal](docs/web-terminal.md) | HTTP/WebSocket host integration, replay, and xterm.js |
| [Lua API](lua/README.md) | Lua 5.5 editor methods and callback contracts |

See the [changelog](CHANGELOG.md) for release changes.

The installed `<softline/softline.h>` documents the editor receiver, including
terminal handoff and transcript methods. `<softline/transcript.h>` declares
the matching transcript free functions. `<softline/terminal.h>` exposes the
independent server PTY receiver. `<softline/form.h>` defines host forms, and
`<softline/www.h>` exposes the opt-in web handler.
`<softline/cbor.h>` is a convenience include for applications that link
libcbor and supply a transport.

## Examples

| Command | What it runs |
| --- | --- |
| `make run-simple` | An ordinary multiline REPL |
| `make run-chat` | Local ANSI chat in the Gruvbox theme |
| `make run-chat-web` | The same local chat with both ANSI and browser views |
| `make run-chat-web-only` | The local example with a browser view |
| `make run-chat-remote-demo` | Queue owner, remote TUI and both WebUIs in one terminal |
| `make run-chat-queue-server` | The separate queue owner and its browser listener |
| `make run-chat-remote` | The remote ANSI client and its browser listener |
| `make lua-debug-simple`, `make lua-debug-chat` | Lua examples using the debug library |

With `make run-chat-remote-demo`, open the client at <http://127.0.0.1:8080>
or the queue owner at <http://127.0.0.1:8081>. Exiting the TUI with `/quit`
or Alt+Q stops both listeners and the queue owner.

For separate terminals, start the server first. Use `THEME=riced` to choose a
theme or `CHAT_QUEUE=remote` to run a themed C chat against the queue owner.
Interactive C targets run under the [terminal recovery launcher](docs/terminal-handoff-design.md#independent-launcher).

The C chat streams Markdown through libmdf and adds a chart to every third
simulated reply. The browser renders the same chart fences, with tile charts
shown as pies. Lua chat demonstrates the queue with plain text. The examples
register their own commands and completions. Try `/q` then Tab for `/quit`,
or `@REA` then Tab for `@README.md`. Right or Ctrl+F commits a directory and
previews its first child. When completion ends, the example strips `@` from
exact matches and preserves partial or unmatched text.

| C chat command | Effect |
| --- | --- |
| `/stream`, `/stream direct`, `/stream llm` | Toggle or select response pacing |
| `/demo` | Toggle simulated prompt typing in the TUI |
| `/status`, `/resume` | Inspect or resume paused work |
| `/approve [on\|off]` | Toggle or set conversation-wide automatic approval |
| `!sh`, `/shell` | Open a shell after the current turn finishes |
| `/quit` | Exit when the command is delivered |

Alt+S opens a shell at a turn boundary and restores the draft after exit.
Enter then `~.` ends a handoff locally. The remote example retries
disconnections while preserving the draft. See the guides for the
[browser commands and settings](docs/web-frontend.md#run-the-examples)
and [remote queue settings](docs/queue-backends.md#two-terminal-demo).

## Terminal-native chat

Set `config.startup_banner` before calling `sl_create_with_config()`. The
first live TUI output stream displays this NUL-terminated string before any
replay or live output. The banner may span multiple lines. Softline adds
a final line break when needed and borrows the string until that stream
opens or the editor is destroyed.

```c
sl_config_t config;
sl_t *sl;

sl_config_init(&config);
config.startup_banner = "Welcome to Softline\nType /help for commands.";
sl = sl_create_with_config(&config);
if (sl && sl_output_stream_begin(sl) == SL_OK) {
    /* Feed replay and live output here. */
    sl_output_stream_end(sl);
}
sl_destroy(sl);
```

Use a persistent output session to stream above a bottom-anchored prompt.
The renderer owns formatting and the terminal owns scrollback. Softline
tracks the output position, anchors the prompt at the bottom and updates its
owned rows without querying the terminal cursor.

```c
sl_output_stream_begin(sl);
/* On the owner thread, pass each renderer sink emission to this call. */
sl_output_stream_write(sl, bytes, length);
/* After finishing the renderer document: */
sl_output_stream_end(sl);
```

Check each return value. To lend the TTY to an external pager, call
`sl->output_stream_end_for_handoff(sl)` after the editor returns. It clears
the complete prompt frame for that close and preserves the draft and prior
output. Reopen the stream after the pager returns. For a built-in local shell
or a host PTY adapter, `terminal_local` and `terminal_handoff` manage the
stream boundary themselves. See the [terminal handoff guide](docs/terminal-handoff-design.md#terminal-and-output-ownership).

At a settled resize boundary, call
`sl_output_stream_reconcile()` before resuming a synchronous producer.
`sl_output_stream_write_quoted_prompt()` writes literal submitted text with
a themed prefix. Softline can also present finite output using
`sl_print_above()`. See the [streaming and resize contract](docs/softline-mdf-stream-design.md).

## Host forms and approvals

Use `<softline/form.h>` to describe a request with an
ID, requesting service, review message, optional typed fields, and per-request
actions. A zero-field request is a confirmation. The default choices are
Approve, Decline, and Cancel. With fields, the first choice is Submit.

On the terminal, call `sl_form_open()` on the editor owner thread to queue a
request. Call `sl_form_focus(form)` to show a specific confirmation, question,
or form, including from a watch callback. Softline processes buffered and
deferred keys in the current view and finishes any bracketed paste before
switching focus on redraw. If the host withdraws the visible form, even
between reads on a live stream, Softline discards buffered form input and
the rest of any bracketed paste before accepting fresh input in chat. Suspending
and resuming the editor preserves both paste handling and pending focus.
Ctrl-C still reaches the host binding or interrupts the read.
Alt+A cycles through host requests in arrival
order, then reviews the oldest held queue or steering prompt. Escape returns
to the chat draft. The editor keeps each answer draft and caret when cycling,
and agent output and queue work continue.

Softline displays the active request in a full-width terminal dialog with
shortcuts above the request and its prompt at the bottom. Agent output
continues above it. A preview longer than the available dialog rows is also
shown once in normal scrollback on the same gray background.
Hosts can pass a Markdown renderer to `sl_form_open()` for conversational
questions. The chat demo uses libmdf. Terminal request dialogs use the
`?` prompt. Enter sends an answer when the host supplies an
`SL_FORM_ANSWER` action. In other editable fields, Enter advances to the
next field or action. Tab and Shift+Tab move forward and backward between
fields and actions. Use h/l or the arrow keys to navigate buttons and `x`
to activate the focused button. Space selects a value in a choice field.
In both the TUI and WebUI, **Alt+C** sends the focused request's
`SL_FORM_CANCEL` action without field values, even if a required field is
empty. The default actions include Cancel. For custom actions the shortcut
is available only if the host supplies Cancel. **Escape** returns to chat
and leaves the request pending. The host can withdraw any request with
`sl_form_close()` and `sl_www_dismiss_form()` for its browser viewers.
Call `sl_form_close()` after an accepted result to release the TUI handle.

To suggest answers, set `options` and `option_count` on the single
`SL_FORM_TEXT` field of an `SL_FORM_ANSWER` question. Each preset starts on
a new line and wraps beneath its first word. The final row is a write-in
editor with an **Other…** placeholder that disappears as you type.
On short terminals the selected answer takes priority over the shortcuts.
Use ↑/↓ or Ctrl+P/Ctrl+N to move. On a preset, p/n also move.
In the TUI, Tab and Shift+Tab cycle only through answers, including the
write-in. Press `x` on a highlighted preset to save or clear it as a draft.
The WebUI also offers **Save preset draft**. Enter sends the selected label
or typed text directly. If the host supplies Decline actions, Alt+D reveals
them in the prompt. Use h/l
or Left/Right to move, `x` to choose and Tab to return to the answer.
Moving away and back keeps the draft and caret, even if the host rejects
a preset in between. Choosing a different answer or editing the write-in
clears the previous rejection. Use `SL_FORM_SELECT` for a closed list of
option IDs.

On the WebUI, send the same descriptor with `sl_www_show_form()` to the
selected peer. Decode responses with `sl_www_form_result()`. The host binds
each decision to its pending request and authorized peer and owns any resulting
side effect. The WebUI labels pending questions, forms, and approvals above
the composer. Click a request or press Alt+A to open it. Both frontends keep
confirmation previews literal and let the host report field validation errors.

Call `sl_form_draft_state()` on the terminal editor's owner thread to check
whether the operator has started an answer. For the WebUI, call
`sl_www_check_form_draft()` on each relevant connection and match the reply
with `sl_www_form_draft_state()`. A nonempty edited write-in or a deliberately
saved preset counts as a draft. Default answers and browsing leave the
question untouched. The query leaves answer text and caret in the frontend.
See the [form event contract](docs/web-frontend.md#host-forms).

The web demos schedule automatic samples after the first completed response.
In the remote demo, the queue owner shares pending requests with the TUI and
both browser listeners. Try `/form choice` for the branch presets and write-in
answer. Use `/form approval`, `/form question`, `/form fields`,
or `/form yes-no` to open a sample immediately. Set `CHAT_FORM_DEMO=0` when
starting the local demo or queue owner to disable automatic samples. Approval
samples use example recipients and attachments.

For a conversational question, use `sl_format_answer_prompt()` with the
question and the collected answer. The result is one prompt in this format.
The host sends it through its usual submission path.

```markdown
> Which branch should we target?

trunk
```

## Prompt queueing

Enable the local queue and call `sl_next_prompt()` to receive application
work with its source. The default profile binds Tab to queueing and Alt+E
to editing. Use the queued-turns profile with `sl_set_status_busy()` to
queue Enter during a turn and preserve Alt+Enter steering. Set manual
delivery to consume eligible entries at host-selected boundaries.

```c
sl_set_prompt_queue(sl, 1, 64, 3);
sl_set_prompt_queue_profile(sl, SL_PROMPT_QUEUE_PROFILE_QUEUED_TURNS);
sl_set_prompt_queue_delivery(sl, SL_PROMPT_QUEUE_DELIVERY_MANUAL);
```

The 500 ms default preview delay affects display only. A visible queue
shows new arrivals immediately. Approval, edit and connection controls
appear immediately. See the [local queue contract](docs/softline-spec.md#prompt-queue)
or the [external authority guide](docs/queue-backends.md).

## External events while editing

Register an application-owned descriptor with `sl_watch_add()` to receive
nonblocking worker or transport events on the editor owner thread. Use the
callback to drain bounded work, feed output, update status, or advance queue
state. The application owns the descriptor and removes the watch before
closing it.

## Status lines

Status lines and their message row are host-controlled. Enable the status
line, set its elements, and update or clear a reasoning message as work
progresses.

```c
static const char *const status[] = {"model", "ctx 36%", "demo/project"};

sl_set_statusline(sl, 1, 0);
sl_set_status_elements(sl, status, sizeof(status) / sizeof(status[0]));
sl_set_status_message(sl, "Thinking...");
sl_set_status_message(sl, NULL);
```

Set the presentation with `sl_set_prompt_theme()`. The element limit,
prefix, palette roles and busy markers are documented on the corresponding
`sl_set_status_*` declarations.

## Build and test

```sh
make build
make test
make test-terminal-cache
make deps DEPENDENCY=libmdf
make deps DEPENDENCY=lua PRESET=debug
make asan
make valgrind
make package-consumer-smoke
make lua-test
make prerelease
```

On native x86_64 Linux, `make test` provisions checksum-pinned GTK/VTE,
Xvfb, keyboard, font and clipboard test tools from the lifecycle's shared
verified archive cache. `make deps-terminal-tests` prepares them independently.
The cache is selected by `CPKT_DEPENDENCY_CACHE`, otherwise
`${XDG_CACHE_HOME:-$HOME/.cache}/cpkt/deps`; every reused archive is
hashed. Repository-local extraction and runtime staging are disposable under
`.cache/deps-build/x86_64-linux-gnu/terminal-tests` and
`.cache/deps/x86_64-linux-gnu/terminal-tests`. No package manager installation
or maintainer scripts run, and none of these tools enter the shipped libraries.

The C examples, integration tests and local Lua tests use the checksum-pinned
libmdf 0.24.0 SDK. CMake requests the 0.24.0 API baseline and links the SDK's
imported target. Installed Softline packages have no external libmdf requirement.

The pinned native tools use a dated official Ubuntu archive snapshot, an explicit
source exception for test tools recorded with versions, URLs and SHA-256 hashes
in `cmake/terminal-tests/archives.json`, including their libc, compiler runtime
and desktop library closure. Provisioning verifies every ELF dependency and
imported libc symbol version is staged. Host GTK/GLib/X11 installs are not
required. Configured CTest tests retain the prepared environment in the build's
CMake cache, including after ordinary reconfiguration by `make build` or
`make run-chat` and for direct `ctest --preset debug` runs. Terminal tools and
the test interpreter run through the cached loader; fixture children, host
build tools and shell utilities retain their own runtime.
The staged Xvfb keyboard compiler lookup is relocated to the staged `PATH`;
the verified archive remains immutable. Font caches and temporary test workspaces
live under `build/terminal-test-tools`. `make test-terminal-cache` checks offline
reconstruction, corrupt archives, interrupted staging, runtime isolation and
rejection of missing runtime libraries or libc symbol versions.
Transient archive transfer failures are retried up to three times; partial or
unverified downloads never become cache entries. Other hosts retain existing
native test-tool discovery.

The compiled example-test runner uses a fresh private history directory under
its configured build directory on every invocation, including direct and
Valgrind runs. It overrides inherited `SOFTLINE_HISTORY_DIR` and does not touch
the caller's normal chat history. These test stores remain available for
diagnosis until `make clean`.

The native glibc Debug suite runs application workers with 128 KiB default
stacks. The libmdf streaming integration checks the Softline owner and its
nested renderer, a separate reader with an explicit stack size, and guard
access on each thread.

Every project-owned C target is compiled as C89 with POSIX terminal APIs.
For editor setup, run `make build-debug` to prepare the dependencies, generated
headers and `build/debug/compile_commands.json`. The checked-in `.clangd` uses
that database and enables `-fparse-all-comments`. Write API hover text as an
ordinary C89 `/* ... */` comment immediately above its declaration. Downstream
clangd setups can add the same flag to display the installed header comments.
Clangd uses the declared parameter names for signature help at call sites.
`make test-clangd` verifies configuration/database discovery and semantic parsing
of representative implementation files and installed headers.
`make test-public-header-docs` checks documentation coverage
for installed C declarations. Lua usage and callback contracts are documented in
[lua/README.md](lua/README.md) and the facade's source comments.

Shared builds use `SOFTLINE_ABI_VERSION=9` for SONAME/SOVERSION. The form
receiver exposes a query for unsubmitted conversational answers.
Rebuild C and Lua consumers against the matching header and
library. The source fixes the ABI independently of the release version.
Reconfiguring an existing
build discards any obsolete cached ABI value before generating library names
and installed metadata. An untagged Linux build uses the ABI version in its
shared library filename so an older SONAME keeps its original backing file.

Builds require no installed cpkt CLI, cpkt SDK or cpkt checkout. The standalone
lifecycle helper scripts are vendored here; their `cpkt-*` filenames and shared
cache namespace follow the lifecycle skill. Source archives include those helpers
and do not need an installed skill. Installed-consumer checks disable cpkt package
discovery and restrict pkg-config lookup to the installed Softline SDK.

Linux debug, sanitizer, Valgrind, package-consumer, and release package
builds use the pinned native GNU Bootlin toolchain. The current pinned Bootlin
compiler executables are x86_64-hosted, so ordinary Linux lifecycle work is
supported on native x86_64 Linux hosts. Unsupported Linux hosts fail closed
rather than selecting host compilers or binutils. The release matrix ships the supported Linux target artifacts
(`x86_64`, `aarch64`, and `armhf`, each GNU and musl) from those pinned
toolchains. Fuzzing remains native `x86_64-linux-gnu` only.
Host `clangd`, `clang-format`, Valgrind, Lua 5.5, LuaRocks, and packaging
utilities are development tools; the C compiler, linker, archiver, and sysroot
for project-owned Linux release builds come from the lifecycle toolchain
resolver.

The standard build, test, package, and fuzz targets prepare their pinned tools.
Package builds prepare only their selected targets. Linux-host Darwin builds
use the installed osxcross SDK and prepare its pinned host MIG tool. The fuzz
targets prepare AFL++ before configuration, and Lua's build fetches its pinned
source archive through CMake.

Local tests, examples, fuzzers, and temporary SDK consumers on supported x86-64
Linux hosts select the
Bootlin ELF interpreter and runtime libraries at link time, including in Release
builds. Run these executables directly. Their private runtime paths also cover
child executables and indirect library dependencies without exporting
`LD_LIBRARY_PATH` to host tools. Shipped SDK libraries and exported metadata do
not contain these local runtime settings.

The release guard inspects every ELF payload by file signature, including nested
archives, and rejects non-system interpreters, non-`$ORIGIN` runtime paths, and
embedded local or Bootlin collection paths. Malformed archives or failed ELF
inspection block verification. `make test-artifact-runtime` exercises positive
and negative packaged fixtures; it is part of `make test-all`.

Lua verification and examples use a local Lua 5.5.1 interpreter built with the
same selected collection. Its checksum-pinned upstream source archive is reused
from the shared dependency cache; disposable extraction state stays under
`.cache/deps-build/`, while the interpreter build remains under
`build/local-lua` (or `build/local-lua-debug` for debug workflows).
LuaRocks remains a host packaging tool. This runtime selection is not hermetic
execution and does not establish compatibility with older deployment libcs.

`make prerelease` performs incremental preparation: formatting, native Debug,
sanitizer, Memcheck, Lua, host, editor and installed-consumer checks, followed by
binary and Lua artifact rehearsals. Memcheck shares the Debug producer;
consumer install variants share matching library objects. `make release-matrix`
is binary-only, with a scoped checksum inventory under `build/package-state/`.
Its ordinary rehearsal may omit Darwin when osxcross is unavailable.
`make verify-release-archives` verifies the existing complete release manifest
and every source/Lua artifact and SDK it names, without regenerating checksums.
`make validate-luarocks` installs the generated source rock and runs it against
the matching native SDK archive with the interpreter prepared by `make lua-test`.

Set `SL_VERSION_OVERRIDE` for incremental candidate builds, for example
`SL_VERSION_OVERRIDE=1.2.3 make prerelease`. Preparation keeps release refs
unchanged. `make package-source-smoke` separately exercises the source archive.

`make release` is only for the final exact lightweight `vX.Y.Z` tag on a clean,
signed commit attached to the default branch resolved by `origin/HEAD`, without
a candidate version override. Complete implementation and review on one
development branch, then squash onto the local default branch before engineer
amendment/signing. Keep remote refs unchanged during preparation. The gate
verifies the signature, branch, tag, workstation tools, and cache locations.
It prepares the pinned toolchains and AFL++ and runs the Darwin compile/link
smoke check before `make clean`. It reuses that check while building fresh local
proof and all seven SDK targets. Delivered source supplies the native Release
lane. Cross lanes stay in the checkout. The complete checksum manifest must
include all source/Lua products and SDKs. Packaged Darwin bytes require target-correct Mach-O
inspection. A failed release stops; repair is a separate iteration.

An authorized release pushes the verified default-branch commit and
lightweight tag after the complete local gate passes. It publishes the
checksum-selected assets and verifies the remote inventory and digests.
Hosted native checks are optional diagnostics. Local osxcross supplies Darwin
release proof.

The `macOS tests` GitHub Actions workflow runs on manual dispatch for an
existing ref using a native Apple Silicon macOS runner. It builds the libraries
and examples, then runs the native CTest suite, including PTY handoff,
transcripts, browser host integration and libmdf streaming. X11 tests run
on Linux. The workflow does not publish releases or upload build artifacts.

Builds default to four jobs through `CMAKE_BUILD_PARALLEL_LEVEL`; set it explicitly
to choose another limit. Operational helpers and direct CMake configuration reject
symlinked `build/`, `dist/`, or `.cache/` roots and borrowed cache overrides.
Direct CMake binary directories must also resolve inside this checkout's
`build/`, `.cache/`, or `dist/`; in-source and external builds are rejected.
Cache overrides use this checkout's `build/` or `.cache/`, or the declared global
`${XDG_CACHE_HOME:-$HOME/.cache}/cpkt/{toolchains,deps}` caches. Staging and local
dependency paths must resolve inside this checkout before cleanup or extraction.
Source reconstruction (`make package-source-smoke` and final release) requires
the declared shared cpkt caches: checkout-local overrides would belong to the
parent checkout and cannot be reused by the extracted source. Incompatible
cache selections fail before extraction or release cleanup.

The lifecycle resolver selects the newest complete `arm64-apple-darwin25.x`
osxcross prefix, including installations with only dotted executable names.
It requires the prefix's `install_name_tool` and a usable local macOS SDK.
Set `OSXCROSS_ROOT` to select the installation, `CPKT_OSXCROSS_HOST` to select
a specific prefix, or `OSXCROSS_SDKROOT` to select an SDK by absolute path.
On Linux, `make test-host`, `make test-darwin-linker-route` and
`make test-lua-platform` prepare pinned host MIG for an explicitly selected
SDK. Without an override, unavailable Darwin checks are skipped. An unusable
explicit SDK selection stops the Darwin checks and packaging. When Darwin is selected,
standalone packaging compiles, links, and inspects a Mach-O smoke executable
before staging. A nonempty CMake cache setting for `CPKT_OSXCROSS_HOST`
takes precedence over the environment. Staging checks the selected compiler,
linker, SDK and arm64 architecture against the configured build. The producer
and extracted CMake and pkg-config consumers explicitly target arm64 regardless
of the wrapper default. Archive verification checks Mach-O headers in both
libraries, including static archive members, and all four consumer executables.
It uses the build's osxcross installation, wrapper and SDK when the Release build exists.
Without it, verification uses normal lifecycle discovery.

Linux clipboard protocol tests run without an X server. They check request and
reply sequence wraparound, I/O failures, final property deletion for direct and
INCR transfers, and byte preservation for a 17 MiB PNG transferred in small
INCR chunks. Short test deadlines cover silent peers, truncated replies, missing
selection/chunk/terminator events and continuous unrelated events/replies.
The optional X11 tests also exercise real clipboard owners and forwarded
displays.

Package smoke links fully static GNU and musl consumers with fatal linker
warnings. Linux X11 hostname lookup uses privately bundled MIT-licensed c-ares
1.34.9 (with its BSD-3-Clause sorting helper) in both static and shared libraries:
literal IPv4/IPv6 addresses (including IPv6 interface qualifiers), `/etc/hosts`,
then DNS configured by `/etc/resolv.conf` (including search
domains). It does not use libc NSS or load hostname modules. No additional
library is needed when linking `libsoftline.a`. Resolver symbols are private
and namespaced so callers may also link their own c-ares. Source provenance,
the small numeric-service patch, and the license are in `vendor/c-ares/`;
Linux SDKs install notices and provenance under `share/softline/licenses/c-ares/`.
Resolver sources are checked in; configuring/building never downloads c-ares.

Source archive smoke extracts and builds under the repository's `build/`,
independently of the caller's working directory or `TMPDIR`, and removes its
workspace on ordinary success or failure. The terminal/job runner owns the
whole operation and its cancellation; helpers stay in the foreground.

`cmake/softline.exports` defines the dynamic exports for `libsoftline`.
Build and extracted-package checks enforce this list for functions and data.
The verifier checks versions in installed headers, CMake and pkg-config
metadata, and the SDK manifest. It also checks the installed file inventory and
resolves links in the packaged guides.

Version/tag variations are tested in disposable Git fixtures without changing
active release refs. The signed release fixtures require Git SSH signing support
and `ssh-keygen`; their temporary keys and trust files stay under ignored `build/`.
No release version is reserved for a lifecycle test. The
Lua facade supports Lua 5.5 only; LuaRocks builds must select Lua 5.5.

For a released SDK, request the minimum Softline version your application
supports within its major.minor release line and link the installed target.
CMake accepts newer patch releases within that line.

```cmake
find_package(softline 0.24 CONFIG REQUIRED)
target_link_libraries(app PRIVATE softline::softline)
```

For an SDK installed from an untagged checkout, use an unversioned lookup.
Development installs report `0.0.0` unless you set `SL_VERSION_OVERRIDE`.

```cmake
find_package(softline CONFIG REQUIRED)
target_link_libraries(app PRIVATE softline::softline)
```

Plain C consumers can use the installed pkg-config metadata:

```sh
toolchain_env="$(./scripts/cpkt-toolchains.sh env x86_64-linux-gnu)" || exit
eval "$toolchain_env"
"$CC" $(pkg-config --cflags softline) app.c $(pkg-config --libs softline)
```

Lua 5.5 consumers can use the Lua facade from the LuaRocks package:

```lua
local softline = require("softline")
local sl = softline.new()
local line = sl:readline("softline> ")
sl:close()
```

For local development:

```sh
make lua-test
softline_lua_env="$(make lua-env)" && eval "${softline_lua_env}"
lua examples/simple.lua
```

To run the Lua facade and examples against the in-tree debug library:

```sh
make lua-debug-test
make lua-debug-simple
make lua-debug-chat
make lua-debug-chat THEME=riced
```

## Lineage

softline no longer vendors linenoise as a separate source file, but its design
and some code are derived from linenoise. The inherited BSD 2-Clause notice is
included in `LICENSE`.

## Persistent prompt history

Recording is opt-in. Attach a native store with a stable application key,
then choose manual `sl_history_add()` or automatic recording at acceptance.

```c
if (sl_history_open(sl, "my-app:project-id", NULL) == SL_OK)
  sl_history_set_auto_add(sl, 1);
```

The default native store is under `$XDG_STATE_HOME/softline/history`, falling
back to `$HOME/.local/state`. Use `sl_history_set_backend()` for custom
storage, or `sl_history_save()` and `sl_history_load()` for explicit
snapshots. See [history storage and recording](docs/softline-spec.md#history-storage-and-recording).
