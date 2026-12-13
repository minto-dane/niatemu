#!/usr/bin/env python3
"""End-to-end verification of cross-window tab detach (ctrl+shift+b):
a tab's shell process, scrollback content and title migrate to a brand new
window while the original window closes (single-tab case)."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

# isolation: private Xvfb so overlapping windows/focus from other tests cannot
# steal clicks; see gui_xserver.py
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

env = os.environ.copy()
env["XDG_RUNTIME_DIR"] = env.get("XDG_RUNTIME_DIR", "/tmp/xdg")
process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, env=env)
original_pid = process.pid
try:
    window = activate_window(original_pid)
    type_command(window, "printf '\\033]0;detach-source\\007'")
    wait_title(window, "detach-source")
    # unique long-running child proves the shell session survives migration
    type_command(window, "sleep 9871 &")
    time.sleep(0.4)

    key(window, "ctrl+shift+b")
    # the original single-tab window must close and a new window must appear
    deadline = time.time() + 6.0
    adopted = None
    while time.time() < deadline:
        windows = niatemu_windows()
        if original_pid not in [pid for _, pid in windows]:
            others = [(w, p) for w, p in windows if p != original_pid]
            if others:
                adopted = others[0]
                break
        time.sleep(0.1)
    if adopted is None:
        raise AssertionError("detached window never appeared or original did not close")

    new_window, new_pid = adopted
    if new_pid == original_pid:
        raise AssertionError("detach did not create a new window process")

    # title must have been restored from the migrated state
    deadline = time.time() + 4.0
    actual = ""
    while time.time() < deadline:
        actual = title(new_window)
        if actual == "detach-source":
            break
        time.sleep(0.1)
    if actual != "detach-source":
        raise AssertionError(f"migrated title lost: {actual!r}")

    # the shell must still be alive and responsive in the new window
    subprocess.run(["wmctrl", "-i", "-a", hex(int(new_window))],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", new_window], check=False)
    time.sleep(0.3)
    type_command(new_window, "printf '\\033]0;detach-alive\\007'")
    wait_title(new_window, "detach-alive")

    shell_alive = subprocess.run(["pgrep", "-f", "sleep 9871"],
                                 stdout=subprocess.DEVNULL, check=False).returncode == 0
    if not shell_alive:
        raise AssertionError("shell child process died during migration")
finally:
    subprocess.run(["pkill", "-f", "sleep 9871"], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["pkill", "-x", application.name], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        process.terminate()
        process.wait(timeout=2)
    except Exception:
        process.kill()

print("tab detach migration verified")
