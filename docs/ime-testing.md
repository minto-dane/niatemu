# Japanese IME end-to-end testing recipe

Verified working 2026-12-11 with ibus 1.5.26 + ibus-mozc + weston nested
in the X11 desktop. The recipe:

1. ibus daemon: start on a dbus session bus with the panel:
   `setsid ibus-daemon -drx` (never `--panel=disable`: the engine-to-context
   binding and the candidate UI depend on panel-side state).
2. mozc engine: install `ibus-mozc` (the anthy engine in this environment
   had unresolvable python binding breakage; mozc is C++ and robust).
   Run `ibus write-cache` once so the daemon registry picks it up.
3. The engine only converts after activation (hiragana input mode). Send
   the property activation once: `InputMode.Hiragana` via the input
   context, or toggle through the panel.
4. CRITICAL client-side fact: the input context must advertise the right
   capabilities or the daemon forwards nothing — IBUS_CAP_FOCUS (8) and
   IBUS_CAP_PROPERTY (16) are required for the engine to bind and convert;
   IBUS_CAP_PREEDIT_TEXT (1) is required for preedit forwarding. SDL sets
   these only when the application opts in via the
   `SDL_HINT_IME_IMPLEMENTED_UI` hint — which niatemu now does
   ("composition,candidates").
5. XDG_CONFIG_HOME isolation breaks ibus silently: SDL reads the daemon
   address from `$XDG_CONFIG_HOME/ibus/bus/<machine-id>-unix-<display>`.
   Test harnesses that redirect XDG_CONFIG_HOME must symlink the real
   `ibus/bus` directory into the redirected tree.
6. weston nested: `weston --backend=x11-backend.so --socket=wayland-ime-test`
   inside the X11 desktop; keystrokes injected with xdotool into the weston
   X11 window are forwarded as wayland keys. weston only ships
   zwp_text_input_manager_v1, so SDL falls back to its ibus (dbus)
   integration — exactly the path real compositors without text-input-v3
   use.
7. SDL on wayland needs a renderer to map a surface: surfaces that never
   commit a buffer are never mapped and never receive keyboard focus.
   Presentation uses the wl_shm window framebuffer (local SDL patch
   patches/sdl-wayland-shm-framebuffer.patch) — no GL stack is needed and
   memory matches the X11 cost. japanese conversion re-verified on this
   path: typing nihongo shows にほんご/日本語/日本語字幕 candidates.
8. weston locks its desktop after idle time (green-circle unlock screen).
   For unattended testing start it with `--idle-time=0`.

Verification evidence: typing `nihongo` produced live preedit
に→にほ→にほんご rendered inline in niatemu with the mozc candidate
window (日本語/日本語字幕/日本語版), and Enter committed 日本語 text to
the shell. `kyouha` showed preedit うきょうは with candidate 今日は.

X11/XIM caveat: on bare X11, SDL uses the legacy XIM protocol rather than
dbus-ibus. ibus-x11 in this environment does not engage input-context
filtering (keys arrive unfiltered even in xterm), so XIM-based preedit
could not be validated here; that failure is environmental, not
application-level.
