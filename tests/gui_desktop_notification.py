#!/usr/bin/env python3
"""Desktop notification integration: an OSC 9 notification emitted while the window is
unfocused must reach the desktop notification service through the sandbox-external broker."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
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

def activate_window(owner_pid):
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(
            ["xdotool", "search", "--class", "niatemu"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
        ).stdout.split()
        for candidate in found:
            owner = subprocess.run(
                ["xprop", "-id", candidate, "_NET_WM_PID"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
            ).stdout
            if str(owner_pid) in owner:
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

# The desktop notification service must exist for end-to-end delivery; skip cleanly without one.
probe = subprocess.run(
    ["gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications",
     "--object-path", "/org/freedesktop/Notifications",
     "--method", "org.freedesktop.Notifications.GetServerInformation"],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False, timeout=5)
if probe.returncode != 0:
    print("real GUI desktop notification skipped (no notification service)")
    sys.exit(0)

with tempfile.TemporaryDirectory(prefix="niatemu-notify-") as directory:
    root = Path(directory)
    script = root / "emit.sh"
    marker = "AESKTOP9917"
    script.write_text(f"#!/bin/sh\nsleep 1.2\nprintf '\\033]9;{marker}\\007'\nsleep 3\n")
    script.chmod(0o700)
    monitor_log = root / "monitor.log"
    monitor = subprocess.Popen(
        ["dbus-monitor", "--session", "interface='org.freedesktop.Notifications'"],
        stdout=monitor_log.open("w"), stderr=subprocess.DEVNULL)
    try:
        process = subprocess.Popen([str(application), str(script)], stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
        try:
            window = activate_window(process.pid)
            # Move focus away from the terminal so the notification goes to the desktop.
            focus_moved = False
            for name in ["System Activity", "Desktop", "Plasma"]:
                subprocess.run(["wmctrl", "-a", name],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                time.sleep(0.3)
                active = subprocess.run(["xdotool", "getactivewindow"],
                                        stdout=subprocess.PIPE, text=True, check=False).stdout.strip()
                if active and active != window:
                    focus_moved = True
                    break
            if not focus_moved:
                raise AssertionError("could not move focus away from the terminal window")
            deadline = time.time() + 5.0
            delivered = False
            while time.time() < deadline:
                if marker in monitor_log.read_text(errors="replace"):
                    delivered = True
                    break
                time.sleep(0.2)
            if not delivered:
                raise AssertionError("unfocused OSC 9 notification did not reach the desktop service")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)
    finally:
        monitor.terminate()
        try:
            monitor.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            monitor.kill()
print("real GUI desktop notification passed")
