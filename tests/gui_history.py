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
    def run_export(offset, expected):
        process = subprocess.Popen(
            [str(application), str(script)], env=environment,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        try:
            deadline = time.monotonic() + 4.0
            data = b""
            while time.monotonic() < deadline:
                if history.exists():
                    with history.open("rb") as source:
                        source.seek(offset)
                        data = source.read()
                    if all(line in data for line in expected):
                        return data
                time.sleep(0.05)
            raise AssertionError(f"persistent scrollback history missing expected lines: {data[:200]!r}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)

    first = b"historyline0\n"
    prefix = run_export(0, [first, b"historyline50\n"])
    # Sparse file with space for one row and part of the next.
    offset = 64 * 1024 * 1024 - len(first) - 2
    with history.open("r+b") as existing:
        existing.truncate(offset)
    script.write_text(script.read_text().replace("historyline$i", "historyline0"))
    environment["XDG_STATE_HOME"] = str(root / "second-state")
    if run_export(offset, [first]) != first:
        raise AssertionError("history export exceeded the file budget or split a row")
    with history.open("rb") as existing:
        if existing.read(len(prefix)) != prefix:
            raise AssertionError("history export overwrote existing data")
print("persistent scrollback history passed")
