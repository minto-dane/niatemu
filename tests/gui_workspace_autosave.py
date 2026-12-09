#!/usr/bin/env python3
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

application = Path(sys.argv[1]).resolve()

def activate_window():
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(["xdotool", "search", "--class", "aegis-term"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, check=False).stdout.split()
        if found:
            window = found[-1]
            subprocess.run(["wmctrl", "-i", "-a", hex(int(window))], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, check=False)
            subprocess.run(["xdotool", "windowactivate", "--sync", window], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, check=False)
            return window
        time.sleep(0.05)
    raise RuntimeError("aegis-term window did not appear")

with tempfile.TemporaryDirectory(prefix="aegis-autosave-") as directory:
    session_file = Path(directory) / "workspace.session"
    config = Path(directory) / "config.ini"
    config.write_text(f"session_file={session_file}\n")
    env = os.environ.copy()
    env["AEGIS_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window()
        subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", "echo autosave-marker"], check=True)
        subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
        time.sleep(0.2)
        subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", "exit"], check=True)
        subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
    finally:
        try:
            process.wait(timeout=3.0)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=1.0)
    data = session_file.read_text() if session_file.exists() else ""
    encoded_marker = "".join(f"{byte:02x}" for byte in b"autosave-marker")
    if "active=0" not in data or encoded_marker not in data:
        raise AssertionError(f"autosaved workspace missing state or scrollback marker: {data!r}")
print("real GUI workspace autosave passed")
