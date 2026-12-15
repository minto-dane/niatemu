# Architecture

niatemu is a C17 terminal emulator built as a small verified core behind replaceable platform adapters.

## Process architecture (shipping configuration)

The shipped binary is `niatemu-iso`: escape-sequence parsing and all terminal
state live in a dedicated **Fil-C memory-safe parser process** per tab
(`niatemu-parser`, compiled with the filcc clang fork — memory errors are
structurally impossible inside it, not merely detected). The UI process
communicates with each parser over a seqpacket control channel plus a
shared-memory frame protocol (`src/isolation/`): the parser publishes cell
frames, scrollback, palette, title, cwd, mode bits and event flags; the UI
renders them and forwards input/resize/initial-color messages back. Terminal
responses (DA, DECRQM, color-scheme queries, kitty keyboard replies) are
drained by the parser into the PTY master it owns. The monolithic
`niatemu` binary (everything in one process) still exists as a build target
and fallback but is no longer what the installer/deb ships.

The release build stacks every mutually compatible clang-23 sanitizer in
no-recover mode — ASan, the UBSan family, local-bounds, unsigned-shift-base,
and implicit-conversion — on top of the
pre-existing hardening (CFI, scudo/FORTIFY=3, cf-protection, stack-clash
protection, zero-init). aarch64 uses the same ASan configuration plus
`-mbranch-protection=standard` (PAC/BTI). Sanitizer runtimes are statically
linked, so the deb needs no extra packages for them.

## Layers

1. `src/core`: pure terminal semantics. No SDL, fontconfig, PTY, heap-owned external resources, or platform includes. Compiled twice: once into the UI-addressable core library, once into the Fil-C parser.
2. `src/render`: converts immutable core snapshots into pixman images and glyph-cache operations.
3. `src/platform`: SDL3 windows/events and POSIX PTY integration. This is the only layer that may depend on platform APIs.
4. `src/isolation`: the shared-memory frame protocol, the UI-side shim implementing the same `term_*` interface the monolith uses against live core state, and the Fil-C parser main loop.

The UI is intentionally replaceable. Core code never exposes SDL types, pixman types, file descriptors, or UI concepts.

## Ownership and wakeup path

In the isolated build the terminal state machine is owned by the parser
process instead of the UI thread; the wakeup path below describes the
monolith, and the iso UI replaces the shared terminal object with the shim
while keeping the same single-owner rendering discipline.

- The UI thread owns the terminal state machine, screen grid, scrollback, input encoding, and rendering decisions. There is no concurrent mutation of core state.
- A single PTY reader thread performs blocking `poll(2)` wakeup on the PTY and copies bytes into a bounded single-producer/single-consumer ring buffer. It never parses terminal bytes or touches terminal state.
- The reader wakes SDL through a user event only when data or EOF arrives. Terminal parsing occurs in the UI thread after it drains the ring, preserving a single-owner core.
- When the ring is full the reader stops reading. This intentionally applies operating-system PTY backpressure instead of dropping output or allocating unbounded memory.
- Output to the child is symmetric: the UI thread enqueues input into a per-session SPSC ring and the hub thread writes it whenever `poll` reports the master fd writable. A child that stops reading therefore cannot freeze the UI or silently lose input — direct non-blocking writes would return partway through a paste and drop the rest. Writes larger than the 256KB queue plus kernel buffer are genuine flow control and may wait; anything smaller returns immediately.
- Renderer damage tracking uses exact per-row cell snapshots, not hashes. Rows whose cells or cursor state are unchanged are not rasterized again; any overlay invalidates the affected frame conservatively.

## UI chrome design system

All interactive surfaces — tab strip, buttons, menus, settings overlay, prompt
bars (search, paste/osc52/hyperlink confirmations), notification toasts,
unicode input, dialogs, badges — share a single theme-adaptive palette
(`UiChrome` in `sdl_platform.c`). The palette is derived once per frame from
the configured background/foreground luminance: dark themes get the muted
dark surfaces, light themes get light surfaces with a deeper accent for
contrast. No chrome color is hardcoded per-call-site; semantic colors (the
attention dot, the close-confirm red, the enabled/disabled value colors) are
fixed per intent but tuned per theme direction. Inactive-pane dimming fades
toward white on light themes and toward black on dark themes — a black wash
on a light theme reads as inversion, not de-emphasis.

## Display scaling

High-density displays are handled by rasterizing, not upscaling: the window
requests a high-pixel-density back buffer, the device-pixel ratio is measured
after creation (`SDL_GetWindowSizeInPixels` vs logical size) and the font
stack is rebuilt at `font_size * scale`, so every glyph is rasterized at the
true output resolution. Mouse input arrives in logical units and is converted
to device pixels once at the event dequeue point; every layout metric inside
the renderer stays in device pixels. Moving the window across displays with
different scales rebuilds the font stack through the scale-change event.

## Client-side window decorations

The window is borderless; the tab strip doubles as the title bar. Minimize,
maximize and close controls are custom-drawn at the strip's right end and act
on mouse-down. SDL's hit-test callback makes empty strip areas drag the
window and the outer 6px edges resize it, while interactive regions pass
through to normal mouse handling. The settings overlay's choice popups expand
beside the panel rather than overlapping it; one geometry helper is shared by
the renderer, click hit-testing and hover tracking so the three cannot
drift apart. Entry transitions use 100–200ms ease-out cubic timing per HCI
guidance (Nielsen Norman Group, Material motion).

## Idempotency and ordering model

The control channel is a unix domain socket: reliable, ordered, duplicate-free
delivery. Idempotency requirements therefore arise not from transport but from
**ordering independence** — shell output and control messages travel over
independent channels (pty vs control socket) and interleave arbitrarily under
load. The critical-system rules:

1. **Initialization must never clobber application state, regardless of
   arrival order.** Application-modified terminal state is tracked
   (`palette_modified`, `foreground_modified`, `background_modified`,
   `cursor_modified`) and seeding skips modified entries. OSC 104 resets
   clear the tracking. Regression: `test_theme_seed_never_clobbers_application_palette`.
2. **Repeated application is a no-op.** Seeding the same theme twice,
   resizing to unchanged dimensions, or re-setting the same image span leave
   observable state byte-identical. Regression:
   `test_seeding_is_idempotent_and_resize_stable`.
3. **REPLAY is a spawn-time prefix.** Restored scrollback semantically
   precedes all new shell output; the fresh shell's output belongs after the
   replayed past in every interleaving, so no ordering guarantee is needed.
4. **Events are loss-tolerant hints; state propagates through the seqlocked
   frame.** COLOR_CHANGED and friends may be coalesced, dropped or reordered
   — the shim diffs the published color state against the last-seen copy on
   every take and synthesizes the event on divergence, making propagation
   structurally independent of message survival.
5. **Destructive-read payloads are one-shot by design** (OSC52 clipboard,
   notifications, image memfds) — exactly like termcore's event slots.

## Memory policy

- Storage is bounded by explicit configuration: maximum columns, rows, scrollback lines, parser parameters, and response bytes.
- Allocation is concentrated at initialization and resize boundaries.
- The parser is not allowed to allocate per input byte.
- No recursive descent and no variable-length arrays.

## Verification boundary

Frama-C/CBMC and semantic tests target `src/core`. SDL/font/OS adapters are tested with runtime behavior, sanitizers, fuzzing at their input boundaries, and platform CI. A verification pass never claims more than the checked scope.

Persistent history intentionally uses a file descriptor opened before sandbox entry rather than relaxing filesystem syscalls after startup. This preserves the sandbox boundary while providing durable scrollback history.

Tabs are session objects rather than renderer-specific state. The SDL loop routes input to the active session while a single PTY hub reader feeds all active terminal cores. This keeps terminal semantics independent per tab; split panes, session restore, and cross-window tab moves are built on this workspace layer.

The broker is a deliberate privilege boundary: the sandboxed UI cannot execute new programs, while the pre-sandbox broker can only spawn the originally configured shell at a requested terminal size, or — for tab moves — re-spawn that shell while passing the existing PTY master fd (SCM_RIGHTS) and an in-memory session snapshot. Window and detached-window spawns validate the target against the broker's own executable — they can only re-exec niatemu itself; isolated-parser spawns always use the sibling niatemu-parser path. The initial shell command travels the same channel but originates from the unconfined startup process, which is already trusted.

On Linux, startup registers the UI process in a dedicated systemd user application scope (`app.slice/app-niatemu-<pid>.scope`) over the session bus before the first helper or parser is forked. All brokers, parsers, tab shells and their children inherit that cgroup, so monitors that aggregate applications by XDG cgroup convention (for example KDE Plasma System Monitor's Applications page, Mission Center's Apps page, and `systemd-cgtop`) include the whole process tree under niatemu. The registration never auto-starts a bus service, uses a private bus connection that cannot terminate the terminal, and falls back silently if systemd or the user bus is unavailable. If the process is already in an app-slice scope whose name identifies niatemu, registration is skipped. `NIATEMU_DISABLE_APP_SCOPE=1` opts out. Task managers that show only per-PID rows still report each process separately; grouping those rows is the monitor's responsibility, and merging the isolation processes into one PID would discard their security boundaries.
