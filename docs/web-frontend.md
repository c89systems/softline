# Web frontend

`<softline/www.h>` supplies an opt-in receiver, embedded HTML/CSS/JavaScript,
and locally served JetBrains Mono. It has no HTTP listener, worker, terminal
dependency, transcript store, or external native dependency. It can be used on
a local host, a remote queue owner, or both. All calls run on the host's owner
thread. Initialize with `sl_www_config_init()`; `enabled` defaults to zero.

## Run the examples

| Target | Views | Web port |
| --- | --- | --- |
| `make run-chat-web` | Local ANSI and browser | 8080 |
| `make run-chat-web-only` | Local browser only | 8080 |
| `make run-chat-remote-demo` | Remote ANSI client and queue owner together | 8080 and 8081 |
| `make run-chat-queue-server` | Shared remote conversation owner and browser | 8081 |
| `make run-chat-remote` | Remote ANSI client and browser | 8080 |

The printed `WEB` URL identifies the loopback listener. `WEB_PORT` and
`QUEUE_WEB_PORT` override the Make defaults. Direct binaries require
`SOFTLINE_WEB=1`; `SOFTLINE_WEB_PORT=0` selects an ephemeral port. The local
web targets and queue-server target run in `build/`, so completed images land
there by default. `SOFTLINE_CHAT_IMAGE_DIR` changes backend storage;
`SOFTLINE_CHAT_IMAGE_MAX_BYTES` changes the enforced default of 32 MiB.
Remote-client browser uploads go to the remote queue owner's image store.

Every third simulated response contains a randomized libmdf chart fence.
Horizontal bars, vertical bars and pies appear in shuffled groups, so nine
responses show all three kinds. ANSI and every attached browser receive the
same chart source and data. The plain-text Lua queue example remains separate.
The C web demos also show a command start, a busy warning, a reply, resumed
output, a completion receipt, and a diff on replies 1, 4, 7, and so on. See
[feed labels and timestamps](#feed-labels-and-timestamps) for the event format.

`SOFTLINE_WEB_TITLE`, `SOFTLINE_WEB_WELCOME` (Markdown), and
`SOFTLINE_WEB_BANNER` (trusted host HTML/SVG in the welcome area) customize the
examples. The demos show the rotating C89 Systems cube above “Welcome to
softline” by default. The cube holds still with reduced motion and uses a
static mark when WebGL is unavailable. Set `SOFTLINE_WEB_WELCOME=''` to leave
the text empty or `SOFTLINE_WEB_BANNER=''` to hide the logo.
Local web demos keep startup tips in the terminal. Automatic requests in the
local web demos and automatic forms on the remote queue server start after the
first chat response finishes. Use `/form` to request a sample immediately.
`SOFTLINE_WEB_HEADER` optionally supplies trusted HTML, SVG or image
markup in the upper-left toolbar; that area is hidden and unbranded by default.
Use F9 or **Hide toolbar** and **Show toolbar** in the `+` menu to toggle the
toolbar. F9 also works from the embedded terminal. The toolbar's **Margin**
selector offers None through Extra large and insets the chat and composer.
Extra large uses 24% of the available chat width on wide layouts, with smaller
vertical margins. The terminal and transcript use the workspace edges.
The **Width** selector controls the conversation and prompt together. Standard
caps them at 820 px. Wide targets 75% of the chat column before margins, with
820 px as its minimum target. Medium is halfway between. All three fit within
the selected chat margins. Toolbar visibility, margin size and width are saved
in the browser.
Set `SOFTLINE_WEB_ANIMATIONS=1` to try the animated page in any browser chat
example, for example `SOFTLINE_WEB_ANIMATIONS=1 make run-chat-web-only`.
`SOFTLINE_QUEUE_DISPLAY_DELAY_MS` defaults to 500 and affects only Q/S/pending
visibility. Admission, execution, acknowledgement, and FIFO have no delay.
New rows show immediately while the queue is already visible; approval rows,
connection errors, and host status remain immediate.

The mock listener in `examples/www_mock.c` is example/test support. It is not
installed, exported, or linked into libsoftline. It accepts eight loopback
connections, uses bounded buffers and no threads, and drops lagging browsers
so they can reconnect and replay without blocking the terminal or producer.
Open the listener through `127.0.0.1` or `localhost` using its configured port.

## Host integration

Mount the receiver at a route ending in `/`, such as `/chat/`. Redirect
`/chat` to `/chat/`. Strip that prefix before asset lookup. The public receiver
methods and matching free functions are equivalent:

```c
sl_www_config_t config;
sl_www_t *web;
sl_www_config_init(&config);
config.enabled = 1;
config.animations = 1; /* Optional animated browser page. */
config.action = host_action;
config.binary = host_image_chunk;
config.replay = host_replay;
config.context = conversation;
web = sl_www_create(&config);
/* GET/HEAD /chat/<path>: web->asset(web, "/<path>", &asset).
 * Supply asset.content_type and asset.length; HEAD omits the bytes.
 * WebSocket /chat/events: use the server's public WebSocket handshake.
 * On open: web->connect(web, peer, last_sequence).
 * On text: web->message(web, peer, bytes, length, send_frame, peer).
 * On binary: web->binary(web, peer, bytes, length, send_frame, peer).
 * On close: retire peer replay work and cancel its unfinished image source.
 */
```

Set `config.animations = 1` before `sl_www_create(&config)` to serve the animated
chat page. The setting defaults to zero. The handler adds the separate motion
stylesheet and module to the page it serves at `/`. The composer moves into
place on the first successful send, the first message delivered to the feed,
the first visible queue entry or approval, or when opening a shell. The welcome
banner and text dip briefly and accelerate upward out of the viewport. Typing
in the draft leaves the welcome in place. After replay, an empty conversation
shows its welcome and a conversation with history or queued entries opens
directly in the docked layout. User bubbles glide and fade into place. The
shell split opens from the bottom and the transcript split opens from the
right, or from the top when stacked on narrow screens.
Both splits collapse toward the same edge when closed. The shell is asked to
stop as soon as its pane begins closing.
The conversation fades and blurs at the top once scrolled away from the start,
and at the bottom while the jump-to-latest arrow is visible.
The arrow fades in and out at the bottom of the feed. The approval list and
its details expand and collapse above the composer.
While following a streamed response, the viewport eases into the extra space
as each line appears. Scrolling back lets you read earlier output. The
jump-to-latest arrow scrolls smoothly to the bottom when animations are enabled.
The motion respects the browser’s reduced-motion preference. Sending and paced
typing keep their usual timing.

For Kore, use `http_response_header`/`http_response` for immutable assets and
`kore_websocket_handshake` with connect/message/disconnect callbacks for events.
The write callback sends one bounded JSON event through
`kore_websocket_send(..., WEBSOCKET_OP_TEXT, ...)`. Do not collect a whole model
response for an HTTP response. The host owns origin/authentication checks,
connection lifetime, routing, scheduling, backpressure, history, and replay.
Softline never calls Kore or assumes a particular server or HTTP version.

Configuration strings are copied at construction. Custom asset descriptors,
paths, MIME types, bytes, and callback contexts are borrowed until destruction.
Set `config.header` to optional upper-left toolbar HTML, for example
`<a href="./"><img src="./logo.svg" alt="My project"></a>`. NULL, empty or
whitespace-only headers hide the area without reserving space. The existing
`config.banner` independently controls welcome-area branding. `config.welcome`
accepts Markdown and defaults to empty. NULL and an empty string both leave
the welcome text blank. Toolbar graphics fit within a 32px height and the
available toolbar width.

Header and banner HTML are trusted host input; Markdown/model output is rendered as text
and safe DOM elements. Optional graphics are custom assets registered in
`config.assets`. To run a scripted banner, serve its HTML and scripts as
custom assets and reference the page with a sandboxed iframe in
`config.banner`. Use the `welcome-banner-frame` class and equal width and
height attributes for a square banner that shrinks to fit above the composer.
Configuration text is bounded by the event encoder's 8192-byte
aggregate limit. Constructor failure returns NULL. The `images` configuration
hint is enabled only when a binary callback exists. The handler also serves
`image_bytes` from the public upload settings. Hosts enforce their limit on
every upload.

Action callbacks borrow decoded UTF-8 form fields for the call. Field names
are ASCII identifiers. Duplicate fields, malformed escapes, NUL, invalid UTF-8,
more than 16 fields, fields over 128 KiB, and oversized requests are rejected.
Binary callbacks receive at most 8192 bytes. Reentrant receiver calls are
rejected; enqueue host work if it would reenter the same receiver.

`sl_www_emit()` encodes **one bounded event**, calls the writer once, and keeps
no history. `SL_OK` consumes that frame; `SL_ERROR_NOT_READY` consumes none.
Retry the frame or disconnect/replay. Emit response deltas as bytes arrive;
never collect a complete response to simulate streaming. Each event permits
16 fields and 8192 aggregate value bytes. Values are UTF-8 JSON strings;
`type` and optional `seq` are reserved. Base64 permits a producer's byte chunks
to split UTF-8 characters while keeping each JSON frame valid.

To simulate one prompt in a browser, call
`receiver->simulate_prompt(receiver, writer, writer_context, text, options)`
or `sl_www_simulate_prompt()` with the writer for one live chat connection.
The shared `sl_prompt_simulation_options_t` specifies milliseconds before
typing, between visible characters, and before submission, plus queue or
steer intent. Zero typing delay inserts the full text in one operation.
The browser needs an unlocked composer. It clears whitespace-only drafts and
preserves drafts with content by declining the simulation. After the final
delay it uses the normal send action. A draft edit or successful manual send
takes over the composer. Escape cancels and clears simulated text. Navigation,
queue editing, and terminal handoffs can run while typing when the host allows
concurrent prompt input. The browser declines simulations during replay with
reason `synchronizing`. A host prompt lock, a replaced draft, or an image
attachment in progress stops automatic submission. Delivery is transient and
a disconnect or session change cancels unfinished automation.

For optional feedback, call
`receiver->simulate_prompt_tracked(receiver, writer, writer_context, id, text, options)`
with a fresh simulation ID and the selected peer's writer. The browser sends
advisory `simulation_status` actions to the existing `sl_www_action_t` callback.
Match each report against the host-owned `peer` and the simulation ID. The
method returns `SL_OK` when the writer consumes every frame. A missing browser
report leaves the outcome unknown. The browser drops reports if the socket
is congested or has changed, and the host decides whether to surface them.

| Status | Meaning |
| --- | --- |
| `started` | The browser accepted the complete request and scheduled its start. |
| `declined` | The request could not start. `reason` describes the condition, such as `draft_present` or `prompt_locked`. |
| `cancelled` | The browser stopped the request. `reason` can identify manual input, host cancellation, or a failed submit. |
| `submitted` | The browser sent the ordinary queue or steer action. `request` is that action's existing request ID. The normal `accepted` or `error` response describes admission. |

Call `receiver->cancel_prompt_simulation(receiver, writer, writer_context, id)`
with the same writer and ID to stop a pending or active simulation.
The browser leaves any inserted text in the composer and ignores the command
once the simulation has submitted. Use IDs of
1 to 64 ASCII letters, digits, underscores, or hyphens. Send each tracked
simulation and cancellation directly to the peer as transient events.
The matching free functions are `sl_www_simulate_prompt_tracked()` and
`sl_www_cancel_prompt_simulation()`.

## Browser event contract

All JSON values below are strings. Replay cursors are opaque strings assigned
by the host's history owner. Bind them to the session epoch: the examples use
`epoch.sequence` and reset/replay from the beginning for foreign, missing or
expired cursors. A bare number never authorizes replay across host restarts.
Replies may omit `seq`.

Hosts that replay history or a queue snapshot send `replay_begin` before
`session`, `reset`, and any restored content for that peer. Send `replay_end`
after delivering the retained feed and current queue projection, including for
an empty conversation. Deliver later live feed and queue events after that
boundary. Emit both markers with `sl_www_emit()` and zero fields. The browser
uses the boundary to select its initial layout without animating restored
content. A host that provides live events only can send `session` directly.
The composer is available for drafting from the first render. On reload the
client restores the last known position before requesting replay. Replay
updates that position if the conversation changed. Drafting remains available
during replay. The WebSocket connects independently of the page settings in
`config.json` and the transcript renderer. The composer shows the connection
status until submission is available.
Completion is available once the browser receives `session`. Draft image uploads
also become available at that point when the session announces a positive
upload limit. For ID-only sessions, the browser uses the limit and upload
support from `config.json` once they load. The configured queue delay is measured
from each pending row's first complete snapshot, including snapshots received
before the settings load. Rows subject to the delay wait up to two seconds
for the settings result. If the request fails or times out, the browser uses
the 500 ms default from the original arrival. Restored forms become available at `replay_end`,
together with prompt submission, queue actions and automatic retries. Live-only
connections become ready at `session`.
The browser starts a 10-second timeout when it starts a WebSocket connection.
Opening the socket and receiving each event renew the timeout until
synchronization completes.
An interrupted replay or timeout retries with an empty cursor. A replay
requested with an empty cursor replaces retained output and keeps the draft.

See [read-only terminal transcripts](transcripts.md#web-handler) for
`transcript_*` event fields, source geometry, and reconnect behavior.

| Event | Fields and behavior |
| --- | --- |
| `session` | `id`: host epoch. Optional `image_bytes` overrides the page's upload settings. A positive value enables uploads with that byte limit. Zero disables uploads. `disable_auto_resend=1` disables automatic retries on same-epoch reconnects. |
| `replay_begin`, `replay_end` | Peer-scoped replay boundaries with no fields. |
| `capabilities` | `edit=1` enables revision-checked queue edits. Announce `edit_promote=1` to also support saving and sending an edit in one action. Optional `terminal` is a same-origin absolute path to a terminal page. Optional `terminal_unlock_command` is a single-line host command. During an automatic terminal lock, the `+` menu sends that command through the normal prompt handler and preserves the draft. |
| `prompt_trim` | `enabled=1` selects trimming of Unicode whitespace at both ends of submissions. `enabled=0` preserves it. The host announces the policy on connect and when it changes. |
| `reset` | Optional `text`; clear the retained transcript and queue before replay |
| `begin` | `id`, `role` (`user`, `assistant`, `note`), optional `format`, `copy=0/1`, `timestamp`, `label`, and `tone` |
| `delta` | `id`, `role`, `text` or `encoding=base64` plus `data`; append incrementally. Diff messages can set the row `kind`. Carry the message settings when a delta can open a message during replay. |
| `end` | `id`; finish the content renderer and UTF-8 decoder |
| `queue_begin`, `queue_end` | Atomic queue projection boundaries |
| `queue_item` | `id`, `revision`, `mode=queued/steer/pending`, `held=0/1`. Set `stopped=1` to offer explicit promotion of a paused entry. |
| `queue_text` | `id`, `encoding=base64`, `data`; bounded text chunks |
| `status` | Host-owned `text`, `busy=0/1`, and `generating=0/1`. Set `generating=1` to offer **Stop response** during an active response. Include an opaque `generation` token that stays constant throughout that response and changes on each new response. The reserved status line ellipsizes long text and exposes its full value in the title. |
| `prompt_state` | Host-owned `disabled=0/1`, optional tooltip `text`; dim/lock the composer while retaining the draft, scrolling and feed. Send current state during reconnect/replay; optional `view` targets one browser |
| `terminal_state` | Atomic host snapshot: `active` is the conversation-wide active/initializing handoff count, `disable_prompt=0/1` selects automatic prompt locking (default `0`). Count both TUI and browser sessions; publish on lifecycle or policy changes and replay current state |
| `completion_provider` | Host registration: one-character `trigger`, `scope=start/word`, `strip=0/1`, `expand=0/1`. Send the current registrations after `session` on each connection. |
| `complete` | `request`, raw full `candidate` including trigger; explicit `+` menu also uses canonical `value`, `label`, `description`, UTF-8 byte `start`/`end`, optional `continue=1` |
| `complete_end` | `request`, `status=ok/declined/error`; ends a provider request with its candidates, a silent decline, or an error |
| `simulate_begin`, `simulate_text`, `simulate_end` | Timing, text chunks, and commit boundary for a prompt simulation. Tracked requests carry the same `id` on all three events. |
| `simulate_cancel` | `id` identifies the pending or active tracked simulation to stop. |
| `accepted`, `error` | `request` and optional `text`. An optional `view` targets one draft owner. An edit error can include the saved `revision` when the edit succeeded but the response could not start. |
| `image_credit` | `id`; one more bounded binary chunk may be sent |
| `image_done` | `id`, absolute backend `path`; insert only into the originating draft |
| `image_error` | `id`, `text`; cancel the operation and keep the draft |

Set `disable_auto_resend=1` on the initial `session` event of each connection
when the host may lose request deduplication state without changing its epoch.
Send the setting together with `id` via `sl_www_emit()` so it applies before
the browser decides whether to retry. For example, the session event can be
`{"type":"session","id":"conversation-epoch","disable_auto_resend":"1"}`.

With this setting, queued prompts, steers, and queue edits awaiting a receipt
move to the `+` recovery menu as **Delivery unconfirmed.** The browser also
recovers unconfirmed text after an epoch change. Selecting a recovery entry
restores its text to the composer for inspection and deliberate submission.
The browser retains up to 32 recovery entries in the current tab. The host owns
receipt lookup and may send `accepted` or `error` with the original browser
request ID in the same epoch to resolve an unconfirmed entry. Acceptance removes
the entry, and rejection keeps the text available for recovery.

Browser text frames are URL-encoded actions:

- `send`/`steer`: `view`, unique `request`, monotonic `request_seq`, `text`.
- `simulation_status` carries `view`, simulation `id`, `status`, and optional
  `reason` or submission `request` as described above. Treat it as advisory and
  return `SL_OK` from the action callback to acknowledge handling it locally.
- `complete`: `request`, `text`, UTF-8 byte `cursor`, `all=0/1`. Inline
  completion supplies UTF-8 byte `start`/`end` and `resolve`: initially the
  registered trigger, then an explicitly requested continuation prefix. Return
  the entire inventory for that prefix followed by `complete_end`, even when
  current typed text matches only a subset. To veto a trigger in the supplied
  draft context, return `complete_end` with `status=declined` and no candidates.
  For the explicit `+` menu, answer
  `all=1` by enumerating candidates from the same registrations used by the TUI.
  A lazy provider can offer its root with `continue=1` and resolve children when
  selected, as the examples do for filename completion.
- `approve`/`reject` use `id` and `revision`. `cancel` stops current generation
  and pauses the backlog. If a host supplies a `generation` token in `status`,
  the browser includes it in `cancel`. The response owner checks the token
  against its active generation before stopping or pausing. Report the owner's
  outcome under the same `request` ID. A remote frontend waits for the owner
  before acknowledging Stop.
- `promote`: `view`, unique `request`, monotonic `request_seq`, and the paused
  entry's `id` and `revision`. The queue owner checks that the entry is still
  paused and available, and keeps the remaining backlog paused. Reusing the
  request identity after reconnect reports the original outcome, including a
  rejection. A deliberate new attempt uses a new identity.
- `edit`: `view`, unique `request`, monotonic `request_seq`, `id`, `revision`,
  replacement `text`. Preserve identity, position and approval hold. Preserve
  Q/S intent and stopped state on save. With `promote=1`, set steering intent
  and release this entry's stop when the send succeeds or is scheduled.
  Acknowledge only after the backend accepts the edit. If the edit was saved
  but the response could not start, report the saved revision in the error so
  the open dialog can retry. If the local demo later fails to deliver an
  acknowledged edit at a response seam or start a new response for it, it
  pauses the queue and keeps the edit available for a deliberate retry.
- `image_begin`: unique `id`, `media_type=image/png` or `image/jpeg`, `filename`,
  exact `size`; wait for credit, send bounded binary chunks, then `image_end`.
  `image_cancel` carries the same `id` and is valid before BEGIN is delivered.

### Host forms

`sl_www_show_form()` sends a transient request to one host-selected browser
connection. It emits `form_begin`, bounded `form_text` events carrying the
review message, `form_field` and `form_option` definitions, explicit
`form_action` choices, and `form_end`. The operator can act only after
`form_end`. If the writer rejects a frame, the host can resend the full
request. Send form events separately from conversation history and replay
current pending requests only after authenticating the connection again.

The browser labels pending approvals, questions, and forms above the prompt
queue. Open a review with its button or use Alt+A to cycle and Escape to
return to chat without responding. With focus inside the panel, Alt+C
(Option+C on macOS, including layouts that produce `ç`)
sends the action whose kind is `cancel`, using its host-defined ID and
omitting all field values. Without that action, Alt+C has no effect on
the request. Each question keeps its draft and selection while cycling.
The conversation and editor continue while forms are pending. Confirmation
previews are literal. A request with an `answer` action renders the question
as Markdown and shows a themed answer editor. With `form_option` events on
its single text field, the editor lists the answers vertically. Each label
wraps independently. The final row is a text area with an **Other…**
placeholder. Use ↑/↓ to move. Selecting the last row focuses it immediately.
Opening or returning to a choice question scrolls its selected answer into
view within the panel. A validation error appears immediately above the
selected answer and stays with it when the question reopens.
If the host rejects the whole request, the panel reveals the message
without moving the surrounding conversation. On a choice question the
message appears beside the selected answer, including when the operator
reopens the question after a rejection. If keyboard focus is still in the
panel, it returns to the answer so the operator can revise and resubmit it.
Focus outside the panel stays where the operator moved it. Selecting
another answer or editing the write-in clears the previous rejection.
Cycling to another request preserves the write-in
text and caret even when a preset is selected.
Press `x` on the highlighted preset or use **Save preset draft** to keep
that choice as a draft. Activate the same control again to clear the saved
preset. Arrow navigation leaves saved answers unchanged.
Enter sends the selected label or typed answer as the field text.
Shift+Enter inserts a newline in the text area.
Click an approval action, or use h/l or the arrow keys to reach it and `x`
to choose. The browser sends one `form_result` action
with `id` and `choice`. Collecting actions
also send each supplied value in an `f_<field-id>` field. Text and numbers
use their UTF-8 representations, booleans use `true` or `false`, and
multi-select values contain LF-separated option IDs. Empty fields are omitted.

Match the authorized peer and pending request ID before calling
`sl_www_form_result()` with the exact request descriptor. Apply schema or
business validation in the host. On acceptance, retire the pending request
and call `sl_www_dismiss_form()` for its viewers. On rejection,
`sl_www_form_error()` restores the controls and preserves entered values.
Pass a field ID to focus its error. Check for stale, expired or duplicate
responses before performing a side effect. A disconnect hides the local form.
When the same host session re-announces the same request, the browser restores
unsent field values. A completed replay drops drafts for requests the host no
longer lists. The operator opens the form again to review or submit its values.

For a retirement decision, call `sl_www_check_form_draft()` on each
authorized, synchronized connection that can answer the pending question.
This sends a transient `form_draft_check` with `id` and a fresh `check` ID.
The browser reads its current local editor and sends a `form_draft` action
with the same IDs and a `state` of `untouched`, `draft`, or `unavailable`.
The action carries the normal browser `view`. Identify the connection from
the transport's `sl_www_request_t.peer`.

Match each reply to the pending connection, form ID, and check ID before
calling `sl_www_form_draft_state()`. Keep the request if any matching
reply reports `draft`. A missing reply or `unavailable` result leaves the
state unknown to the host. A browser reports `unavailable` for a missing
question or one awaiting acknowledgment of a response. The snapshot
includes edits processed before the check reached the browser. Editing
can continue after the check. The host can combine checks for several
forms and owns the retirement decision.

An edited nonempty write-in or an explicitly saved preset counts as a
draft. Defaults, focus, and browsing leave untouched questions untouched.
Clearing the write-in and any saved preset returns the question to
`untouched`. The check carries no answer text and changes no editor state.
Explicit dismissal still discards the question's draft. Use fresh form IDs
for new requests and ignore delayed replies once the request is retired.

### Completion and prompt actions

Hosts register all completion triggers and candidates. The C examples share
registrations for `/`, `h`, `v`, `n`, and `@` between the web and native editors.
Typing uses the same completion interaction as the TUI: a dim inline ghost
leaves the draft untouched. Tab accepts and cycles the original matching subset;
Right/Ctrl-F at the token endpoint accepts or commits the selected candidate,
resolves its children once, and previews without inserting a child. Enter,
the send button and Alt-Enter submit actual draft text, never a ghost. Ordinary
typing filters cached provider snapshots without another request. Tab resolves
known directory ancestors lazily for a partial path such as `@examples/ch`.
Only the explicit `+` button opens a menu, for completions, images and recovery.

With stripping enabled, exit removes the introductory character only when the
whole token matches a resolved candidate. Partial, declined, and failed
completions preserve that character. Space and submission proceed with literal
text when only an initial lookup is pending. Explicit Tab or Right acceptance
waits for the provider and preserves the order of subsequent input. Inline
requests time out after three seconds. Late replies cannot change a submitted
draft or accept text after the user moves away.

The `+` menu also exposes actions with shortcut hints.

| Action | Browser shortcut (Control on every platform) |
| --- | --- |
| Return focus to the prompt | Esc (outside other text fields, selectors and dialogs) |
| Open/close the terminal panel | Ctrl+` (also works inside the terminal) |
| Edit focused approval, otherwise newest queued entry | Ctrl+Shift+Enter |
| Focus the oldest pending approval | Ctrl+Shift+1 |
| Approve the focused request | Ctrl+Shift+2 |
| Reject the focused request | Ctrl+Shift+3 |
| Stash the entire draft | Ctrl+Shift+7 |
| Append the stashed draft | Ctrl+Shift+8 |

These shortcuts apply in the prompt and focused approval row. Stashing clears a
draft with content and replaces the saved text in this browser tab. A
whitespace-only draft leaves the stash intact. Appending adds the saved text
directly to the end of the current draft and keeps it available for reuse.

The prompt receives focus when the chat first becomes visible and after
sending. Returning to the window restores prompt focus only when
the page body has focus; theme/font controls, text fields and open dialogs
retain their focus. Esc elsewhere on the page closes the action menu and focuses
the prompt without changing the draft, selection or conversation scroll position,
and without cancelling generation. Inside the prompt, Esc keeps its existing
completion/cancellation behavior. The `+` menu also includes **Focus prompt**.
During an active response, **Stop response** appears to the left of Send.
Activate it by clicking or by tabbing to it and pressing Enter or Space.
Stopping uses the same host action as Esc in the prompt and keeps the draft.
The button uses `generating` from the host status. If the host omits it,
Esc in the prompt uses `busy` to decide whether to cancel.
The chat examples show **Operation cancelled.** above the composer after the
host stops an active response.
After a stop, each available paused row has **Edit** and **Send**. From an
empty composer, Alt+Enter sends the newest queued entry if its **Send** button
is fully visible and enabled at the time of the keypress.
Terminal-only commands can be sent from the terminal.
A fresh prompt submitted during a response waits for the next turn. A fresh
steer can be delivered at a response seam. Older paused entries stay paused.

Keyboard approval decisions require explicit focus; Escape leaves that focus, decisions
clear it, and key repeat cannot approve or reject subsequent requests. Approval
rows have **Approve · Edit · Reject** buttons; later approval rows stay disabled
until the oldest is decided. Queue decisions and edits wait for replay to finish.
A changed approval revision requires fresh keyboard focus. Controls and the menu
remain responsive while a completion provider is pending. Ordinary textarea
arrows, selections and native modifier navigation remain browser-owned when
completion does not handle them.

Queue edits open a separate form, preserving the view's unsent prompt. The
form uses Enter to save and Shift+Enter for a newline. With host support,
Alt+Enter or **Send** saves the edit and requests delivery at the next
available opportunity, preserving any approval hold. Saving unchanged text
simply closes the form without a queue mutation. Local revisions follow entry
identity, so consuming an earlier row does not invalidate an untouched target.
Command handling uses the replacement text when the entry is delivered.
The queue continues normally while the form is open. Saving compares the captured
revision; a changed/consumed entry rejects the save and retains the edited text
for inspection or copying. Remote saves acquire and release a backend edit token
during the save. Duplicate requests replay their outcome. Closing the form
before saving leaves the queue unchanged.
Host restart invalidates an open edit target, retaining its text for copying;
reused queue IDs cannot redirect that old edit into the new conversation.

The examples advertise queue editing. `make run-chat-queue-server` also enables
the [browser terminal](web-terminal.md) at `/terminal` on its existing web port
(8081 by default). Ctrl+` and the `+` menu open the locally served xterm.js view
in a bottom panel; closing it terminates its shell, and shell exit closes it.
The conversation and prompt stay above the panel. Drag the divider to adjust
the terminal height, or focus it and use the arrow keys. Opening the terminal
leaves chat and input enabled by default. Use `/terminal-lock` in the examples
to toggle whether every conversation web prompt locks during TUI or browser
handoffs. A `terminal_state` snapshot changes that policy at runtime.
The host owns lifecycle counts and propagation across its views.
Hosts can explicitly dim/lock the composer with a `prompt_state`
event (`disabled="1"`, optional tooltip `text`) and unlock with `disabled="0"`.
Explicit and automatic locks combine: ending the last handoff releases only
the automatic lock. The panel never overrides the server's shared state.
Each connection owns a new server PTY in the server's working directory;
chat and other terminal sessions remain independent. The other chat examples
leave this endpoint disabled. A host can advertise its own mounted terminal page
with `SOFTLINE_WEB_TERMINAL_URL=/terminal`. The host owns its authentication and
WebSocket transport; the library supplies assets and terminal-session APIs.

### Shared conversation and images

All tabs and ANSI share the accepted conversation and queue. Drafts live in
their originating views. Browser image sources use `sl_image_paste_start_source`
on separate image-only editor handles, feeding the same constructor callback,
timeouts, backpressure, completion insertion, and cancellation as native Ctrl-V.

Uploads track the cursor position where they started. Edits before that
position move it, and text typed there follows the future image path.
Deleting across the position cancels the affected upload. A replaced draft
or a browser edit without a reliable range cancels its pending uploads.

After an upload is acknowledged, its temporary thumbnail disappears and the
plain backend path remains in the draft. Hover that path to show a floating
local image preview. Click the hover thumbnail, an uploading thumbnail, a posted
image path or a rendered conversation image to open the larger image viewer.
The viewer fits the image within the viewport with margins, preserves its aspect
ratio, and provides close and copy-image icons. Escape or a backdrop click closes
it and restores focus. Posted paths also support keyboard activation. Editing
and sending still use the original plain text. No backend file-serving endpoint is needed:
only images uploaded in this browser tab have previews, and a reload loses them.
The client retains at most 64 recently uploaded or previewed local blob URLs,
releasing evicted URLs and those retained when leaving the page. Reconnect/replay
preserves these local associations. Streamed messages match paths incrementally,
with only an unfinished known-path prefix retained between chunks.

Copy Image writes image pixels rather than the image path. PNG uploads use the
original file; JPEG and other rendered images are converted to PNG for the
clipboard. The upload stream and stored backend file are unchanged. The viewer
pins its local file until closed, independently of upload cancellation or preview
cache eviction. Browser clipboard permission is required; remote images must also
be readable under the browser's image/CORS rules. Copy failures leave the viewer
open with an error notice. See the [Clipboard API](https://developer.mozilla.org/en-US/docs/Web/API/Clipboard/write)
and [WebKit clipboard activation guidance](https://webkit.org/blog/10855/async-clipboard-api/).

Source ownership transfers only after successful adoption; close runs once.
The example callback copies at most one bounded protocol chunk; file writes
and publication run in the example host loop after the callback returns.
No file is staged at the frontend. The browser reads `File.stream()` and waits
for credit between 8192-byte chunks. Only a bounded image signature is read
separately. The mock host stores the completed image at the backend and returns
its absolute path. No browser draft changes the terminal's unfinished draft.

The example host retains a bounded replay log (16 MiB or 8192 events), a queue
projection of at most 80 entries (64 accepted plus 16 pending), 128 request
outcomes, and 128 view high-water marks. Per-view high-water marks prevent
expired outcomes from being admitted again. Retries require the original ID,
sequence, view, text, and intent. Remote browser acceptance waits for the actual
backend outcome, rather than treating socket handoff as admission. Rejected or
unknown prompts are recoverable through `+`; unknown outcomes need deliberate
inspection before resending. A restarted host gets a new epoch and does not
silently reoffer unconfirmed text. This is volatile example history, not durable
session storage. Production hosts implement their own replay policy.
Late join/reconnect replays conversation records and a fresh queue/status
projection; historical approval prompts and status changes are skipped.

## Rendering and verification

Choose a message format independently of its role. `format=markdown` uses the
streaming Markdown renderer. `format=text` shows literal text in monospace and
preserves indentation, tabs, and line breaks. `format=diff` shows preformatted
rows with colors from the active theme. With no format, assistant and note
messages use Markdown and user messages use the ordinary prompt bubble.
Unknown explicit formats render as literal text.

For diffs, set `kind=header`, `context`, `added`, or `removed` on a delta.
The kind applies to new rows started by that delta and carries forward until
the host changes it. Rows end at LF and can span multiple chunks. Start each
kind change at a row boundary for a uniform line style. The default kind is
context, and the host supplies any line numbers and markers in the row text.

Copy defaults to assistant Markdown. The host can enable or suppress it for
any message with `copy=1` or `copy=0`. Copy returns the original streamed
text, including whitespace and Markdown fences. Set the policy and format on
the first event for the message. The browser retains source chunks only for
entries with a copy action and joins them when the user clicks Copy. During
streaming, Copy returns the complete UTF-8 prefix received so far. Clipboard
access requires HTTPS or loopback.

### Feed labels and timestamps

An assistant or note message can carry a display-ready `label` and an optional
`tone=neutral`, `info`, `success`, `warning`, or `error`. A label appears in the
header of that message's card. A `begin` with a label followed by `end` also
works for a receipt consisting only of a header.

Supply `timestamp` as display-ready text on assistant or note messages. The
browser displays it in small monospace directly above the message. The host
chooses the format and timezone. An omitted or empty timestamp takes up no
space. Copy actions return the message content alone.

The first `begin` or `delta` places the message in the feed. Send deltas with
that ID as bytes arrive. `end` flushes the UTF-8 decoder and finishes the
renderer. When command output yields to another entry, end the open message
before emitting that entry. Give resumed output a new message ID so it appears
at the current position. Emit a completion receipt as its own entry. If replay
can begin with a delta, repeat the role, format, copy policy, label, tone, and
timestamp on that delta as applicable.

### Markdown streaming

The vendored MIT `streaming-markdown` parser is pinned, with provenance and its
local text-node patch in `vendor/streaming-markdown/README.softline`. It appends
to the DOM incrementally rather than reparsing accumulated source. The adapter
limits unfinished constructs/nesting and uses literal text fallback. It renders
libmdf `mdf-bar-chart`/`mdf-horizontal-bar-chart`, `mdf-vertical-bar-chart`, and
`mdf-tile-chart` CSV fences. Tile charts become real SVG pies. Sorting, color,
percentage aliases, quoted CSV, zero totals, and invalid-data fallback are
supported. Chart state is bounded to 64 Ki characters/256 rows and drawings are
coalesced to animation frames. JetBrains Mono is vendored under OFL 1.1.

### Verification

Native tests cover handler validation, exact embedded assets, source-level
HTML/CSS/control contracts, custom-source lifecycle/backpressure/timeouts,
WebSocket framing, real local/remote/owner hosts, two live clients, independent
ANSI drafts, and backend image storage. Logical client regressions execute the
shipped JavaScript with DOM and transport test doubles:
`node tests/check-web-completion.mjs`. The shared `completion-parity.tsv`
inventory and key sequences also run through real native PTY readline in
`softline_completion_parity`. CTest registers the JavaScript check when Node is
already available; no JavaScript packages or runtime are installed. These tests
do not prove browser layout or real browser event integration.
`make run-web-checks` serves a browser Markdown/chart and client-interaction
check page using the mock listener. Use
`SOFTLINE_WEB_ANIMATIONS=1 make run-web-checks` to include animated split geometry
checks. Run that page and the following UX checks
after moving to a browser-capable host; no Chrome or browser libraries are
installed by this project:

1. Welcome and first-send composer position; narrow/mobile viewport and each
   theme/font, long messages/code, scroll-up preservation and jump-to-latest.
2. Two tabs plus ANSI: independent drafts, common replies/queue/approval, and
   immediate FIFO admission with delayed visibility only while initially empty.
3. Slash/`@`/`+` completion, keyboard selection, response copy, reconnect/replay,
   backend rejection recovery, and host restart with an unconfirmed prompt.
   Check that resumed command output and its receipt follow the intervening
   entry after replay, and timestamps appear only where supplied for output.
4. PNG/JPEG select/drop/paste, multi-image separators, typing during transfer,
   Escape/Ctrl-C during a pending file read or credit wait, immediate typing/send
   after cancellation, limits/timeouts, remote paths, and disconnect cleanup.
