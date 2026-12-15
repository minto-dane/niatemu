#!/usr/bin/env python3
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


application = Path(sys.argv[1]).resolve()

def activate_window(owner_pid):
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, check=False).stdout.split()
        for candidate in found:
            owner = subprocess.run(["xprop", "-id", candidate, "_NET_WM_PID"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False).stdout
            if str(owner_pid) in owner:
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("window did not appear")

def window_count():
    return len(subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, text=True, check=False).stdout.split())

with tempfile.TemporaryDirectory(prefix="niatemu-multiwin-") as directory:
    env = os.environ.copy()
    config = Path(directory) / "config.ini"
    config.write_text("")
    env["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        time.sleep(0.5)
        initial = window_count()
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+m"], check=True)
        deadline = time.time() + 4.0
        while time.time() < deadline and window_count() < initial + 1:
            time.sleep(0.1)
        if window_count() < initial + 1:
            raise AssertionError("ctrl+shift+m did not spawn a second window")
        probe = Path(directory) / "probe-second"
        windows = subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                                 text=True, check=True).stdout.split()
        typed = False
        for candidate in windows:
            if candidate == window:
                continue
            subprocess.run(["xdotool", "windowactivate", "--sync", candidate], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, check=False)
            time.sleep(0.3)
            deadline = time.time() + 4.0
            while time.time() < deadline and not probe.exists():
                subprocess.run(["xdotool", "type", "--window", candidate, "--delay", "8",
                                f"echo second > {probe}"], check=False)
                subprocess.run(["xdotool", "key", "--window", candidate, "Return"], check=False)
                time.sleep(0.4)
            if probe.exists():
                typed = True
                # Closing destroys this XID on key-down; sending the chord
                # to the focused private display avoids racing teardown
                # with the key-up release (BadWindow in xdotool).
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
                subprocess.run(["xdotool", "key", "ctrl+shift+w"], check=True)
                break
        if not typed:
            raise AssertionError("second window shell did not accept input")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI multiple windows passed")
