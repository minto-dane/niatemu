#!/usr/bin/env python3
import os
import subprocess
import tempfile
import sys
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
        found = subprocess.run(
            ["xdotool", "search", "--class", "niatemu"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
        ).stdout.split()
        for candidate in found:
            owner = subprocess.run(
                ["xprop", "-id", candidate, "_NET_WM_PID"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, check=False,
            ).stdout
            if str(owner_pid) not in owner:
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
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", command], check=True)
    key(window, "Return")

process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    subprocess.run(["xsel", "--primary", "--clear"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    window = activate_window(process.pid)
    type_command(window, "echo vilineA")
    type_command(window, "echo vilineB")
    key(window, "ctrl+shift+space")
    key(window, "k")
    key(window, "v")
    for _ in range(3):
        key(window, "l")
    key(window, "y")
    deadline = time.time() + 3.0
    copied = b""
    while time.time() < deadline:
        copied = subprocess.run(
            ["xsel", "--primary", "--output"], stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, check=False,
        ).stdout
        if copied:
            break
        time.sleep(0.05)
    if not copied:
        raise AssertionError("vi selection copy left primary selection empty")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
print("real GUI vi-mode selection passed")
