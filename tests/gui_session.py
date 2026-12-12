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
    deadline = time.time() + 6.0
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
    raise AssertionError(f"expected window title {expected!r}, got {actual!r}")

def launch(env):
    return subprocess.Popen(
        [str(application), "/bin/sh"], env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )

def stop(process):
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)

with tempfile.TemporaryDirectory(prefix="niatemu-sessiontest-") as directory:
    root = Path(directory)
    session_file = root / "workspace.session"
    config = root / "config.ini"
    config.write_text(f"session_file={session_file}\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)

    process = launch(env)
    try:
        window = activate_window(process.pid)
        type_command(window, "printf '\\033]0;first-tab\\007'")
        wait_title(window, "first-tab")
        type_command(window, "printf 'session-marker-123\n'")
        key(window, "ctrl+shift+t")
        time.sleep(0.4)
        type_command(window, "printf '\\033]7;file://localhost/tmp\\007'")
        type_command(window, "printf '\\033]0;second-tab\\007'")
        wait_title(window, "second-tab")
        key(window, "ctrl+shift+s")
        time.sleep(0.3)
    finally:
        stop(process)

    data = session_file.read_text() if session_file.exists() else ""
    if "tab=0\tfirst-tab" not in data or "tab=1\tsecond-tab" not in data or "pane=1.0\t/tmp" not in data or "active=1" not in data:
        raise AssertionError(f"workspace save missing expected state: {data!r}")

    process = launch(env)
    try:
        window = activate_window(process.pid)
        wait_title(window, "second-tab")
        key(window, "ctrl+shift+Left")
        wait_title(window, "first-tab")
        # drag a tall band instead of clicking exact rows: the tab strip
        # height and padding shift row positions, and the assertion only
        # needs the marker contained in the selection, not an exact range
        subprocess.run(["xdotool", "mousemove", "--window", window, "8", "32"], check=True)
        subprocess.run(["xdotool", "mousedown", "1"], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "400", "90"], check=True)
        subprocess.run(["xdotool", "mouseup", "1"], check=True)
        time.sleep(0.2)
        copied = subprocess.run(["xsel", "--primary", "--output"], stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, check=False).stdout
        if b"session-marker-123" not in copied:
            raise AssertionError(f"restored scrollback not selectable/copyable: {copied!r}")
        subprocess.run(["xdotool", "key", "--window", window, "Escape"], check=False)
        key(window, "ctrl+shift+Right")
        wait_title(window, "second-tab")
        type_command(window, "printf '\\033]0;%s\\007' \"$PWD\"")
        wait_title(window, "/tmp")
    finally:
        stop(process)
print("real GUI workspace save/restore passed")
