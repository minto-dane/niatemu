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
                subprocess.run(["wmctrl", "-i", "-a", hex(int(candidate))], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, check=False)
                if subprocess.run(["xdotool", "windowactivate", "--sync", candidate], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, check=False).returncode == 0:
                    return candidate
        time.sleep(0.05)
    raise RuntimeError("niatemu window did not appear")

def control(arguments, socket_name):
    subprocess.run([str(Path(__file__).parent.parent / "tools/niatemu-control")] + arguments,
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                   env={**os.environ, "NIATEMU_CONTROL_SOCKET": socket_name})

def write_command(window, text):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "8", text], check=True)
    subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)

def wait_file(path, timeout=3.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if path.exists() and path.read_text().strip():
            return path.read_text().strip()
        time.sleep(0.05)
    raise AssertionError(f"file did not appear: {path}")

def probe_until_ready(window, path):
    deadline = time.time() + 5.0
    while time.time() < deadline and not path.exists():
        write_command(window, f"echo ready > {path}")
        time.sleep(0.4)
    if not path.exists():
        raise AssertionError("shell did not become ready")

def wait_socket(socket_name):
    base = Path(os.environ.get("XDG_RUNTIME_DIR", f"/tmp/niatemu-{os.getuid()}"))
    if not str(base).startswith("/tmp/niatemu-"):
        base = base / "niatemu"
    control_path = base / socket_name
    deadline = time.time() + 2.0
    while time.time() < deadline and not control_path.exists():
        time.sleep(0.05)

with tempfile.TemporaryDirectory(prefix="niatemu-splitws-") as directory:
    root = Path(directory)
    session_file = root / "workspace.session"
    socket_name = f"splitws-{os.getpid()}.sock"
    env = os.environ.copy()
    config = root / "config.ini"
    config.write_text(f"session_file={session_file}\nremote_control=enabled\n")
    env["NIATEMU_CONFIG"] = str(config)
    env["NIATEMU_CONTROL_SOCKET"] = socket_name

    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        wait_socket(socket_name)
        probe_until_ready(window, root / "probe")
        control(["split-right"], socket_name)
        time.sleep(0.5)
        probe_until_ready(window, root / "probe2")
        write_command(window, "echo split-marker-right")
        time.sleep(0.6)
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+s"], check=True)
        time.sleep(0.6)
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
    data = session_file.read_text() if session_file.exists() else ""
    encoded_marker = "".join(f"{byte:02x}" for byte in b"split-marker-right")
    if "node=" not in data or encoded_marker not in data:
        raise AssertionError(f"autosaved workspace missing split layout or pane scrollback: {data!r}")

    for artifact in root.glob("probe*"):
        artifact.unlink()
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        wait_socket(socket_name)
        probe_until_ready(window, root / "probe3")
        write_command(window, f"stty size > {root/'restored'}")
        rows, columns = [int(part) for part in wait_file(root / "restored").split()]
        if columns >= 80:
            raise AssertionError(f"restored pane is not split: {rows}x{columns}")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI split workspace restore passed")
