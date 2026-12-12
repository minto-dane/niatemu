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
with tempfile.TemporaryDirectory(prefix="niatemu-historytest-") as directory:
    root = Path(directory)
    history = root / "scrollback-history.txt"
    config = root / "config.ini"
    config.write_text(f"history_file={history}\nscrollback_lines=1000\n")
    script = root / "produce-history.sh"
    script.write_text(
        "#!/bin/sh\n"
        "i=0\n"
        "while [ $i -lt 80 ]; do echo historyline$i; i=$((i + 1)); done\n"
        "sleep 5\n"
    )
    script.chmod(0o700)
    environment = os.environ.copy()
    environment["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen(
        [str(application), str(script)], env=environment,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.time() + 4.0
        data = b""
        while time.time() < deadline:
            if history.exists():
                data = history.read_bytes()
                if b"historyline0\n" in data and b"historyline50\n" in data:
                    break
            time.sleep(0.05)
        if b"historyline0\n" not in data or b"historyline50\n" not in data:
            raise AssertionError(f"persistent scrollback history missing expected lines: {data[:200]!r}")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("persistent scrollback history passed")
