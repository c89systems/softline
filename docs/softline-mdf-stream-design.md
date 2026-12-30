# Composable Live Output: Softline and libmdf

## Renderer boundary

The application owns the producer, event transport, Markdown renderer, renderer
options, and document boundaries. The chat examples and integration tests use
the libmdf SDK. Softline's installed C and Lua interfaces accept byte strings
and have no libmdf dependency.

libmdf 0.24.0 supports incremental feed, a bound sink, and in-document width
and margin changes through `set_geometry()`. The chat composer updates both
renderer geometries on the Softline owner thread before feeding later
Markdown. Softline reads the terminal dimensions for its native prompt.
The composer uses a two-column left margin except on very narrow terminals,
where it drops the margin to retain libmdf's three content columns. Neither
Softline nor the examples recreate or replay an unfinished Markdown document.
Softline never infers libmdf margins. The example supplies its borrowed stdout
fd to libmdf's destination-aware ANSI AUTO policy: terminal output is themed,
and redirected output is escape-free.

## Generic Softline output session

One editor may have one open live output session. Public C receiver methods
and equivalent free functions begin the session, write a byte span, and end
the session. Lua exposes the same lifecycle on its editor userdata. The API
uses Softline-owned names and byte strings only, no renderer-specific types.

The session is owner-thread-only. A producer thread/process hands fragments to
the application through a pipe or another bounded transport. The application
registers its descriptor with `sl_watch_add()` (Lua: `watch_add()`), drains it
on the editor thread, feeds its renderer, and forwards each sink emission
directly into the Softline session. Softline does not buffer whole messages,
interpret Markdown, own the transport, or run a worker. Complete units reach
the terminal when the write returns with chat on screen. While the
read-only transcript viewer occupies the terminal, chat writes enter a bounded
backlog. The retained portion is displayed when the user returns to chat. See
[transcript behavior](transcripts.md#native-editor).

Softline adds no content bytes, response separator, or space at chunk
boundaries. With an active prompt, a write that ends exactly at the terminal's
right edge can change how the next write wraps; the scoped exception below
describes this case. Terminal cursor and style controls surround native writes
to isolate the editor. Output position and producer style are tracked by
Softline rather than by terminal cursor save/restore sequences. Native LF
positioning follows the output TTY's OPOST/ONLCR settings; producer bytes are
unchanged. While Softline owns raw mode, kernel tab expansion (`TAB3`/`OXTABS`)
is disabled: the kernel counts ANSI bytes rather than terminal cursor
movements, so its expansion cannot track the VT cursor. Tabs reach the terminal
unchanged. Original flags are restored when raw mode is released, including
for a separate output TTY. Other output flags, including OPOST/ONLCR, are
preserved. Native writes after raw-mode release (including a returning SIGINT
handler) temporarily disable output tab expansion and restore the flags before
returning. They do not reacquire raw mode or flush pending input. A failed
native session startup restores raw mode only when
that startup acquired it, preserving raw mode already owned by the editor.
Ending a session does not finish a Markdown document. The application calls its
renderer’s document lifecycle itself. Each successful write accepts its entire
span. An error can occur after processing a prefix. A zero-length write is a
no-op. Writes after end and overlapping begins fail. Use `sl_print_above()`
for finite output between live sessions.

The quoted-prompt helper writes submitted text literally into an open session
between external renderer segments. It wraps at the current output width,
repeats a configurable prefix on each visible row, styles the prefix and
italic text independently, and adds only missing line breaks for one empty
row on either side. Prompt text does not pass through libmdf. The optional
status message sits above the status line, may change during a live session,
and wraps continuation rows under its configurable first-row prefix. Both
features are exposed through the C receiver/free functions and Lua methods.

## Terminal ownership and geometry

The output session and editor prompt have one serial terminal owner. A
full-terminal transcript begins at the existing terminal cursor. The editable
prompt stays at the current terminal bottom during active editing, including
after height growth. A retained frame between editor calls follows native
reflow until editing resumes. Changed prompt cells or placement are updated.
The VT scroll region ends immediately above the current prompt
frame. Native producer bytes are written unchanged. Softline retains bounded
partial ANSI/UTF-8 parser state and an output cursor. The terminal owns
wrapping and scrollback. Positions are distances from the terminal bottom.
Resize reconciliation uses terminal dimensions and the tracked layout of the
old prompt. Unchanged prompt rows that
fit the new width keep their cached cells. The logical prompt frame survives
successive width changes so a wrapped physical row does not become a new
independent source row. Width resize rebuilds only prompt
layout; transcript reflow remains owned by the terminal. Plain ASCII lines use
scalar cell counts. Unicode cursor advances share the prompt scalar width
helpers, without glyph span tables or transcript reflow reconstruction. For an opaque unfinished line, resize keeps the tracked column and
clamps it only if it is offscreen; exact continuation after its reflow is an
accepted limitation below.
Carriage return moves the producer cursor without discarding cells to its
right. A plain ASCII line's visible extent remains available for resize
positioning; producer bytes continue to pass through immediately.
When no prompt frame has been rendered, the live cursor belongs to the producer.
Writes leave that cursor in place, preserving native pending wrap and Unicode
clusters across chunks. No editor rows are reserved until a frame exists.
On height growth, Softline anchors the live producer cursor with relative moves
and returns any restored rows to terminal history. With a pending wrap,
Softline leaves the native cursor in place until a write moves off the edge or
the editor needs the cursor. Styling and zero-width characters can still reach
the original row, even across fragmented writes.
A new terminal owner establishes a fresh row at the bottom and preserves
prior contents in the terminal and its scrollback. Ordinary stream reopen
can reuse an append point that Softline still owns. No output boundary
requests or reads cursor-position reports.

A viewport-shift counter tracks scrolls generated by the session. On height
growth, Softline anchors a retained frame or a single-row active frame with
relative moves from its live cursor, even when terminal history was cleared
or disabled. Any restored rows return to history, and a retained frame can sit
above the new bottom until editing resumes.
Moving to an editor or temporary parked cursor releases
producer ownership, so later writes use the stored output position. Rendering
a prompt sets its actual margin.
At a known right edge with an active prompt, returning to the editor clears the
terminal's pending-wrap state. A later printable continuation uses CR and IND
to reach the next row without overwriting the last cell. This is a hard row
boundary in terminals that distinguish hard and soft wraps. Producer-emitted
LF is handled normally; no extra row advance is needed when LF comes next.
Finite callbacks and live writes share the same native geometry reconciliation.
Finite output reconciles the retained prompt before invoking its producer and
again after each callback returns, including EOF. A resize during a callback
uses the same tracked cursor delta as a live write. Before dispatching ready
watches the editor normally reconciles a resize. An open dialog coalesces
passive resizes for 100 ms after the last observed geometry change. A watch
that writes output updates the margins and cursor using the retained dialog
rows, including any that wrapped below the caret. If those rows leave less
than two rows for output, Softline immediately fits the dialog to the new
viewport. The producer never waits for the timer. Ordinary readline reserves
its optional live scroll region at startup or between producer callbacks when
enabled later. The pinned frame uses the configured wrap width, capped at the
physical width, and the terminal dimensions determine its placement. On
submission Softline restores full-screen margins and advances below the frame.
Physical resize updates internal geometry, restores the reserved output margin
and repositions an active editor at the terminal bottom. Restoring margins
invalidates the cached hardware cursor even when the text is unchanged; the
renderer restores the input cursor before returning. Retained-frame output
preparation also restores the input cursor when an incomplete or rejected
fragment emits no producer bytes; a later feed is not needed to restore it.
The incremental ANSI/UTF-8 validator is unchanged. Each batch that positions
the producer cursor establishes its output margin alongside the producer bytes,
cursor moves, and prompt return.
Ctrl-L performs an owner-thread layout reset. It rereads PTY geometry,
reasserts owned margins and repaints every visible prompt/status/queue row,
including unchanged cached rows. Cached ownership and reflow geometry remain
available; producer counters, pending ANSI/UTF-8 fragments, draft/cursor,
history-search state and queue/approval identities remain unchanged. This
operation does not clear terminal history or replay producer bytes. Hosts may
remap it through the RESET key action without changing the receiver layout.
Margin state is not cached across these batches because terminal resize can
reset it after the new PTY size becomes observable.
Softline leaves recovery of cells clipped off the top to the terminal history. When an unfinished line leaves the screen, its next
fragment resumes at the first visible output row. If the clipped position was
at a hard line boundary, new output starts next to the prompt. Neither case
changes cells or blank rows already in scrollback.
Width reflow resets a clipped endpoint during resize reconciliation rather than
waiting for another feed. A shrink followed by growth without intervening
producer bytes must not revive that invalid row or column over earlier output.
Height-only round trips retain the native history position until a feed needs
to address it. This changes only endpoint counters; producer bytes remain
unbuffered.
Clipping resets physical column and wrap measurements without ending the
producer line. Repeated resizes, SGR-only writes and CR preserve unfinished-line
state; an actual LF establishes the hard line boundary.
A cached previous prompt frame allows
patches of only changed cells; native feeds preserve unchanged prompt cells
and restore the editor cursor. Erasing an owned prompt row uses the default
background and erase-to-end from column zero. This avoids leaving a full-width
blank row that native terminal reflow can split when the width shrinks.
Bottom-anchored forms and approval dialogs paint the background to the right
margin with explicit cells. The terminal wraps the dialog as one logical
line. This keeps a small width reduction from adding a continuation row for
every separator and field. Resize maps the retained dialog and its caret
through those same wraps before repainting. Ordinary prompt rows keep their
independent line boundaries. As with other main-screen output, cells pushed
into scrollback by the terminal are outside the editor's reach.

The output margin follows the current rendered
prompt height, with no empty queue slots or absent status-message rows. Growth
scrolls existing output cells only enough to fit; shrink returns freed rows
without moving transcript cells. The editor pages only at physical capacity.
Native feeds batch bounded chunks with cursor restoration, retrying short
writes as needed, without hiding the cursor or repainting unchanged frames.
Ending chat restores the full scroll
region and clears only input rows, preserving queue and status rows. The cursor
stays at column zero on the current input row without a newline or scroll.

The geometry model follows the terminal's live cursor rather than a saved
terminal cursor slot. [tmux's resize implementation](https://github.com/tmux/tmux/blob/3.6/screen.c)
moves rows above the cursor into history on shrink and pulls history back on
growth; it resets scroll margins after height changes. The
[Codex history writer](https://github.com/openai/codex/blob/main/codex-rs/tui/src/insert_history.rs)
uses a full-width vertical scroll region above its editable viewport and
application-owned coordinates to return to the input cursor. Softline applies
that separation to incremental producer writes and retains only the prompt
frame for cell comparisons.
`clear_prompt_on_exit = 1` selects clearing the whole prompt area and returning
below the transcript. `output_stream_end_for_handoff` applies the same
full-frame close for one call at a foreground-program boundary. See
[terminal ownership](terminal-handoff-design.md#terminal-and-output-ownership)
for call order and validation errors.
Ending an ordinary stream inside an active editor retains the
prompt and scroll region for later finite output or another stream. Closing
the handle always restores terminal state. Non-TTY sessions emit no teardown
controls. Ctrl-C restores unrestricted scroll margins, the bottom input cursor,
and termios before raising SIGINT. If a handler returns, the existing native
output session remains available and its scroll margin is reinstated.
Native chat needs at least three terminal rows: two for output and
one for the prompt.

Rectangular viewports and bounds configuration are unsupported. Native chat
always uses the physical terminal width. `sl_set_screen_width()` controls
ordinary readline wrapping; it cannot rewrap producer output in a chat session.
Without an active readline, changing the hint leaves native output geometry
untouched. The next write or session close reconciles any physical resize.
Softline detects dynamic dimensions through `TIOCGWINSZ` without taking
ownership of `SIGWINCH`. An application may register its own signal/self-pipe
or other event source to update its external renderer before feeding more data.
Input bytes, editor cursor position, queue contents and pending parser state
survive resize. Memory use is independent of completed transcript length;
feed state is bounded independently of unfinished line length. The stream
accepts one-byte fragments indefinitely.

## Compatibility and public surfaces

The C and Lua surfaces expose a single native chat layout. Use either the
editor receiver or its matching free functions in C. The comments on public
declarations cover ownership, thread context, lifecycle, and errors.
Lua methods expose the same contract. Lua cannot invoke its VM
from a foreign producer thread; a watched descriptor supplies owner-thread
events. The core and Lua libraries do not import libmdf.

### Shared-library ABI

See the [README](../README.md#build-and-test) for the current ABI and rebuild
requirements.

### Review exception: withdrawals after queue eviction

The production executive chose to keep withdrawal suppression local to the
pending request and the [bounded queue view](queue-backends.md#requests-and-observations).
Once both are gone, the same revision can return under a new request ID.
The owner checks the item ID and revision before removal. This keeps local
memory bounded without blocking new withdrawals on rows outside the view.
Revisit this boundary if the subscription gains a final removal signal
for evicted items.

### Review exception: active-prompt right-edge continuation

The production executive accepted this tradeoff on 2026-09-29 for generic
native output with an active prompt. If a known ASCII write ends at the terminal's
right edge and a later write continues the same line, Softline uses CR and IND
because returning to the prompt has cleared the terminal's pending wrap. The
continuation stays visible without overwriting the last cell, but the row is
hard-wrapped: widening the terminal may not join it with the previous row.
If a Unicode grapheme crosses that same boundary, a combining mark or joiner
may fail to attach to the preceding character. Softline does not buffer or
replay producer text to repair the cluster. This exception does not apply while
the producer owns the terminal cursor before the first prompt frame, or when
the producer emits LF before continuing. The chat example gives libmdf its
current geometry and forwards its sink emissions; libmdf's explicit line wraps
avoid the seam in the tested ordinary paragraphs, but sink writes have no
general line-boundary guarantee. Reconsider this exception if lossless
arbitrary-chunk Unicode output with an active prompt becomes a requirement or
if a portable solution preserves pending wrap without reintroducing the
rejected cursor-ownership, replay, or buffering behavior.

The terminal can also harden a wrap when output reaches the bottom of its
scroll margin. VTE retains that row boundary after width growth in the
40-to-52-column reproducer; tmux reflows the corresponding rows in the
30-to-80-column growth regression. Softline cannot infer which physical row
will hold the continuation from a producer-byte cell count alone. Resetting
the count at every margin scroll fixes the VTE case but overwrites output in
tmux. Without transcript replay or a terminal text query, exact continuation
at this seam is outside the accepted native-streaming contract.

### Review exception: output clipped behind a bottom-anchored prompt

The production executive accepted terminal-native clipping without replay on
2026-09-29. A physical height shrink keeps the actual terminal cursor at the
prompt. With little or no prior scrollback, an unfinished output line can then
move above the visible screen, even when its tail is retained by the terminal.
For example, emit 35 ASCII cells, CR, and Q at 40 columns, then grow to 80 by
12 rows and shrink to 30 by 8 rows. The producer cursor can no longer address
its original cell while the prompt remains at the bottom. Softline continues
at the first visible output row, as specified in the README. It does not
replay or buffer producer text, and it does not move the terminal cursor away
from the input prompt during idle resize. Exact agreement with a promptless
terminal's cursor in this offscreen case is outside the supported contract.

Unicode/tab retained tails also have the opaque-feed limitation below.

### Review exception: concurrent physical resize

VT has one hardware cursor and no atomic operation combining a PTY size
snapshot with a terminal write. A resize between those operations can apply
an in-flight producer batch to a different row, including for ASCII output.
This is an accepted limitation of the terminal-native layout. The application
can reconcile after the geometry settles before resuming synchronous output.

The VTE and tmux resize checks coordinate the producer, terminal allocation
and editor polling so they verify a settled resize. Input responsiveness is
tested with the editor running.

### Reconciliation after resize

Synchronous producers can call `sl_output_stream_reconcile()` on the owner
thread after resize settles and before the next write. It reapplies the
tracked layout using the new PTY dimensions and preserves queued input,
draft, cursor, queue, history, status and incremental UTF-8/SGR state.

Width reflow of earlier hard-ended lines can change the visible transcript
geometry beyond the tracked current line and prompt. The terminal owns this
reflow. Softline updates its owned frame and forwards producer bytes without
retaining or replaying the transcript. A concurrent geometry change during
a physical write remains subject to the resize race described above.

### Review exception: opaque feed

The production executive requires zero intentional feed latency, unchanged
producer bytes, no transcript replay and no glyph-span reflow model. Softline
tracks the cursor locally using scalar cell widths. UTF-8 validation is bounded parser
state; no grapheme lookahead or full-message buffering is introduced. Prompt
layout remains separate. Conventional scalar widths cover ordinary accents,
combining marks, format controls, wide characters and table borders, using
Unicode 16.0 scalar properties. Terminal Unicode versions and emoji
shaping may differ and can misplace an active-prompt continuation. This limit
must not be addressed by adding feed waits or changing producer bytes.

After an unfinished Unicode/tab line reflows on width resize, its tracked
endpoint cannot identify the terminal's new logical position. Softline retains
the tracked column and clamps an offscreen column; continuation can land in
a gap or overwrite text. This includes CR-overwritten tails, wide cells crossing
a new margin, and tabs narrowed below their original span. Softline tracks
pending wrap, including after UTF-8 text at unchanged dimensions. A split
cluster can still lose its attachment when cursor ownership changes. Softline does not build a glyph/span
model, add per-character probes, buffer graphemes, or replay the feed to recover
these cases. This exception does not permit modifying producer bytes or clearing
transcript cells during resize. Plain ASCII continuation, normal prompt layout,
ordinary scalar Unicode rendering away from those right-edge ambiguities, byte fidelity
and terminal-state restoration remain tested requirements. Reconsider only if the production executive changes the
opaque-feed/latency contract. The CR-tail diagnostic retains a reproducer.

## Verification

Run the retained-frame and streaming checks with the normal native test
entrypoint, which prepares the terminal tools and builds the fixtures.

```sh
./scripts/test.sh -R '^softline_(retained_.*|reconcile|feed_latency|libmdf_.*)$'
```

The PTY and real-terminal tests check byte fidelity, complete transcript rows,
scrollback, draft and cursor preservation, and restoration of terminal flags.
They exercise split UTF-8 and ANSI input, quoted output, tiny terminals,
partial and complete lines, and the handoff between producer and prompt.
The tests for raw writes after reflow include cases using
`sl_output_stream_reconcile()` before the next write.

The standalone `cmake/retained-resize-tests` diagnostic suite also exercises
raw continuation without reconciliation. That suite includes cases outside
the supported continuation contract described above. The main native suite
checks the supported path. Failed diagnostics retain terminal cells and
scrollback in their owned build directory.
