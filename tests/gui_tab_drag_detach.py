#!/usr/bin/env python3
"""Reproduction/verification for drag-out detach with multiple tabs:
dragging one of three tabs below the strip and releasing outside the window
must tear it off into a fresh window while the original window keeps the
remaining two tabs, both windows rendering correctly."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys, os as _xos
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
        pid = owner.split()[-1] if owner.split() else "0"
        result.append((candidate, int(pid)))
    return result

def activate_window(owner_pid):
    deadline = time.time() + 6.0
    while time.time() < deadline:
        for candidate, pid in niatemu_windows():
            if pid != owner_pid:
                continue
            subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            activated = subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            if activated.returncode == 0:
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def key(window, chord):
    subprocess.run(["xdotool", "key", "--window", window, chord], check=True)

def type_command(window, command):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "12", command], check=True)
    key(window, "Return")

def title(window):
    return subprocess.check_output(["xdotool", "getwindowname", window], text=True).strip()

def wait_title(window, expected):
    deadline = time.time() + 6.0
    actual = ""
    while time.time() < deadline:
        actual = title(window)
        if actual == expected:
            return
        time.sleep(0.05)
    raise AssertionError(f"expected {expected!r}, got {actual!r}")

def xdotool(*args):
    subprocess.run(["xdotool"] + [str(a) for a in args], check=True)

def shot(path):
    subprocess.run(["import", "-window", "root", str(path)], check=False)

process = subprocess.Popen(
    [str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
)
shots = Path(tempfile.mkdtemp(prefix="dragdetach-shots-"))
print("shots:", shots)
try:
    window = activate_window(process.pid)
    type_command(window, "printf '\\033]0;w1-first\\007'")
    wait_title(window, "w1-first")
    key(window, "ctrl+shift+t")
    time.sleep(0.6)
    type_command(window, "printf '\\033]0;w1-middle\\007'")
    wait_title(window, "w1-middle")
    # On Linux the procfs directory size is the fd count even when the
    # sandbox prevents listing individual descriptors.
    fd_dir = Path(f"/proc/{process.pid}/fd")
    two_tab_fds = fd_dir.stat().st_size if fd_dir.exists() else 0
    key(window, "ctrl+shift+t")
    time.sleep(0.6)
    type_command(window, "printf '\\033]0;w1-last\\007'")
    wait_title(window, "w1-last")
    type_command(window, "echo middle-content-marker")
    time.sleep(0.3)

    # drag the middle tab downward out of the strip and release outside the
    # window (far below): should tear off into a new window
    xdotool("mousemove", "--window", window, "180", "8")
    time.sleep(0.25)
    xdotool("mousedown", "1")
    time.sleep(0.25)
    for step in range(1, 15):
        xdotool("mousemove", "--window", window, "180", str(8 + step * 30))
        time.sleep(0.05)
    time.sleep(0.3)
    xdotool("mousemove", "200", "700")
    time.sleep(0.3)
    xdotool("mouseup", "1")
    time.sleep(2.0)

    windows = niatemu_windows()
    print("windows after drag-out:", windows)
    shot(shots / "after-dragout.png")

    # expect: original window alive with 2 tabs, new window exists
    pids = sorted(set(pid for _, pid in windows))
    if len(pids) < 2:
        raise AssertionError(f"expected 2 window processes after drag-out detach, got {windows}")
    if process.poll() is not None:
        raise AssertionError("original window process died after multi-tab drag-out")
    if two_tab_fds and fd_dir.stat().st_size > two_tab_fds:
        raise AssertionError("source window retained descriptors after tab handoff")

    # the detached window grabs focus when it appears; keystrokes are only
    # processed by the focused window, so the original must be raised first
    subprocess.run(["wmctrl", "-i", "-a", hex(int(window))], check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", window], check=False)
    time.sleep(0.5)
    # original window should still cycle its two remaining tabs. titles
    # update a frame after the switch keypress, so read back with a settle
    # delay instead of racing the presentation
    def settled_title():
        time.sleep(0.8)
        return title(window)
    key(window, "ctrl+shift+1")
    t1 = settled_title()
    key(window, "ctrl+shift+2")
    t2 = settled_title()
    print("original window positions:", t1, t2)
    if t1 != "w1-first" or t2 != "w1-last":
        raise AssertionError(f"original window tabs wrong after detach: {t1!r} {t2!r}")

    # new window should carry the middle tab title
    other = [(w, p) for w, p in windows if p != process.pid]
    if not other:
        raise AssertionError("no detached window found")
    new_window = other[0][0]
    deadline = time.time() + 4.0
    new_title = ""
    while time.time() < deadline:
        new_title = title(new_window)
        if new_title == "w1-middle":
            break
        time.sleep(0.1)
    if new_title != "w1-middle":
        raise AssertionError(f"detached window title wrong: {new_title!r}")
    subprocess.run(["wmctrl", "-i", "-a", hex(int(new_window))], check=False)
    time.sleep(0.6)
    shot(shots / "detached-window.png")
    print("drag-out multi-tab detach passed")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
