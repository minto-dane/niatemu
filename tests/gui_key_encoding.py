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

# xdotool/wmctrl can block forever on a dead window or a focus event the
# window manager never sends (--sync especially). without a timeout the
# failure mode is a silent wedge with zero diagnostics — exactly what the
# ci artifact showed. bound every subprocess call in the test
_real_run = subprocess.run
def _bounded_run(*args, **kwargs):
    kwargs.setdefault("timeout", 20)
    return _real_run(*args, **kwargs)
subprocess.run = _bounded_run

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")


CASES = [
    (
        "kitty disambiguated ctrl+a",
        b"\x1b[>1u",
        "ctrl+a",
        b"\x1b[97;5u",
    ),
    (
        "kitty press and release event types",
        b"\x1b[>3u",
        "manual:ctrl+a",
        b"\x1b[97;5:1u\x1b[97;5:3u",
    ),
    (
        "kitty alternate shifted key",
        b"\x1b[>5u",
        "ctrl+shift+a",
        b"\x1b[97:65;6u",
    ),
    (
        "kitty disambiguated alt+a",
        b"\x1b[>1u",
        "alt+a",
        b"\x1b[97;3u",
    ),
    (
        "kitty associated shifted text",
        b"\x1b[>25u",
        "shift+a",
        b"\x1b[57441;2u\x1b[97;2;65u",
    ),
    (
        "kitty all-keys printable a",
        b"\x1b[>8u",
        "a",
        b"\x1b[97u",
    ),
    (
        "kitty disambiguated right arrow",
        b"\x1b[>1u",
        "Right",
        b"\x1b[C",
    ),
    (
        "kitty shifted right arrow",
        b"\x1b[>1u",
        "shift+Right",
        b"\x1b[1;2C",
    ),
    (
        "kitty control F5",
        b"\x1b[>1u",
        "ctrl+F5",
        b"\x1b[15;5~",
    ),
    (
        "kitty disambiguation keeps enter legacy",
        b"\x1b[>1u",
        "Return",
        b"\r",
    ),
    (
        "kitty all-keys enter",
        b"\x1b[>8u",
        "Return",
        b"\x1b[13u",
    ),
    (
        "kitty disambiguation keeps tab legacy",
        b"\x1b[>1u",
        "Tab",
        b"\t",
    ),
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
    (
        "backarrow mode 67",
        b"\x1b[?67h",
        "BackSpace",
        b"\x08",
    ),
    (
        "editing delete mode 1037",
        b"\x1b[?1037h",
        "Delete",
        b"\x7f",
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


def run_case(application: Path, name: str, setup: bytes, chord: str, expected: bytes) -> None:
    with tempfile.TemporaryDirectory(prefix="niatemu-keytest-") as directory:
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
        # the chords under test must reach the terminal: ctrl+shift+a is the
        # default tab-rename binding, so unbind it (keybind...=none shadows
        # the default and passes the key through)
        config = root / "config.ini"
        config.write_text("keybind=ctrl+shift+a=none\n")
        env = os.environ.copy()
        env["NIATEMU_CONFIG"] = str(config)
        process = subprocess.Popen(
            [str(application), str(script)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        try:
            window = activate_window(process.pid)
            if chord == "manual:ctrl+a":
                for action, keyname in [("keydown", "ctrl"), ("keydown", "a"), ("keyup", "a"), ("keyup", "ctrl")]:
                    subprocess.run(["xdotool", action, "--window", window, keyname],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
                    time.sleep(0.04)
            else:
                subprocess.run(["xdotool", "key", "--window", window, chord],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            data = wait_file(output, len(expected), time.time() + 10.0)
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
    with tempfile.TemporaryDirectory(prefix="niatemu-osc52test-") as directory:
        root = Path(directory)
        config = root / "config.ini"
        config.write_text("osc52=enabled\n")
        script = root / "write-clipboard.sh"
        script.write_text(
            "#!/bin/sh\n"
            "printf '\\033]52;c;aGVsbG8=\\007'\n"
            "sleep 30\n"
        )
        script.chmod(0o700)
        environment = os.environ.copy()
        environment["NIATEMU_CONFIG"] = str(config)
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


def scan_cyan_pixels(path: Path) -> int:
    try:
        from PIL import Image
        image = Image.open(path).convert("RGB")
        return sum(1 for red, green, blue in image.getdata()
                   if green > 80 and blue > 80 and red < 60)
    except ImportError:
        ppm = path.with_suffix(".ppm")
        converted = subprocess.run(["convert", str(path), str(ppm)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        if converted.returncode != 0:
            raise RuntimeError("neither Python PIL nor ImageMagick convert is available")
        data = ppm.read_bytes()
        if not data.startswith(b"P6"):
            raise RuntimeError("converted screenshot is not a binary PPM")
        # The screenshots produced here have a single-line P6 header: magic, size, maxval.
        parts = data.split(None, 4)
        if len(parts) != 5:
            raise RuntimeError("unsupported PPM header")
        pixels = parts[4]
        return sum(1 for index in range(0, len(pixels) - 2, 3)
                   if pixels[index + 1] > 80 and pixels[index + 2] > 80 and pixels[index] < 60)


def run_dynamic_color_case(application: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="niatemu-colortest-") as directory:
        root = Path(directory)
        script = root / "write-color.sh"
        # the second printf queries the palette back — the response arrives
        # on the tty as input and the background cat captures it. comparing
        # the reported color with the rendered color splits core-state bugs
        # from render-propagation bugs decisively
        script.write_text(
            "#!/bin/sh\n"
            "printf '\\033]4;1;rgb:00/ff/ff\\007\\033[31mRRRRRRRRRR'\n"
            "(cat > \"$1\" < /dev/tty &)\n"
            "sleep 1\n"
            "printf '\\033]4;1;?\\007'\n"
            "sleep 30\n"
        )
        script.chmod(0o700)
        response_file = root / "palette-response.txt"
        process = subprocess.Popen(
            [str(application), str(script), str(response_file)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            window = activate_window(process.pid)
            subprocess.run(["wmctrl", "-i", "-a", hex(int(window))],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            subprocess.run(["xdotool", "windowactivate", "--sync", window],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            screenshot = root / "window.png"
            # iso frame publishing crosses a process boundary — the palette
            # change lands a few frames after the shell writes it. poll with
            # a deadline rather than screenshotting exactly once
            cyan = 0
            # generous: in a fully loaded serial battery the asan-instrumented
            # iso startup plus first frame can take several seconds
            # generous beyond local need: each xwd capture itself costs
            # over a second on a loaded two-core shared runner, so an 8s
            # budget there is only a few real attempts
            deadline = time.time() + 25.0
            while time.time() < deadline:
                subprocess.run(["sh", "-c", f"xwd -id {window} -silent -out {screenshot}.xwd && convert {screenshot}.xwd {screenshot}"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True)
                cyan = scan_cyan_pixels(screenshot)
                if cyan >= 20:
                    break
                time.sleep(0.2)
            if cyan < 20:
                # preserve the last capture for the ci artifact — whether it
                # shows red glyphs, no glyphs or a black window decides
                # between a palette-propagation bug and a rendering bug
                try:
                    import shutil as _shutil
                    debug_copy = Path.cwd() / "battery-logs" / "dynamic-color-debug.png"
                    debug_copy.parent.mkdir(exist_ok=True)
                    _shutil.copy(screenshot, debug_copy)
                except Exception:
                    pass
                reported = ""
                try:
                    reported = response_file.read_bytes()[:120]
                except Exception:
                    pass
                raise AssertionError(
                    f"dynamic palette color: expected cyan glyph pixels, found {cyan}; "
                    f"core-reported palette bytes: {reported!r}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)


def window_geometry(window: str) -> tuple[int, int]:
    result = subprocess.run(["xdotool", "getwindowgeometry", window],
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                            text=True, check=True)
    for line in result.stdout.splitlines():
        if "Geometry:" in line:
            size = line.rsplit(":", 1)[1].strip()
            width, height = size.split("x", 1)
            return int(width), int(height)
    raise RuntimeError("xdotool did not report window geometry")


def run_deccolm_case(application: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="niatemu-deccolmtest-") as directory:
        root = Path(directory)
        script = root / "enter-132.sh"
        script.write_text(
            "#!/bin/sh\n"
            "sleep 1\n"
            "printf '\\033[?40h\\033[?3h'\n"
            "sleep 30\n"
        )
        script.chmod(0o700)
        process = subprocess.Popen(
            [str(application), str(script)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            window = activate_window(process.pid)
            initial = window_geometry(window)
            deadline = time.time() + 3.0
            final = initial
            while time.time() < deadline:
                final = window_geometry(window)
                if final != initial:
                    break
                time.sleep(0.05)
            if final[0] / initial[0] < 1.5 or final[1] != initial[1]:
                raise AssertionError(f"DECCOLM window resize: expected 80-to-132 width ratio, got {initial} -> {final}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)


def run_alternate_scroll_case(application: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="niatemu-altscrolltest-") as directory:
        root = Path(directory)
        output = root / "input-bytes"
        script = root / "read-input.sh"
        script.write_text(
            "#!/bin/sh\n"
            "stty raw -echo\n"
            "printf '\\033[?1049h\\033[?1007h'\n"
            f"dd of={output} bs=1 count=8 2>/dev/null\n"
        )
        script.chmod(0o700)
        process = subprocess.Popen(
            [str(application), str(script)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            window = activate_window(process.pid)
            subprocess.run(["xdotool", "mousemove", "--window", window, "100", "100", "click", "4"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            data = wait_file(output, 3, time.time() + 3.0)
            if data[:3] != b"\x1b[A":
                raise AssertionError(f"alternate scroll: expected cursor-up bytes, got {data.hex() or 'no input'}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)



def run_blink_case(application: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="niatemu-blinktest-") as directory:
        root = Path(directory)
        script = root / "write-blink.sh"
        script.write_text(
            "#!/bin/sh\n"
            "printf '\\033[5mB'\n"
            "sleep 30\n"
        )
        script.chmod(0o700)
        process = subprocess.Popen(
            [str(application), str(script)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            window = activate_window(process.pid)
            # blink period is 1s (500ms per phase); `import` capture latency is
            # variable and can be close to that, so fixed 600ms spacing can land
            # every shot in the same phase. take more shots with irregular
            # spacing and only require that the window is not static.
            screenshots = []
            for index in range(6):
                screenshot = root / f"window-{index}.png"
                subprocess.run(["sh", "-c", f"xwd -id {window} -silent -out {screenshot}.xwd && convert {screenshot}.xwd {screenshot}"],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True)
                screenshots.append(screenshot.read_bytes())
                time.sleep(0.23 if index % 2 == 0 else 0.41)
            if len(set(screenshots)) < 2:
                raise AssertionError("blink rendering: all timed screenshots were identical")
        finally:
            process.terminate()
            try:
                process.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=1.0)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: gui_key_encoding.py /path/to/niatemu", file=sys.stderr)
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
        print(f"case {case[0]}: start", flush=True)
        try:
            run_case(application, *case)
        except Exception as error:  # report all independent cases
            detail = str(error)
            captured = getattr(error, "stderr", None)
            if captured:
                detail += " stderr: " + captured.decode(errors="replace")[:200]
            failures.append(detail)
        print(f"case {case[0]}: done", flush=True)
    if shutil.which("xsel") is None:
        failures.append("OSC 52 clipboard write: xsel is unavailable")
    else:
        try:
            run_osc52_case(application)
        except Exception as error:
            failures.append(str(error))
    if shutil.which("scrot") is None:
        failures.append("dynamic palette color: scrot is unavailable")
    else:
        try:
            run_dynamic_color_case(application)
        except Exception as error:
            failures.append(str(error))
    try:
        run_deccolm_case(application)
    except Exception as error:
        failures.append(str(error))
    try:
        run_alternate_scroll_case(application)
    except Exception as error:
        failures.append(str(error))
    if shutil.which("import") is None:
        failures.append("blink rendering: ImageMagick import is unavailable")
    else:
        try:
            run_blink_case(application)
        except Exception as error:
            failures.append(str(error))
    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    print(f"GUI behavior passed ({len(CASES)} key cases plus OSC 52, dynamic color, DECCOLM, alternate scroll, and blink)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
