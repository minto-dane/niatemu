#!/usr/bin/env python3
"""Regression coverage for detaching a tab into a new window and dragging it
back into the original window. Dragging right-to-left while the dragged tab's
source window is on the right makes the captured pointer enter negative
window-local coordinates; those must not be converted to unsigned (UB) in the
hover hit-test or terminal mouse reporting, or the source window aborts and
closes mid-merge. The source shell enables mouse reporting to exercise both
coordinate paths."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys
import os as _xos
_xsys.path.insert(0, _xos.path.dirname(_xos.path.abspath(__file__)))
from gui_xserver import start_private_xserver, stop_private_xserver
_xserver = start_private_xserver()
os.environ["DISPLAY"] = _xserver[0]
import atexit as _xatexit
_xatexit.register(stop_private_xserver, *_xserver)


application = Path(sys.argv[1]).resolve()


def niatemu_windows():
    found = subprocess.run(
        ["xdotool", "search", "--class", "niatemu"],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
    ).stdout.split()
    result = []
    for candidate in found:
        owner = subprocess.run(
            ["xprop", "-id", candidate, "_NET_WM_PID"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
        ).stdout
        if "=" not in owner:
            continue
        try:
            pid = int(owner.split("=")[-1].strip())
        except ValueError:
            continue
        result.append((candidate, pid))
    return result


def activate(window):
    subprocess.run(["wmctrl", "-i", "-a", hex(int(window))],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", window],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    time.sleep(0.25)


def window_for_pid(owner_pid, timeout=6.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid == owner_pid:
                subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")


def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)


def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", command], check=True)
    key(window, "Return")


def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()


def wait_title(window, expected, timeout=6.0):
    deadline = time.time() + timeout
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return
        time.sleep(0.05)
    raise AssertionError(f"expected title {expected!r}, got {actual!r}")


def geometry(window):
    out = subprocess.check_output(["xdotool", "getwindowgeometry", "--shell", window], text=True)
    values = {}
    for line in out.splitlines():
        if "=" in line:
            key_name, value = line.split("=", 1)
            values[key_name] = int(value)
    return values


env = os.environ.copy()
env["XDG_RUNTIME_DIR"] = env.get("XDG_RUNTIME_DIR", "/tmp/xdg")
# exercise the Wayland drag-back fallback (no X11 dock hit-testing) even when
# the battery runs on X11: dragging the sole tab out of a single-tab window
# must merge it into the other niatemu window rather than spawning another
env["NIATEMU_DISABLE_X11_DOCK"] = "1"
process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, env=env)
try:
    win_a = window_for_pid(process.pid)
    activate(win_a)
    type_command(win_a, "printf '\\033]0;alpha\\007'")
    wait_title(win_a, "alpha")
    key(win_a, "ctrl+shift+t")
    time.sleep(0.7)
    activate(win_a)
    type_command(win_a, "printf '\\033]0;beta\\007'")
    wait_title(win_a, "beta")

    # detach beta into an independent window (source A keeps alpha)
    key(win_a, "ctrl+shift+b")
    deadline = time.time() + 8.0
    win_b = None
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid != process.pid:
                win_b = candidate
                break
        if win_b is not None:
            break
        time.sleep(0.05)
    if win_b is None:
        raise AssertionError("detached window did not appear")
    wait_title(win_b, "beta")
    wait_title(win_a, "alpha")

    # enable mouse reporting in the detached tab so drag motions are also
    # classified as terminal mouse reports while the pointer crosses the
    # source window's left/top edges
    activate(win_b)
    type_command(win_b, "printf '\\033[?1002h'")
    time.sleep(0.3)

    # place the detached source on the RIGHT of the original target: dragging
    # beta back leftwards through the strip enters negative source x/y
    subprocess.run(["wmctrl", "-i", "-r", win_a, "-e", "0,30,60,600,300"], check=False)
    subprocess.run(["wmctrl", "-i", "-r", win_b, "-e", "0,650,60,600,300"], check=False)
    time.sleep(0.7)
    geo_a = geometry(win_a)
    geo_b = geometry(win_b)
    start_x = geo_b["X"] + 60
    start_y = geo_b["Y"] + 10
    target_x = geo_a["X"] + 300
    target_y = geo_a["Y"] + 10
    subprocess.run(["xdotool", "mousemove", str(start_x), str(start_y)], check=True)
    time.sleep(0.2)
    subprocess.run(["xdotool", "mousedown", "1"], check=True)
    time.sleep(0.2)
    steps = 16
    for step in range(1, steps + 1):
        x = start_x + (target_x - start_x) * step // steps
        y = start_y + (target_y - start_y) * step // steps
        subprocess.run(["xdotool", "mousemove", str(x), str(y)], check=True)
        time.sleep(0.05)
    time.sleep(0.3)
    subprocess.run(["xdotool", "mouseup", "1"], check=True)

    # the emptied source window must close; the target window must survive and
    # contain both tabs with the migrated shell responsive
    deadline = time.time() + 8.0
    while time.time() < deadline:
        if not any(candidate == win_b for candidate, _ in niatemu_windows()):
            break
        time.sleep(0.05)
    else:
        raise AssertionError("detached source window did not close after merge")
    if process.poll() is not None:
        raise AssertionError("target window process died during remerge")
    time.sleep(0.6)
    activate(win_a)
    key(win_a, "ctrl+shift+1")
    time.sleep(0.5)
    wait_title(win_a, "alpha")
    key(win_a, "ctrl+shift+2")
    time.sleep(0.5)
    wait_title(win_a, "beta")
    # the dragged tab had mouse reporting enabled, so the drag also injected
    # mouse escape bytes into its shell input; interrupt/clear before proving
    # the migrated shell is still responsive
    key(win_a, "ctrl+c")
    time.sleep(0.15)
    key(win_a, "ctrl+u")
    type_command(win_a, "printf '\\033]0;remerge-alive\\007'")
    wait_title(win_a, "remerge-alive")
finally:
    try:
        process.terminate()
        process.wait(timeout=2)
    except Exception:
        try:
            process.kill()
        except Exception:
            pass

print("detach and drag-back remerge passed")
