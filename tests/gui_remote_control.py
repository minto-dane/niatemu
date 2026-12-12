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
temporary = tempfile.TemporaryDirectory(prefix="niatemu-remote-test-")
config = Path(temporary.name) / "config.ini"
config.write_text("remote_control=enabled\n")
socket_name = f"test-{os.getpid()}.sock"
output = Path(temporary.name) / "sent.txt"
env = os.environ.copy()
env["NIATEMU_CONFIG"] = str(config)
env["NIATEMU_CONTROL_SOCKET"] = socket_name
process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
try:
    base = Path(os.environ.get("XDG_RUNTIME_DIR", f"/tmp/niatemu-{os.getuid()}"))
    if not str(base).startswith("/tmp/niatemu-"):
        base = base / "niatemu"
    path = base / socket_name
    deadline = time.time() + 3.0
    while time.time() < deadline and not path.exists():
        time.sleep(0.05)
    if not path.exists():
        raise AssertionError(f"remote control socket did not appear: {path}")
    if (path.stat().st_mode & 0o777) != 0o600:
        raise AssertionError(f"insecure socket mode: {oct(path.stat().st_mode & 0o777)}")
    command = f"printf remote-control-ok > {output}\n".encode().hex().encode()
    time.sleep(0.5)
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.connect(str(path))
    client.sendall(b"T" + command + b"\n")
    client.close()
    deadline = time.time() + 3.0
    while time.time() < deadline and not output.exists():
        time.sleep(0.05)
    if output.read_bytes() != b"remote-control-ok":
        raise AssertionError(f"remote input did not reach shell: {output.read_bytes()!r}")

    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.connect(str(path))
    client.sendall(b"N\n")
    client.close()
    time.sleep(0.7)
    targeted_output = Path(temporary.name) / "targeted.txt"
    targeted = f"printf targeted-tab-zero > {targeted_output}\n".encode().hex().encode()
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.connect(str(path))
    client.sendall(b"T@0:" + targeted + b"\n")
    client.close()
    deadline = time.time() + 3.0
    while time.time() < deadline and not targeted_output.exists():
        time.sleep(0.05)
    if targeted_output.read_bytes() != b"targeted-tab-zero":
        raise AssertionError(f"targeted remote input did not reach tab zero: {targeted_output.read_bytes()!r}")

    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.connect(str(path))
    client.sendall(b"Q\n")
    response = b""
    while True:
        chunk = client.recv(4096)
        if not chunk:
            break
        response += chunk
    client.close()
    lines = response.decode("ascii").splitlines()
    if "tabs 2 1" not in lines or not any(line.startswith("tab 0 ") for line in lines) or \
       not any(line.startswith("tab 1 ") for line in lines):
        raise AssertionError(f"remote query returned invalid state: {response!r}")
finally:
    process.terminate()
    try:
        process.wait(timeout=1.0)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1.0)
    temporary.cleanup()
print("real GUI remote control passed")
