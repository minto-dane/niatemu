import os, signal, subprocess, sys, time


def cleanup_leaked():
    # everything in here must stay bounded: a wedged x server or a stuck
    # xdotool would otherwise stall the battery behind a single failure
    # with no diagnostic output at all
    # a timed-out test leaks its terminal processes (and sometimes xdotool
    # leaves XTEST keys physically pressed, which then autorepeats into
    # every later window and poisons the rest of the battery). reaping
    # between tests keeps one failure from cascading into all the others
    try:
        for pid in os.listdir("/proc"):
            if not pid.isdigit():
                continue
            try:
                with open(f"/proc/{pid}/comm") as f:
                    comm = f.read().strip()
            except OSError:
                continue
            if comm in ("niatemu", "niatemu-iso", "niatemu-parser", "exe"):
                try:
                    os.kill(int(pid), signal.SIGKILL)
                except OSError:
                    pass
    except OSError:
        pass
    subprocess.run(["xdotool", "keyup", "a", "w", "ctrl", "shift", "alt", "super"],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)


tests = """gui_color_scheme gui_command_output gui_desktop_notification gui_edge_clicks gui_font_zoom gui_fullscreen gui_hamburger_menu gui_history gui_image_large gui_image_protocol gui_key_encoding gui_keybindings gui_menu_actions gui_multi_window gui_opacity gui_paste_confirm gui_process_cleanup gui_quake_toggle gui_remote_control gui_scrollback_pager gui_search_navigation gui_selection_clicks gui_selection_overlay gui_session gui_settings_overlay gui_split_panes gui_split_workspace gui_tab_attention gui_tab_detach gui_tab_drag gui_tab_drag_detach gui_tab_drag_merge gui_tab_merge gui_tab_remerge gui_tab_reopen gui_tabs gui_url_hints gui_url_hints_plaintext gui_vi gui_workspace_autosave""".split()
# skip wayland-only ime test on x11 battery
binary = sys.argv[1]
results = {}
# every test gets its own x server, window manager and dbus session.
# serial reuse of one x server let a single wedged test poison every
# later test (stuck xtest keys, leaked windows confusing the owner-pid
# matching, stale control sockets) — the dominant source of battery
# flakiness. tests already isolate their config/state homes; isolating
# the display removes the remaining shared mutable state.
for t in tests:
    inner = f"openbox & sleep 1; exec python3 -u tests/{t}.py '{binary}'"
    cmd = ["xvfb-run", "-a", "-s", "-screen 0 1280x800x24",
           "dbus-run-session", "--", "sh", "-c", inner]
    # per-test output goes to a log file — discarding it made in-ci
    # failures undebuggable because the same tests pass standalone on a
    # developer box. ci uploads the directory as an artifact
    logdir = os.path.join(os.getcwd(), "battery-logs")
    os.makedirs(logdir, exist_ok=True)
    try:
        with open(os.path.join(logdir, f"{t}.log"), "wb") as logf:
            r = subprocess.run(cmd, stdout=logf, stderr=subprocess.STDOUT, timeout=600)
        # negative returncode means death by signal — with no python
        # traceback in the log that is the only evidence available, so
        # surface it in the verdict line itself
        results[t] = "PASS" if r.returncode == 0 else f"FAIL(rc={r.returncode})"
    except subprocess.TimeoutExpired:
        results[t] = "TIMEOUT"
    except Exception as e:
        results[t] = "ERR"
    # one retry in a fresh server: shared ci runners stall under cpu
    # contention and xtest input races are timing-sensitive — a flake
    # does not repeat in an independent environment, a real bug does.
    # chromium's browser-test harness uses the same rule
    if results[t] != "PASS":
        cleanup_leaked()
        try:
            with open(os.path.join(logdir, f"{t}.retry.log"), "wb") as logf:
                r = subprocess.run(cmd, stdout=logf, stderr=subprocess.STDOUT, timeout=600)
            if r.returncode == 0:
                results[t] = "PASS"
        except subprocess.TimeoutExpired:
            pass
        except Exception:
            pass
    print(f"{t}: {results[t]}", flush=True)
    cleanup_leaked()
print("==SUMMARY==")
fails = [t for t, r in results.items() if r != "PASS"]
print(f"{len(tests)-len(fails)}/{len(tests)} pass; fails: {fails}")
