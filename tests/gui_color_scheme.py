#!/usr/bin/env python3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

application = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="niatemu-schemetest-") as directory:
    root = Path(directory)
    output = root / "scheme-response"
    script = root / "query-theme.sh"
    script.write_text(
        "#!/bin/sh\n"
        "stty raw -echo\n"
        "printf '\\033[?996n'\n"
        f"dd of={output} bs=1 count=9 2>/dev/null\n"
    )
    script.chmod(0o700)
    process = subprocess.Popen([str(application), str(script)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        deadline = time.time() + 3.0
        data = b""
        while time.time() < deadline:
            if output.exists():
                data = output.read_bytes()
                if len(data) >= 9:
                    break
            time.sleep(0.05)
        if data not in (b"\x1b[?997;1n", b"\x1b[?997;2n"):
            raise AssertionError(f"unexpected color-scheme response {data.hex()}")
    finally:
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI color scheme query passed")
