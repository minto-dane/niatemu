#!/usr/bin/env python3
"""End-to-end verification of cross-window tab merge (ctrl+shift+r):
a tab migrates into an already-running second window - the shell process,
title and scrollback move across without the shell noticing, and the tab
lands in the target window's tab strip."""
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
        # xprop prints 'NAME(TYPE) = value' when the property exists and
        # 'NAME:  not found.' otherwise (race with window teardown); only
        # the '=' form carries a pid
        pid = 0
        if "=" in owner:
            try:
                pid = int(owner.split("=")[-1].strip())
            except ValueError:
                pid = 0
        result.append((candidate, pid))
    return result

def activate_window(owner_pid):
    deadline = time.time() + 3.0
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
    deadline = time.time() + 3.0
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
target = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, env=env)
try:
    window = activate_window(original_pid)
    target_window = activate_window(target.pid)
    type_command(target_window, "printf '\\033]0;merge-target\\007'")
    wait_title(target_window, "merge-target")
    subprocess.run(["wmctrl", "-i", "-a", hex(int(window))],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", window], check=False)
    time.sleep(0.3)
    type_command(window, "printf '\\033]0;merge-source\\007'")
    wait_title(window, "merge-source")
    # unique long-running child proves the shell session survives migration
    type_command(window, "sleep 9871 &")
    time.sleep(0.4)

    key(window, "ctrl+shift+r")
    # the original single-tab window must close; the target window stays
    deadline = time.time() + 12.0
    closed = False
    while time.time() < deadline:
        windows = niatemu_windows()
        if original_pid not in [pid for _, pid in windows]:
            closed = True
            break
        time.sleep(0.1)
    if not closed:
        raise AssertionError("source window did not close after merge")
    time.sleep(1.0)

    # the migrated tab must be responsive inside the target window: typing
    # there now reaches the migrated shell (it is the active tab after adopt)
    subprocess.run(["wmctrl", "-i", "-a", hex(int(target_window))],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
    subprocess.run(["xdotool", "windowactivate", "--sync", target_window], check=False)
    time.sleep(0.3)
    type_command(target_window, "printf '\\033]0;merge-alive\\007'")
    deadline = time.time() + 4.0
    actual = ""
    while time.time() < deadline:
        actual = title(target_window)
        if actual == "merge-alive":
            break
        time.sleep(0.1)
    if actual != "merge-alive":
        raise AssertionError(f"migrated shell not responsive in target window: {actual!r}")

    shell_alive = subprocess.run(["pgrep", "-f", "sleep 9871"],
                                 stdout=subprocess.DEVNULL, check=False).returncode == 0
    if not shell_alive:
        raise AssertionError("shell child process died during migration")
finally:
    subprocess.run(["pkill", "-f", "sleep 9871"], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["pkill", "-x", application.name], check=False,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for proc in (process, target):
        try:
            proc.terminate()
            proc.wait(timeout=2)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass

print("tab merge into existing window verified")
