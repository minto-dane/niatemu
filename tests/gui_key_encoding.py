#!/usr/bin/env python3
"""Real-GUI key encoding verification.

This intentionally tests the actual SDL application rather than the pure encoder:
synthetic key delivery and PTY raw mode are part of the observable behavior.
"""

import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

CASES = [
    # name, setup bytes, xdotool key chord, expected exact input
    (
        "keypad extended keysym",
        b"\x1b[>3;4m",
        "KP_1",
        b"\x1b[27;1;58033~",
    ),
    (
        "special extended keysym with shift",
        b"\x1b[>7;4m",
        "shift+Escape",
        b"\x1b[27;2;57883~",
    ),
]


def wait_file(path: Path, minimum: int, deadline: float) -> bytes:
    while time.time() < deadline:
        if path.exists():
            data = path.read_bytes()
            if len(data) >= minimum:
                return data
        time.sleep(0.025)
    return path.read_bytes() if path.exists() else b""


def activate_window() -> str:
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(
            ["xdotool", "search", "--class", "aegis-term"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            check=False,
        ).stdout.split()
        if found:
            window = found[-1]
            subprocess.run(["xdotool", "windowactivate", "--sync", window],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            return window
        time.sleep(0.05)
    raise RuntimeError("aegis-term window did not appear")


def run_case(application: Path, name: str, setup: bytes, chord: str, expected: bytes) -> None:
    with tempfile.TemporaryDirectory(prefix="aegis-keytest-") as directory:
        root = Path(directory)
        output = root / "input-bytes"
        script = root / "read-input.sh"
        escaped = "".join(f"\\{byte:03o}" for byte in setup)
        script.write_text(
            "#!/bin/sh\n"
            "stty raw -echo\n"
            f"printf '{escaped}'\n"
            f"dd of={output} bs=1 count=64 2>/dev/null\n"
        )
        script.chmod(0o700)
        process = subprocess.Popen(
            [str(application), str(script)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            window = activate_window()
            subprocess.run(["xdotool", "key", "--window", window, chord],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            data = wait_file(output, len(expected), time.time() + 3.0)
            if data[:len(expected)] != expected:
                raise AssertionError(
                    f"{name}: expected {expected.hex()}, got {data.hex() or 'no input'}"
                )
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)


def run_osc52_case(application: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="aegis-osc52test-") as directory:
        root = Path(directory)
        config = root / "config.ini"
        config.write_text("osc52=enabled\n")
        script = root / "write-clipboard.sh"
        script.write_text(
            "#!/bin/sh\n"
            "printf '\\033]52;c;aGVsbG8=\\007'\n"
            "sleep 5\n"
        )
        script.chmod(0o700)
        environment = os.environ.copy()
        environment["AEGIS_CONFIG"] = str(config)
        process = subprocess.Popen(
            [str(application), str(script)],
            env=environment,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            deadline = time.time() + 4.0
            clipboard = b""
            while time.time() < deadline:
                result = subprocess.run(
                    ["xsel", "--clipboard", "--output"],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.DEVNULL,
                    check=False,
                )
                clipboard = result.stdout
                if clipboard == b"hello":
                    break
                time.sleep(0.1)
            if clipboard != b"hello":
                raise AssertionError(f"OSC 52 clipboard write: expected b'hello', got {clipboard!r}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: gui_key_encoding.py /path/to/aegis-term", file=sys.stderr)
        return 2
    if not os.environ.get("DISPLAY"):
        print("SKIP: no X11 display for xdotool synthetic input")
        return 77
    application = Path(sys.argv[1]).resolve()
    if not application.exists():
        print(f"missing application: {application}", file=sys.stderr)
        return 2
    failures = []
    for case in CASES:
        try:
            run_case(application, *case)
        except Exception as error:  # report all independent cases
            failures.append(str(error))
    if shutil.which("xsel") is None:
        failures.append("OSC 52 clipboard write: xsel is unavailable")
    else:
        try:
            run_osc52_case(application)
        except Exception as error:
            failures.append(str(error))
    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    print(f"GUI key encoding behavior passed ({len(CASES)} key cases plus OSC 52)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
