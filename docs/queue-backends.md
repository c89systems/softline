# Asynchronous queue backends

The ordinary constructor retains the native local queue. A constructor-selected
backend instead owns accepted text, ordering, Q/S intent, approval and edit holds,
stopped state, readiness and execution. Softline owns the draft, cursor, undo,
keys and presentation. Its bounded mirror cannot execute or auto-flush work.
There is no authority switch under a live handle.

```c
sl_config_t config;
sl_queue_backend_t backend;
memset(&backend, 0, sizeof(backend));
backend.request = bridge_request;
backend.detach = bridge_detach;
backend.capabilities = (1UL << (SL_QUEUE_RESOLVE + 1)) - 1;
sl_config_init(&config);
config.prompt_queue = 1;
config.queue_backend = &backend;
config.queue_backend_context = bridge;
editor = sl_create_with_config(&config);
```

The constructor copies the callback table; its context stays borrowed until
detach returns during destruction. A backend requires queueing enabled.
Unsupported capabilities return `SL_ERROR_UNSUPPORTED` without local fallback.
The [Lua reference](../lua/README.md#constructor-selected-queue-backend)
describes the matching constructor fields, typed operations, results and
updates.

## Requests and observations

`sl_queue_backend_request()` assigns a per-handle ID and retains bounded fields
before calling `backend.request(context, request)`. Request fields are borrowed
for that callback only. Copy them, enqueue without waiting and signal an fd.
`SL_OK` means handoff, not admission. Failed handoff preserves the draft/edit.
Do not wait for storage/network/acknowledgements, reenter Softline, or deliver
an inbound response synchronously from the request callback.

Register the bridge descriptor with `sl_watch_add()` and drain bounded inbound
work on the editor owner thread. `sl_queue_backend_result()` records an outcome;
`sl_queue_backend_update()` copies accepted state. Neither invokes the request
callback. The library adds no network/storage dependency, worker thread or
interval queue polling.

Queue/steer previews and pending-send notices wait 500 ms before appearing by
default. `sl_config_t.prompt_queue_display_delay_ms` and
`sl_set_prompt_queue_display_delay()` configure this presentation delay; zero
displays immediately. Entries arriving while the queue is already visible
appear immediately, including pending sends alongside visible queue previews.
They stay visible if older entries are consumed. Once an empty queue is drawn,
the delay applies again. Entries added while the queue is hidden age
independently; consuming them before their deadline never adds a row. Each entry
keeps its age across subscription updates with the same identity.
Pending notices for edit holds and withdrawals use the configured delay
even when the queue is visible. Alt-E keeps the current row in place until
the owned hold opens, then draws the edit immediately. Discarding an edit
hides that revision from the preview while the owner processes the withdrawal.
Rejection or an unknown outcome restores the preview. Retry a rejection or
resolve an unknown outcome using its original request ID. Submitting an
empty edit requests withdrawal without retaining an empty recovery draft.

A duplicate withdrawal returns `SL_ERROR_NOT_READY` without calling the
bridge while the request is outstanding, even if the row leaves the view
or the first request fills the last slot. After acceptance, the row itself
suppresses the withdrawn revision. Eviction drops that local record. If a
stale revision reappears, the bridge can receive another request with a
new request ID. The owner must check item ID and revision atomically and
reject stale requests before applying any effects.

Once the bridge accepts a withdrawal, Softline cancels any pending
automatic approval for that exact item and revision. If the backend
rejects the withdrawal, the row returns and approval requires a fresh
decision. A withdrawal targeting an older revision cannot cancel approval
of a newer save.
If the owner withdraws a saved revision before the subscription delivers
it, suppression starts when that exact revision appears.
A replacement revision stays visible independently of the old request.
Alt-E and Alt-Enter skip withdrawn revisions when choosing the newest
queue entry, even before the subscription delivers REMOVE.
An insertion tagged with the offer's request ID identifies the pending
offer by backend item ID. Alt-E and Alt-Enter skip it while it is outside
the visible window or withdrawn. If it returns before acknowledgement,
the shortcuts use its current visible revision. A tagged queue-wide state
update leaves the shortcut waiting for the offer's item. If synchronization
fails before it appears, Softline retires the shortcut and its deferred edit
input. Confirmed withdrawal similarly ends shortcuts tied to that revision,
even if a replacement is visible before the offer's acknowledgement arrives.
Queue APIs and dispatch are immediate. Approvals, active edits, rejected/unknown
outcomes and connection notices remain immediate. The editor's input wait wakes
at the next display deadline; this adds no worker or recurring polling timer.

An initial `SL_QUEUE_SNAPSHOT` establishes the bounded view. `UPSERT`, `REMOVE`
and `STATE` deltas chain `previous_revision` to `revision`. Existing entries
cannot move through UPSERT. Each change includes total count, stopped state and
auto-approval; per-item readiness/stop changes require entry updates. Snapshots
and deltas belong to one ordered subscription, separate from result delivery.
Do not return stale snapshots in the response stream. Unsolicited replacement
snapshots of an already synchronized view are rejected.

A gap preserves the current view and schedules one synchronization handoff at
the next native dispatch boundary. Failed/rejected synchronization requires an
explicit retry. Headless hosts submit synchronization themselves. Validation or
allocation failure preserves the previous view. IDs/revisions/edit tokens are
opaque nonempty strings of at most 127 bytes; text/reasons use `line_max_len`.
`prompt_queue_max_entries` bounds the view. Larger authorities supply a bounded
ordered window with explicit eviction/insertion deltas or resynchronization;
the UI reports when total count exceeds the window. No full enumeration occurs
after ordinary updates. `max_pending_requests` bounds ordinary retained requests
(default 16). Three additional slots reserve one synchronization, one resolution
and one STOP request so saturation cannot prevent reconciliation or stopping.
Deferred approvals and rejected automatic releases share additional storage
bounded by `prompt_queue_max_entries`. Both count toward `pending_count`.
Native edit acquisition and save-and-approve reserve space for their follow-up
before handoff. If that space fills, they report `SL_ERROR_FULL`. An edit that
is already open can still be saved with Enter. Unrelated requests can use
the ordinary mutation slots.
Duplicate outstanding STOP requests are refused without repeating the handoff.

Native Alt-E requires both `BEGIN_EDIT` and `ABORT_EDIT` before it requests
a hold. This lets Softline release a cancelled or superseded acquisition.
If the bridge refuses a targeted edit or the backend rejects it, Softline
discards the input reserved for that edit. If another view has taken focus,
its live input continues normally.
Saving a nonempty edit requires `END_EDIT`.

Typed `BEGIN_EDIT` acquisitions retire on acceptance without opening the native
editor. Headless hosts use the acknowledged hold in the ordered view to send
`END_EDIT` or `ABORT_EDIT`, even with a one-request retention limit. Acceptance
alone does not substitute for observing the owned hold.
An `END_EDIT` with `enabled=1` also promotes the entry to steering and releases
its stop atomically with the text replacement. Its approval hold still applies.

## Native editor behavior

Enter offers Q text. Alt-Enter offers S text or promotes the newest visible
entry. Configured queue keys retain precedence. After successful handoff the
draft clears, while a provisional record preserves its text until an outcome.
During an edit, Enter saves with the existing intent and hold. Alt-Enter saves
and requests steering delivery. For a held edit, Softline also issues an
approval after the backend acknowledges the save and the mirror contains
that same revision and text. A queue-wide state update can arrive before the
saved item and leaves the approval pending. A snapshot or item update can
also show the saved revision before the acknowledgement identifies it.
If the bridge accepts an explicit approval request for that same item and
saved revision first, its result completes the decision. Softline sends
no second approval while waiting for the subscription to catch up.
If that approval is rejected before the saved revision arrives, its notice
appears when the subscription shows that revision.
If another update supersedes that revision before dispatch, Softline releases
the request slot. Superseded and rejected saves both leave approval
to the operator.
When a subscription gap triggers recovery after the acknowledgement, that
snapshot also reconciles the save, even if it skips the saved revision.
A snapshot requested before the acknowledgement may still show the old edit
hold, so that snapshot alone cannot establish that the saved revision was superseded.
If the bridge refuses or the backend rejects the automatic approval, the queue
panel reports that the edit was saved. Alt+A reviews the oldest held prompt
while preserving any newer draft and its cursor.
The notice follows the saved text through metadata updates and clears when
that text is replaced or the hold is lifted. Withdrawing that revision hides
the notice along with the row. If withdrawal fails or its outcome becomes
unknown, the notice returns with the held row.
Late results never overwrite a newer draft. Rejected text can be recovered into
an empty editor with Alt-E or `sl_queue_backend_recover()`, without resubmitting.
If rejected text fills the last mutation slot, the unfocused queue shows
the approval count and reserves Alt-E for recovery. Recovering the draft
frees its slot. If an approval has explicit focus, leave it with Escape
before recovering text.
If a deferred edit/promotion is accepted but its item has not appeared, native
dispatch requests one fresh snapshot after acceptance. Absence in that view
retires the intent and releases deferred input; consumed work is never recreated.
A refused or rejected synchronization releases deferred edit or promotion
input without retrying the offer. An automatic approval still waits for the
saved revision on the synchronized subscription. After failed synchronization,
that wait uses one continuation per visible item, separate from ordinary request
capacity. The saved edit still contributes to `pending_count`. A late matching
revision can be approved when a mutation slot is free. If processing another
result frees that slot, Softline rechecks waiting approvals before it waits
for more input. If another operation on the same item is still in flight,
Softline waits for its outcome and rechecks the saved revision, text and
approval hold before sending `APPROVE`. If an ordered update removes the
item or lifts its hold, Softline immediately retires the pending
approval for the acknowledged save, even before it moves to deferred storage.
This applies when the update omits the save request ID or skips the saved
revision. A new hold requires a new decision, even within the same watch callback.

Ordinary deltas do not cancel an outstanding snapshot request. A second
`SYNCHRONIZE` returns `SL_ERROR_NOT_READY` while the first is still awaiting
its acknowledgement or ordered snapshot.
If the connection drops after the save is acknowledged and before the approval
is sent, the reconnect snapshot determines whether to approve. Softline sends
approval only if the held item still has the acknowledged revision and text.
Otherwise it releases the pending request slot. The save is never resent.

Alt-E on an offered approval requests a hold on that exact ID and revision,
even when another offer is pending or rejected. Only an acknowledged owned
hold opens the edit. A claim that wins leaves the editor untouched.
Submitting text replaces the same entry. Empty submission or Alt-N
withdraws it. The backend
preserves position and approval hold, compares revisions and enforces
FIFO approval decisions. Results never recreate removed mirror entries.
An accepted native acquisition whose exact owned hold is missing requests one
fresh snapshot, including when acceptance follows a reconnect snapshot.
An earlier synchronization can show the owned hold, but its absence
cannot disprove an acquisition accepted after synchronization started.
If synchronization fails, Softline discards the edit input and retains
the acquisition for release if its hold arrives on the subscription.
A confirmed missing hold or a different token ends the acquisition.
If the revision has advanced while the token still belongs to
this attachment, Softline releases the hold with `ABORT_EDIT` at the current
revision. It discards input buffered for the edit. This also applies
when the subscription delivers both revisions before the acknowledgement.
Disconnection or an unknown edit outcome returns input to chat. A recovered
hold opens once the editor is empty, the current chat paste has finished
and deferred shortcuts and newer edits no longer own input.

Immediate Enter → Alt-E and Alt-Enter promotion preserve that intent while
admission is pending. Input typed while the edit hold is being acquired stays
in a bounded frontend key queue, including whole UTF-8 characters and bracketed
paste. From the approval dialog, Alt-E transfers input to the edit immediately,
even when another operation delays the edit request and the dialog remains
on screen. Typing `x` during that wait inserts it into the edit. If there is
a chat draft, Alt-E leaves review focused.
Subsequent edit/approval keys wait for the preceding item operation's
outcome. Alt-E targets the revision shown when the operator pressed the key,
including an inline offer before Alt-A. If that target changes or a first
approval arrives mid-shortcut, Softline discards the edit shortcut and
its buffered input. Decisions also require
continuous focus. Cycling away and returning requires a new decision even
if the revision is unchanged.
In the review dialog, `x` retains the button selected at keypress even if
the selection moves while the operation finishes.
Decisions keep their input order when a backend acknowledgement arrives
during a later keypress. Alt-A over a draft reserves the current approval
even if earlier queued edits clear the draft before replay. If no approval
was available, a later arrival cannot take focus even if a queued Ctrl-U
has since cleared the draft.
If Alt-A and the decision both wait for replay, choose again once the approval
has focus. Replayed Enter cannot submit the draft behind the dialog.
While a modal review is waiting to open, dialog keys also wait, even if the
host binds them in chat. Ctrl-C, Ctrl-L and a bound Ctrl-T remain available.
Escape dismisses a pending Alt-A immediately. Over a draft, Softline discards
the opener and any dialog input queued behind it. At an empty prompt, Escape
clears both pending and active inline focus and preserves chat typing.
Alt-Y and Alt-N typed before focus opens are discarded and cannot run a
chat binding after dismissal. Approving or rejecting the item requires
fresh focus and a new decision. Other queued keys retain their order.
If the original item changes revision or loses its place at the head of
the approval queue while Softline reads or replays Alt-A, Softline discards
the opener and its buffered input. This applies at an empty prompt too,
even when the same item returns to the front in the same callback.
Changes behind it leave the review intact. Fresh typing resumes at the
draft cursor.
The same rule applies when another deferred Alt-A cycles away from that
review. The shortcut keeps its original form destination through replay.
If the form closed or a new form arrived where there was none, a fresh
Alt-A is required. Softline discards both deferred keys and bytes already waiting in
the terminal. An unfinished paste is discarded through its closing delimiter.
A new keystroke is required to edit the draft or review another item.
A host focus request waits for deferred input and any unfinished paste, even
if the backend acknowledges the operation midway through the paste.
Producer output continues directly to the terminal. Cancelling clears
the deferred edit intent and releases a hold acknowledged after cancellation;
it cannot reopen the cancelled editor. If synchronization fails before the
hold arrives, Softline retains the acquisition for cleanup. On the original
subscription, a removal delta or a complete snapshot can prove the item
is gone before acknowledgement. Softline then frees the slot on acceptance
without another snapshot or an abort. A reconnect snapshot can predate
resolution of an unknown acquisition, so that case still needs a fresh check.
Before acknowledgement, either a removal delta or a replacement snapshot
can evict an observed hold from a partial window without releasing it.
An earlier snapshot that predates the edit request can also hide the hold.
Softline identifies the evicted hold by its edit token, even if metadata
changed its revision before cancellation. It still requests one fresh
snapshot after acknowledgement. If that snapshot shows the owned hold
and a subsequent eviction hides it before cleanup runs, Softline requests
a new snapshot for that eviction once the previous request settles. A matching
subscription update or reconnect snapshot releases the exact owned hold
with `ABORT_EDIT`. If a metadata change advances the item's revision while
its edit token stays the same, cancellation uses the current revision.
Opening the editor requires the acknowledged revision and token, as well as
FIFO eligibility. If an earlier held item takes precedence, Softline releases
the acquired hold and discards input reserved for it.
An in-flight withdrawal delays opening the edit. Acceptance retires the
acquisition and any deferred edit keys, whether or not the row has already
left the mirror. An unfinished edit paste is discarded through its closing
delimiter. Rejection lets the editor recheck the current revision and token.
A fresh snapshot without the hold ends cleanup. An ordered update that
makes a partial window complete also proves removal if the item is absent,
even when only the total count changes and synchronization failed.
If the subscription shows the owned hold and then replaces it before
acknowledgement, Softline frees the request slot without releasing the
replacement hold. Disconnecting invalidates those observations because
edit ownership is attachment-specific.

Softline tracks an automatic `ABORT_EDIT` through the backend result.
After a definite rejection, it retries only if the same item still carries
the owned token at a different revision. If the mirror still shows the
rejected revision, Softline requests one snapshot and waits for a change
without occupying a mutation slot. Only a snapshot requested after the
rejection can settle a missing item in a partial view. An ordered update
showing the hold was released or replaced ends cleanup once the result is
known, even if the item leaves the visible window before the editor runs.
A confirmed withdrawal of the same hold also ends cleanup after eviction.
An unknown outcome still requires resolution of the original request.

Custom control bindings still run while a hold is pending, so a host can
suspend or leave the frontend without waiting for an acknowledgement. A
binding returning PASS runs once: only its native editing action is deferred
and replayed. Queue submission bindings wait with the draft they submit, and
bracketed paste remains literal input.

Explicit cancellation requests ABORT. EOF, terminal failure and destruction
preserve the backend edit hold. A failed abort handoff retains the local edit;
rejected text proposals remain recoverable. Another controlling attachment can
explicitly reacquire a hold; it cannot see the old attachment's token. A timeout
must not release an edit into execution. Stop and current-turn cancellation are
separate ordered actions; the application supplies the latter's execution API.
Cancellation/interrupt hands off queue STOP before releasing an owned edit with
ABORT_EDIT. STOP's reserved slot keeps that operation independent of ordinary
edit-request capacity; only accepted backend updates change the stopped view.
The remote browser demo sends a separate cancel action with the response
generation. The TCP owner checks that generation before stopping the response
or pausing the queue. The frontend replies to the browser with the owner's
result. See the [browser event contract](web-frontend.md#browser-event-contract).

`sl_next_prompt()` remains active across remote submissions. Accepted backend
work never returns as model input, and `sl_prompt_queue_take()` is unsupported.
The backend emits the transcript prompt at its actual application seam; the
adapter writes it once through the normal output feed. Transcript bytes are
never buffered or replayed. Non-TTY backend editing is explicitly unsupported;
headless hosts still use the typed API.

Old synchronous setters for insertion, replacement, clear, intent, policy,
readiness, auto-approval and delivery return `SL_ERROR_UNSUPPORTED`. Use typed
acknowledged operations. Existing approve/reject, enqueue-draft and resume
methods perform asynchronous handoff. Read-only native queue methods inspect
the visible cache; `sl_queue_backend_entry()` exposes backend identities and
revisions. `sl_queue_backend_info()` includes total count. Profiles change keys
and presentation only, not backend gates.

## Loss and lifetime

Publish `SL_QUEUE_DISCONNECTED` on transport loss. Keep mirror and draft, and
mark outstanding mutations `SL_QUEUE_UNKNOWN`, including STOP. Only read-only
SYNCHRONIZE/RESOLVE requests are discarded and may be issued anew. Unknown STOP
retains its original identity and is not automatically replayed.
Keep the bridge namespace stable for a handle;
resolve original request IDs with `SL_QUEUE_RESOLVE` after reconnect and apply
the authoritative ordered snapshot/deltas. Do not automatically reoffer or
flush offline requests. Unavailable outcomes remain unknown; only definitely
rejected text can be recovered as unaccepted. Deduplication and persistence
belong to the backend.

Status text remains application-owned for both in-process and remote backends.
An adapter reports its availability to its host, which uses
`sl_set_status_message()`, `sl_set_status_busy()` and `sl_set_status_spinner()`
to present that state. Softline does not infer a connection from an empty queue
or prescribe what belongs in the thinking row. An in-process host can present
its worker's state through the same setters (Lua: `set_status_message`,
`set_status_busy`, `set_status_spinner`).

Reconnect policy also belongs to the host. A descriptor-watch or idle callback
can initiate a nonblocking adapter connection attempt; the adapter then supplies
the new snapshot and resolves uncertain requests. For deadlines that must fire
while typing, register an application-owned timer descriptor with `sl_watch_add()`.
No background reader, new Softline callback family or transport API is required.

Destroy invokes detach once. Cancel subscriptions and finish accessing the
handle before returning. Detach never sends STOP, CLEAR or ABORT. Release the
borrowed context after editor destruction has finished.

## Two-terminal demo

To run both sides in one terminal, use `make run-chat-remote-demo`. It starts
the loopback owner in `build/`, waits for the queue and owner WebUI, then
launches the remote TUI and client WebUI. Leaving the TUI stops the demo.
Use `QUEUE_PORT`, `QUEUE_WEB_PORT` and `WEB_PORT` to change the ports.

To keep the owner running across client restarts, use separate terminals.

```sh
# Terminal one:
make run-chat-queue-server
# Terminal two:
make run-chat-remote
# All C themes support this selector:
make run-chat-riced CHAT_QUEUE=remote
# Existing local behavior remains the default:
make run-chat-local
```

`make run-chat-queue-server` starts the server with `build/` as its working
directory. Ctrl-V in remote chat streams PNG/JPEG bytes to that server and inserts
its acknowledged absolute path. Completed images remain in `build/`; set
`SOFTLINE_CHAT_IMAGE_DIR` on the server to select another existing directory.
See [image handover](image-paste.md#remote-chat-example) for limits and cleanup.

The TCP examples opt in to [c89.systems' libcbor](https://github.com/c89systems/libcbor).
The TCP run targets and `make build-cbor-debug` resolve the pinned libcbor 0.5.0,
lonejson 0.52.0 and cpkt 0.8.0 SDKs for supported targets from the verified
dependency cache.
Missing archives are downloaded and checked against the pinned SHA-256 digests.
To use your own SDKs, pass their prefixes as a semicolon-separated
`SL_CBOR_SDK_PREFIXES`. Direct CMake builds opt in with
`-DSL_ENABLE_CBOR_TCP=ON` and accept the same override.
CMake requests the C89Cbor 0.2.0 baseline. The selected C89Cbor SDK defines
the requirements for its own dependencies.
The Make targets share `build/cbor-debug` and serialize configure and build
there before either demo starts. Run its tests with
`ctest --test-dir build/cbor-debug --output-on-failure`. The default Softline
build and local/web examples build independently of libcbor.

Both commands accept `QUEUE_PORT` (default 7635). `QUEUE_HOST` must be numeric
`127.0.0.1`: this unauthenticated example only binds loopback. The owner is
explicitly volatile, not a production protocol or durable service. Restarting
it loses its queue. Limits are 64 items, 32 frontend namespaces and 16 recent
results per namespace. Expired results stay unknown; old requests are never
readmitted. Reaching the namespace bound requires a new owner, without silently
evicting deduplication records.
An attachment supplies its prior request watermark when establishing a new
namespace, keeping outcomes lost in an owner restart unknown and preventing
readmission under an old identity. This does not provide durable queue storage.

Use `/stream` from the TUI or browser to toggle response pacing. Use
`/stream direct` to remove the simulated delay and `/stream llm` to send
four-byte deltas with a simulated rate of about 12.5 deltas per second by
default. The queue owner applies the setting to the current response and
keeps it across client reconnects. To choose the owner's startup pace, set
`SOFTLINE_CHAT_CHAR_MS` on the server (20 ms per byte by default, 0 for
direct). Without a server setting, the owner's initial pace can follow the
attached client's startup setting until the first `/stream` command.

From the remote TUI, submit `/type {3:30:3:s} Example prompt` to drive a
browser on the queue owner's web listener. The browser waits 3 seconds,
inserts one visible character every 30 ms, waits 3 more seconds, and submits
through its normal steer action. Use `q` for an ordinary submission or set
the middle value to `0` for one insertion. Without braces, the command uses
`{0:50:1:q}`. The owner first selects its newest chat connection and keeps
using it until disconnect. The next command selects from the remaining live
connections. Editing the composer or disconnecting cancels auto-submit.

The example sends one CBOR array per libcbor `C89CBOR_LENGTH32` record over
plain TCP. Its first field is the unsigned message type, followed by unsigned
integers, text, byte strings or null. Reply deltas use byte strings so UTF-8
characters can span records. The example carries queue requests and
snapshots, response Markdown and lifecycle events, image uploads, and PTY
traffic. Remote shell handoffs use a dedicated connection to the same port.

The queue backend callback pins the request's existing recovery storage and
enqueues field metadata. The TCP example uses the native libcbor encoder and
gathers its spans into bounded socket writes. Only the small CBOR headers
need scratch storage. Payload spans keep borrowing their original bytes
across partial writes. The reader decodes from a
bounded socket buffer into typed fields and delivers a request only after
its CBOR record validates. The outbound queue accounts for bytes without
retaining a serialized frame. Large snapshots retain their typed fields,
and image and PTY payloads retain at most their independently bounded chunks.

For an application using libcbor, include `<softline/cbor.h>` and link with
`C89Cbor::static` or `C89Cbor::shared`. Call
`sl_queue_backend_pin_request(editor, request, &lease)` inside the request
callback. Copy the scalar fields you need before returning and give the
borrowed strings directly to the native `c89cbor_encoder`. Release the lease
with `sl_queue_backend_unpin_request(lease)` when the transport finishes or
discards the write. Release outstanding leases by backend detach.

Both C executables share the chat frontend. Softline renders the editor,
quotes, queue, approvals, reasoning and status rows. Frontend libmdf
renders response Markdown with the same themes, margins and resize handling.
The owner emits raw source chunks and lifecycle events; it has no terminal
renderer or transcript store. `/status`, `/approve [on|off]`, `/steer`, `/resume`,
`/quit`, `!sh` and `/shell` retain their local policy. Other text remains model
input. Alt-E edits under a hold, Alt-N discards, and Alt-A then Alt-Y/Alt-N
approves/rejects in FIFO order. Ctrl-C stops backlog and cancels the current
turn; `/resume` releases stopped work. A new ordinary user turn can resume the
backlog, as in the released local demo.

Injections use the same random messages and 10–20 second schedule as local chat.
Set `CHAT_APPROVAL_DEMO=0` on the **frontend** to disable them.
Alt-R explicitly reconnects and resolves original IDs without reoffering.
The example adapter's existing event callback also reports `DEMO_DISCONNECTED`,
`DEMO_CONNECTING`, `DEMO_SYNCHRONIZING`, `DEMO_READY` and intentional `DEMO_PAUSED`
transitions. These are adapter-local notifications, not wire messages. The chat
host clears stale thinking/spinner state on loss and displays
`Disconnected; retrying automatically. Alt-R reconnects.` in the thinking row.
Its watched timer retries every two seconds, including while typing. Set
`CHAT_RECONNECT_MS=500` for make targets (direct executable:
`SOFTLINE_CHAT_RECONNECT_MS=500`); the allowed range is 10–60000 milliseconds.
Connection/snapshot attempts that remain incomplete for three seconds are
restarted on the next timer tick. Starting the frontend before the owner is
supported. Reconnection preserves the draft/cursor/undo, refreshes the accepted
view, and resolves original request identities; it never automatically reoffers
offline drafts or requests whose outcome is unknown. Restarting the volatile
owner leaves lost outcomes unknown rather than executing them again.

Alt-S preserves the draft and requests shell handoff at the next response seam
(immediately when idle). The frontend closes its subscription before running
the remote PTY shell, so the owner continues producing and executing accepted work without
socket backpressure from an unread frontend. On return it resynchronizes queue
state and joins future output at a response seam. Missed output is discarded,
never buffered or replayed. Local C/Lua Alt-S remains between operations.
The remote shell runs in a fresh PTY created by the owner, using its environment
and working directory; the frontend uses
the same byte relay as the local adapter. Enter then `~.` terminates handoff
locally without waiting for the owner. The demo transport remains loopback-only
and unauthenticated; it is not a remote-access service. Local chat uses the local
PTY adapter; direct foreground shell execution has been removed. See the
[terminal adapter contract](terminal-handoff-design.md).
The owner detects peer closure even while PTY input is backpressured; ending a
dedicated demo PTY connection discards queued input rather than retaining it
after frontend exit. This does not change accepted queue work or its lifetime.
Ctrl-D on an empty editor detaches; accepted work and holds belong to the owner.
The `run-chat-without-delay` variants also work in remote mode: the frontend
requests zero producer delay when it attaches to the owner.

`softline_queue_backend` tests deferred outcomes and native PTY keys.
`softline_queue_backend_review` exercises revision changes and dismissal
during terminal input.
`softline_queue_tcp` starts the actual owner and fd adapter, proving admission
deduplication, hold handoff, approval FIFO and frontend teardown/reconstruction.
The released chat policy, shell and approval interactions also run against the
remote frontend and actual owner. VTE tests assert physical rows, wrapped and
truncated previews, focus, edit/discard, multiline input, themes and resize.
The reconnect tests kill/restart the actual owner while retaining a multiline
draft, check status and cursor/undo through repeated failures and retries while
typing, and start the frontend before an owner exists.
Another fixture accepts TCP but withholds the first snapshot, proving the
host's handshake deadline reconnects without a user key.
