#!/usr/bin/env python3
"""Real-GUI verification that URL hints trigger on PLAINTEXT urls (no OSC8).

Types a bare https URL into the shell, presses ctrl+shift+o (keyboard only,
so this test works even where XTEST mouse injection is broken), and asserts
accent-colored hint badges appear in the capture. Guards the plaintext-scan
feature — before it, hints only fired on OSC8 hyperlink metadata."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")

import sys as _xsys, os as _xos
_xsys.path.insert(0, _xos.path.dirname(_xos.path.abspath(__file__)))
from gui_xserver import private_display

from PIL import Image

application = Path(sys.argv[1]).resolve()


def accent_pixels(path):
    image = Image.open(path).convert("RGB")
    data = image.tobytes()
    count = 0
    for i in range(0, len(data) - 2, 3):
        r, g, b = data[i], data[i + 1], data[i + 2]
        # dark-theme accent rgb(92,138,200) with tolerance
        if abs(r - 89) <= 12 and abs(g - 133) <= 12 and abs(b - 193) <= 16:
            count += 1
    return count


with private_display():
    with tempfile.TemporaryDirectory(prefix="niatemu-urlhint-") as directory:
        root = Path(directory)
        config_path = root / "config.ini"
        config_path.write_text("window_columns=100\nwindow_rows=40\n")
        env = os.environ.copy()
        env["NIATEMU_CONFIG"] = str(config_path)
        process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL, env=env)
        try:
            deadline = time.time() + 5.0
            window = None
            while time.time() < deadline:
                found = subprocess.run(["xdotool", "search", "--class", "niatemu"],
                                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                       text=True, check=False).stdout.split()
                if found:
                    window = found[0]
                    break
                time.sleep(0.1)
            if window is None:
                raise RuntimeError("window did not appear")
            subprocess.run(["xdotool", "windowactivate", "--sync", window],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            time.sleep(0.5)
            subprocess.run(["xdotool", "type", "--window", window, "--delay", "15",
                            "echo see https://example.com here"], check=True)
            subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)
            time.sleep(0.8)
            before = root / "before.png"
            subprocess.run(["import", "-window", window, str(before)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            baseline = accent_pixels(before)
            subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+o"], check=True)
            time.sleep(0.8)
            after = root / "after.png"
            subprocess.run(["import", "-window", window, str(after)],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            hints = accent_pixels(after)
            # one small badge easily exceeds 80 accent pixels; baseline is the
            # tab underline (~few dozen). require a clear margin over baseline.
            if hints < baseline + 60:
                raise AssertionError(f"plaintext url hint badges missing (baseline {baseline}, after {hints})")
            print(f"plaintext url hint badges present ({hints} accent pixels, baseline {baseline})")
        finally:
            process.kill()
