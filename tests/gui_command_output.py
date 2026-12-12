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

with tempfile.TemporaryDirectory(prefix="niatemu-cmdout-") as directory:
    script = Path(directory) / "command-output.sh"
    script.write_text(
        "#!/bin/sh\n"
        "printf '\\033]133;A\\007'\n"
        "printf 'demo-command\\n'\n"
        "printf '\\033]133;C\\007'\n"
        "printf 'integration-secret-456\\n'\n"
        "printf '\\033]133;D;0\\007'\n"
        "sleep 5\n"
    )
    script.chmod(0o700)
    process = subprocess.Popen([str(application), str(script)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        window = activate_window(process.pid)
        time.sleep(0.4)
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+g"], check=True)
        deadline = time.time() + 2.0
        copied = b""
        while time.time() < deadline:
            copied = subprocess.run(["xsel", "--clipboard", "--output"], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, check=False).stdout
            if b"integration-secret-456" in copied:
                break
            time.sleep(0.05)
        if b"integration-secret-456" not in copied:
            raise AssertionError(f"last command output missing from clipboard: {copied!r}")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI command output copy passed")
