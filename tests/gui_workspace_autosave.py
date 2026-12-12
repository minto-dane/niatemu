#!/usr/bin/env python3
import os
import socket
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

with tempfile.TemporaryDirectory(prefix="niatemu-autosave-") as directory:
    session_file = Path(directory) / "workspace.session"
    config = Path(directory) / "config.ini"
    socket_name = f"autosave-{os.getpid()}.sock"
    config.write_text(f"session_file={session_file}\nremote_control=enabled\n")
    env = os.environ.copy()
    env["NIATEMU_CONFIG"] = str(config)
    env["NIATEMU_CONTROL_SOCKET"] = socket_name
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        subprocess.run(["xdotool", "type", "--window", window, "--delay", "10", "echo autosave-marker"], check=True)
        subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
        time.sleep(0.2)
        base = Path(os.environ.get("XDG_RUNTIME_DIR", f"/tmp/niatemu-{os.getuid()}"))
        if not str(base).startswith("/tmp/niatemu-"):
            base = base / "niatemu"
        deadline = time.time() + 2.0
        control = base / socket_name
        while time.time() < deadline and not control.exists():
            time.sleep(0.05)
        client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        client.connect(str(control))
        client.sendall(b"T04\n")
        client.close()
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
