# parser isolation — integration status (working document)

## current status (2026-12-14, supersedes the historical entries below)

the isolation architecture IS the shipping product since v0.1.35: the
`niatemu` binary is the iso ui and the fil-c parser is bundled in the deb
with its private runtime. what was once `niatemu-iso` is simply niatemu.

current hardening reality (supersedes stale references below): the ui
process ships ASan+UBSan full-family+TypeSan (mutually exclusive with
scudo/safestack, which they replace — detection power is a superset) plus
cfi+fortify and tsync seccomp; the parser remains fil-c+seccomp-confined.
on aarch64 the same asan stack is used (hwasan was evaluated and rejected
in favor of asan's deterministic redzones).

- parser process confined by seccomp (no exec/fs/net/ptrace) on top of
  fil-c memory safety
- multi-tab rendering correct (initial colors protocol), split panes
  correct (resize stride bug fixed), detach/merge migrate the parser
  process itself — full state preservation
- protocol extensions done: scrollback ring+graphemes+hyperlinks,
  wrap flags, osc52/notification/progress event channel, image/sixel
  transport via memfd+SCM_RIGHTS, session replay channel, prompt marks
- v0.1.35 hardening-pass fixes: deccolm resize, parser eof on shell exit
  (linux EIO), pty write-back of terminal responses, restored-session cwd
  argv off-by-one, notification string length, parser POLLHUP handling

the sections below are the historical development record — including the
period when iso was a separate binary pending a promotion decision that
has since been made.

## done and verified
- fil-c parser process (`niatemu-parser`) builds via meson custom_target
  with /opt/fil/bin/filcc; utf8proc vendored in third_party/utf8proc
- iso protocol v1: seqlock frames, string region, control channel
  (input/resize/wakeup), framing hardened with iso_read_full,
  non-blocking edge-trigger wakeup + client drain
- keyboard encoding state replica in IsoHeader (kitty flags, per-category
  arrays 0..7 excl 5, modifyOtherKeys triple) — key encoding stays
  client-side by design (output generation, not input parsing)
- renderer decoupled: TermCellView provider interface, termcore wrapped,
  iso shadow provider (iso_view_*) converting frames to TermCell arrays;
  verified bit-identical rendering through both paths
- end-to-end verified: prompt renders, input round-trips (echo output
  visible in frames)

## chosen integration architecture (link-time shim)
implement `src/isolation/iso_term_shim.c`: the ~60 public termcore API
functions sdl_platform/workspace/render actually use (full list below),
backed by IsoClient + IsoViewState instead of a live TermTerminal.
compile a separate `niatemu-iso` binary from the SAME sdl_platform.c
sources — zero refactoring of 476 call sites, zero cost to legacy path.
long-term this becomes the only binary once feature parity is reached.

### shim semantics mapping
- term_utf8_feed → no-op (parser owns feeding)
- term_take_output → empty (parser writes responses to pty itself)
- term_resize → iso_client_resize
- term_modes/cursor/palette/title/keyboard state → iso header fields
- term_view_cell_at/term_scrollback_cell_at → iso shadow (scrollback
  needs protocol extension: publish scrollback ring rows in shm)
- term_cell_grapheme → iso_view_grapheme
- input encoding functions (term_encode_*) → link the real input.c —
  they are pure functions, no shim needed
- images/sixel/prompt-marks/osc52/notifications → protocol extensions
  required; initially return empty/none (feature-degraded isolated mode)

### required protocol extensions (ordered)
1. scrollback ring in shm (rows already reserved in segment size)
2. hyperlink table export (string region) for osc8 tooltips/open
3. osc52 copy events + notification text + progress state in header
4. image placements are the hard one — sixel/png pixel data cannot
   cross shm as pointers; needs a pixel region + placement table
5. prompt marks for command navigation/copy-output

### spawn/wiring points in sdl_platform.c
- TerminalSession creation: in iso build, spawn niatemu-parser instead
  of posix_pty+term_new; PosixPty becomes a control-channel facade
  (write_bytes → iso_client_input)
- key encoding reads modes via shim accessors — unchanged code
- resize plumbing already flows through term_resize → shim converts

## known open design items
- resize-larger beyond spawn geometry: segment is fixed-size at spawn;
  either over-allocate max geometry (memory cost) or respawn protocol
- scrollback viewing needs shim-side logical row mapping replicated
  (logical_row_for_view etc. depend on scrollback structure)
- parser seccomp confinement not yet implemented (threat model requires)
- parser panic policy: tab must die visibly, not silently freeze

## update: link-time shim compiles — niatemu-iso binary exists
- iso_term_shim.c implements the full public termcore api surface (~55
  functions) over IsoClient/IsoViewState; meson target niatemu-iso links
  the SAME sdl_platform.c/workspace.c/pixman_render.c unchanged
- input.c/unicode.c link as pure functions (termcore-pure) — key encoding
  bit-exact against the header-published mode replica
- frame cache uses lazy refresh inside read accessors (const-drop casts
  are cache-only, documented + pragma-contained)

## remaining wiring before niatemu-iso runs a session (ordered)
1. spawn plumbing: in NIATEMU_ISOLATED builds skip posix_pty_spawn*
   (parser owns the pty); the three spawn sites are sdl_platform.c:2084,
   2910, 4946-5008
2. input path: write_bytes() writes to PosixPty master — needs a bridge:
   shim grows iso_shim_input_fd() returning a socketpair end + internal
   forwarder thread framing bytes as ISO_MSG_INPUT into the control
   channel; PosixPty.master = that fd in iso builds
3. pty-pump loop: no master fds exist in iso mode — the poll loop must
   instead poll iso_client_poll_fd; child-death detection keys off the
   parser process, not a shell pid
4. resize already routes through term_resize → iso_client_resize, but
   the fixed segment size caps growth — choose: over-allocate max
   geometry at spawn (simple, memory cost per user policy acceptable)
   or respawn protocol

## update: first working session (2026-12-13)
startup crash root-caused: shim violated the never-null term_title
contract. fixed. VERIFIED WORKING END-TO-END: shell prompt renders,
keyboard input round-trips through the bridge (echo test visible in
frames), tab strip + title tracking live.

### known visible bug: horizontal displacement artifact
glyphs land at wrong x positions after window geometry differs from the
parser's spawn geometry — suspect columns/stride desync between the
spawn-time segment sizing, the resize protocol path, and the shadow
geometry cache in iso_view_refresh. investigate: does iso_client_resize
reach the parser; does the segment cap reject the resize (spawn size
fixed!); does state->columns track header->columns correctly through
the realloc path.

### process hygiene note
repeated test runs leak parser processes (each ~19mb gc heap) — teardown
path (term_free → iso_client_destroy) needs verification: does destroy
reliably kill+reap the child?

## update: seccomp + scrollback + selection copy (2026-12-13 late)
- parser confined by bpf blocklist: no exec/fs/net/ptrace/modules/mount.
  debugging required separating three independent failure modes — see
  commit message for the inverted-jump story
- scrollback ring published; scrollback viewing verified visually
- selection copy transcribed from termcore — byte-identical extraction;
  soft-wrap joins are degraded (hard newlines at wrap points) until wrap
  flags reach the protocol
- REMAINING protocol extensions: wrap flags (easy — one bitmask row
  region), hyperlinks table, osc52/notification/progress events (needs
  parser→ui event stream beyond wakeup bytes — the drain logic must
  become real message demux first), images/sixel pixel transfer (the
  big one), prompt marks, working directory tracking, bracketed paste
  verification of the full key matrix against the mode replica

## update: events, hyperlinks, working directory, prompt marks (2026-12-14)
- control channel is SOCK_SEQPACKET end-to-end: one packet per message,
  framing cannot desync even under socket pressure
- transient events flow: bell/osc52(+targets+payload)/notification/
  overflow forwarded as framed messages, demuxed by the bridge into the
  shim; term_take_events and the copy accessors are real. verified
  end-to-end with shell-originated sequences
- progress state/value + working directory + prompt marks (up to 256)
  republished per frame; hyperlinks resolve for visible cells
- honest gaps: scrollback rows carry no hyperlink offsets or grapheme
  strings; interned string pointers are frame-lifetime (copy out if
  needed across frames); events use MSG_DONTWAIT — under sustained
  socket pressure they drop (the bridge drains aggressively; loss is a
  documented degradation, blocking the parser is never acceptable)
- REMAINING: images/sixel pixel transport (memfd+SCM_RIGHTS design —
  the large piece), scrollback string offsets, session restore,
  bracketed-paste key-matrix verification, release-build validation

## design note: image/sixel transport (the remaining large piece)
legacy flow: termcore parses kitty/sixel, emits TERM_EVENT_IMAGE, the
platform reads the payload (term_image_copy_payload), decodes pixels
(png-helper process for png — already isolated; direct RGBA passthrough;
term_sixel_take_rgba for sixel), uploads to the renderer keyed by
image_id. placements (term_image_placement_count/at) reference image_id
with logical_row/column/rows_span/cols_span/span_pending.
isolation design:
- payload transport: parser writes the complete payload into a fresh
  memfd and passes the descriptor over the control channel with
  SCM_RIGHTS in a new ISO_MSG_EVENT_IMAGE message (header carries id,
  flags: direct/sixel/png, width/height). zero-copy, bounded only by
  memory, no framing size limits
- sixel: pixels are already RGBA inside the parser — same memfd path,
  no re-encode; the shim hands the bytes to term_renderer_draw_image
  exactly like legacy term_sixel_take_rgba consumers do
- placements: fixed-capacity region in the main segment (256 placements
  x packed struct), republished per frame alongside cells — placement
  lifetime follows the same frame cadence as scrollback/cells
- term_image_set_span becomes a ui->parser message (id + span)
- cache eviction: image events carry a generation; shim drops memfds
  when placements no longer reference an id — mirrors termcore's
  cache eviction without needing a second channel
consumer wiring: sdl_platform's TERM_EVENT_IMAGE handling must run in
the shim (term_take_events returns TERM_EVENT_IMAGE, payload accessors
read the latched memfd) — the existing platform code then works
unchanged because the shim implements the same accessor contract

## update: images work end-to-end (2026-12-14)
kitty png image verified rendering in the isolated gui: parser (fil-c,
seccomp-confined) -> memfd+SCM_RIGHTS -> shim -> png-helper decode ->
renderer. protocol-level test: correct id/flags/exact payload length +
placement published. sdl_platform's image pipeline runs unchanged.
REMAINING gaps: scrollback rows lack hyperlink/grapheme string offsets,
session restore in iso mode, release-build validation, performance
pass on per-frame scrollback republishing

## update: session restore + memory cost measurement (2026-12-14)
- ISO_MSG_REPLAY: restore bytes feed the parser state machine directly,
  never the pty — verified end-to-end. session restore functional
- measured cost of isolation at idle: parser ~17MiB RSS (sparse shared
  segment + fil-c GC runtime) + ui ~26MiB — the documented price of
  memory-safe parsing, matching the predicted +20MiB. the segment is
  sparse: untouched rows cost no rss, so the number grows with actual
  terminal content, not with the layout cap

## debugging state: gui_scrollback_pager (2026-12-14, in progress)
symptom: automated test fails with "pager process did not appear" but
manual replication shows less running. export itself works (64-byte
export file written). one reproduction showed "iso: client spawn failed"
with NO memfd/socketpair/fork error printed — logically impossible
unless the fprintf ordering or a path without logging; view-init logging
added since. a later reproduction spawned the pager tab fine (2 parsers
visible). machine is heavily polluted with stale instances — xdotool
window targeting is unreliable. NEXT STEPS: clean all niatemu processes,
rerun with fresh Xvfb, check whether fork or view-init logging fires.
the retry window was raised to 5s for fil-c startup under load.

## debugging state part 2: broker-mediated parser spawn (2026-12-14)
ROOT CAUSE FOUND: the ui process is itself seccomp-confined and cannot
fork — the first parser spawns pre-sandbox, but every later terminal
(new tabs, pager) failed with fork EPERM. this is why the pager test
failed deterministically.
FIX IN PROGRESS: parser spawning delegated to the session broker
(already the architecture for shell spawning): SESSION_BROKER_TYPE_PARSER
creates memfd+seqpacket in the broker, forks the parser there, passes
both fds back in one SCM_RIGHTS message; shim adopts them. the parser
path resolves as the sibling of /proc/self/exe — never client-controlled.
CURRENT STATE: implemented end-to-end but the broker handler never runs
(no memfd_create in strace) — client-side request path under debugging.
the integration shell command shows correctly in the error path, so the
shim reaches the broker call; the failure is between write_all and the
broker loop dispatch. CHECK NEXT: whether read_request_maybe_fd expects
a different framing for fd-carrying requests, and whether the request
struct type field ordering matches on both sides.

## debugging state part 3: full root-cause chain established (2026-12-14)
FIXED: broker enum collision — SESSION_BROKER_TYPE_PARSER was 6u, same as
ENUMERATE; the enumerate handler answered parser requests. now 7u and the
broker spawn path works end-to-end ("parser fds sent for child").
REMAINING ROOT CAUSE (fully diagnosed): the ui seccomp sandbox blocks
clone/fork entirely — correct for legacy, where all threads exist before
sandbox installation. but the iso shim's input bridge creates a pthread
PER TERMINAL at term_new time, so the second and later terminals fail
bridge startup post-sandbox: input_fd becomes -1, the session creation
aborts, and the just-spawned parser leaks. explains every observed
symptom including the initial terminal working while tabs/pagers fail.
DESIGN FIX (chosen): replace per-terminal bridge threads with a single
multiplexing bridge thread created at first term_new (which always runs
pre-sandbox for the initial terminal). the thread polls a dynamic set of
control fds + per-terminal input pipes; terminal add/remove is signalled
through a self-pipe. alternative considered and rejected: allowing clone
in the sandbox (would defeat the fork restriction — the exact primitive
the sandbox exists to deny). alternative 2: hub-direct polling — requires
reframing the input path, larger change.

## debugging state part 4 (2026-12-14) — wakeup loop fixed, tab2 black-screen OPEN
FIXED AND PUSHED: the multi-khz frame spin — mirrored wakeup bytes were
pumped by read_hub_stream into term_write → ISO_MSG_REPLAY → parser →
republish → wakeup — infinite feedback loop plus control-byte injection
into terminal state. read_hub_stream now discards hub bytes entirely in
the isolated build. idle frame rate verified 0fps.
VERIFIED WORKING post-fix: gui_scrollback_pager, gui_tabs on legacy,
mux input forwarding for both tabs (keystrokes reach mux and forward),
event flow both directions (wakeup mirrors + ISO_MSG_EVENT_STATE masks
6/22 observed arriving), parser2 publishes correct cells + titles into
its memfd (verified by direct /proc/pid/fd reads: row0 contains the
shell prompt), window title updates for tab2 on switch.
OPEN BUG: second tab renders completely black despite all of the above
— the shim/renderer path for the second terminal never paints cells.
printf titles set in tab2 do not take effect either (window title falls
back to cwd-derived form). input forwarding is confirmed at the mux but
unverified end-to-end at the shell — one untested hypothesis: focus/
activation routing sends keystrokes to tab1's session. another: the
view shadow-copy path for the adopted (broker-spawned) memfd mapping
differs from the direct-spawned first terminal. debug prints were left
out of the committed tree; reproduce with xdotool type into a
ctrl+shift+t tab on Xvfb :77.

## debugging state part 5 (2026-12-14) — input loss isolated to second-terminal leg
NARROWED: tab1 is fully functional post-fixes (echo/render/events all
verified by screenshot). for tab2: parser publishes correct cells, mux
forwards keystroke bytes (observed), yet neither shell ever echoes the
typed text (verified by direct memfd cell reads — both parsers' row0
unchanged after typing). protocol-level input verified working in the
harness (iso_client_input round-trips echo). therefore the loss is in
the ui-to-mux or mux-to-parser leg SPECIFIC to post-sandbox sessions:
either (a) keystroke routing never writes to tab2's ui_fd (focus/
activation or hub write-slot issue), or (b) iso_client_input fails from
the mux context for the adopted control socket. next step: instrument
iso_client_input's return in the mux and the hub write return for the
second session; check whether pty_hub_write_fd finds the slot (fd
equality) and whether the hub thread drains output rings for unix
socketpair fds (writable polling may assume pty semantics).

## debugging state part 6 (2026-12-14) — tab2 input works; ONLY rendering broken
CORRECTION of part 5: input DOES reach tab2's shell — earlier probes read
only 20 cells and bash-integration prompts are longer than that, hiding
the echo. with a 60-char probe: parser2 row0 shows the typed text echoed.
so for tab2: input chain complete, cells correct in shm, events flowing,
wakeup mirrors firing — yet the pane renders black (with border artifacts
after forced resize, suggesting wrong memory rather than no repaint).
the remaining suspects are confined to the renderer binding for the
second session: pane-to-terminal mapping, geometry mismatch in the
shadow realloc path, or activation state. the cell provider itself is
proven correct (scrollback export of a second terminal passes).


## part 7 — multi-terminal rendering fixed (2026-12-13)

two root causes blocked second and later terminals, both fixed and verified:

1. **initial theme colors never reached the parser** — the shim stubbed
   term_set_initial_colors, so every parser published termcore's compiled-in
   black default background and all default-colored cells rendered
   black-on-black. the first terminal only appeared fine because its
   renderer color sync happened before the first black frame publish.
   fixed: ISO_MSG_INITIAL_COLORS carries fg/bg/palette16 over the control
   channel; the parser applies them via term_set_initial_colors and raises
   TERM_EVENT_COLOR_CHANGED so the ui re-syncs even mid-stream.
2. **tab shell resolution diverged from legacy** — the shim fell back to
   getenv("SHELL") for command-less spawns while the legacy broker uses the
   first terminal's shell; interactive bash with the ubuntu bashrc PS1 title
   hack then overwrote osc titles at every prompt. fixed: the shim resolves
   exactly like the legacy path.

plus: pty winsize — forkpty was invoked with a NULL winsize and resizes never
reached the kernel pty, so stty reported 0x0 in every iso terminal. the parser
now sets the initial winsize and applies TIOCSWINSZ on ISO_MSG_RESIZE.

test status on niatemu-iso (Xvfb, openbox):
- PASS: gui_tabs, gui_scrollback_pager, gui_command_output,
  gui_search_navigation, gui_image_protocol, gui_multi_window,
- PARTIAL: gui_split_panes — split creation and rendering verified visually,
  but the split is unreliable: exactly one parser survives the split (a
  defunct broker-side child suggests the second spawn or the first parser
  dies silently — stderr shows no spawn failure). terminal resizes and the
  winsize ioctl were exonerated by direct test. the visible symptoms (input
  after focus-switch lost, stty output missing) are consistent with one
  pane's parser being dead rather than an input-routing defect. next step:
  capture the broker-side spawn result and the parser exit status/signal
  (the broker never waitpid()s, so deaths are silent today)
- FAIL (untriaged): gui_tab_detach and gui_tab_merge (cross-process
  terminal migration — the migration protocol moves termcore state
  in-process in legacy; in iso the state lives in the parser process, so
  detach/merge needs a parser-handoff protocol that does not exist yet)

## 2026-12-13 update — handoff protocol landed

- detach/merge parser handoff COMPLETE: the parser process migrates wholesale
  (control socket + shm memfd + child pid through the broker, DETACH_ISO/
  ADOPT_ISO types). gui_tab_detach and gui_tab_merge pass on niatemu-iso.
- fixed: use-after-release of the loop-top cached active terminal — any
  mid-iteration session release (close/detach/merge) left the loop reading
  freed mmap memory; SIGSEGVed in legacy. re-read after the event loop.
- fixed: iso_client_map no longer retries 5s on invalid fd (post-handoff).

## known issues (open)

- ORPHANED PARSER LEAK: parsers survive UI death (observed 8+ orphans with
  ppid 1 after kill -9 of test instances). parser_main breaks on control
  EOF (recv == 0), so EOF never arrives — suspicion: the broker retains a
  copy of the control socket peer after spawning, keeping the channel open.
  fix: audit broker spawn path fd hygiene; alternatively parser should
  poll master for HUP or use a deathwatch (prctl PR_SET_PDEATHSIG cannot
  cross the broker double-fork — the broker is not the parent that matters).
- gui_tab_merge iso flake ~20%: activate_window sometimes times out in
  back-to-back test runs; double-launch alone is clean 4/4 — test
  environment interaction (stale control sockets in shared /tmp/niatemu-1000,
  leftover processes) suspected, product race not excluded.
- stale control-*.sock files accumulate in the runtime dir.
