#!/usr/bin/env python3
import base64
import os
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

# test isolation: each test instance gets its own config/state directory so
# session-restore state cannot leak between tests and multiply windows
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-")
os.environ["XDG_STATE_HOME"] = tempfile.mkdtemp(prefix="niatemu-test-state-")


application = Path(sys.argv[1]).resolve()

def make_png_bytes(w=60, h=40, rgb=(220, 40, 40)):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    raw = (b'\x00' + bytes(rgb) * w) * h
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

def activate_window(owner_pid):
    deadline = time.time() + 3.0
    while time.time() < deadline:
        found = subprocess.run(["xdotool", "search", "--class", "niatemu"], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True, check=False).stdout.split()
        for candidate in found:
            owner = subprocess.run(["xprop", "-id", candidate, "_NET_WM_PID"], stdout=subprocess.PIPE,
                                   stderr=subprocess.DEVNULL, text=True, check=False).stdout
            if str(owner_pid) in owner:
                subprocess.run(["xdotool", "windowactivate", "--sync", candidate], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, check=False)
                return candidate
        time.sleep(0.05)
    raise RuntimeError("window did not appear")

def write_command(window, text):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "8", text], check=True)
    subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)

with tempfile.TemporaryDirectory(prefix="niatemu-img-") as directory:
    os.environ["TEST_TMPDIR"] = directory
    import random
    random.seed(7)
    w, h = 800, 600
    def chunk2(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = b''
    for y in range(h):
        row = b'\x00'
        for x in range(w):
            row += bytes([200 + random.randrange(55), random.randrange(40), random.randrange(40)])
        raw += row
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    png = b'\x89PNG\r\n\x1a\n' + chunk2(b'IHDR', ihdr) + chunk2(b'IDAT', zlib.compress(raw, 1)) + chunk2(b'IEND', b'')
    b64full = base64.b64encode(png).decode()
    env = os.environ.copy()
    config = Path(directory) / "config.ini"
    config.write_text("")
    env["NIATEMU_CONFIG"] = str(config)
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=env)
    try:
        window = activate_window(process.pid)
        deadline = time.time() + 5.0
        probe = Path(directory) / "probe"
        while time.time() < deadline and not probe.exists():
            write_command(window, f"echo ready > {probe}")
            time.sleep(0.4)
        write_command(window, "clear")
        time.sleep(0.3)
        seq = b''
        CH = 4000
        parts = [b64full[i:i+CH] for i in range(0, len(b64full), CH)]
        for i, c in enumerate(parts):
            m = 1 if i < len(parts)-1 else 0
            first = 'a=T,t=d,q=2,' if i == 0 else ''
            seq += ('\x1b_G' + first + 'm=' + str(m) + ';' + c + '\x1b\\').encode()
        seqfile = Path(directory) / 'seq.bin'
        seqfile.write_bytes(seq)
        write_command(window, f"cat {seqfile}")
        time.sleep(4.0)
        capture = Path(directory) / "shot.png"
        subprocess.run(["import", "-window", window, str(capture)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ppm = subprocess.run(["convert", str(capture), "ppm:-"], stdout=subprocess.PIPE, check=True).stdout
        header_parts = ppm.split(b"\n", 3)
        width, height = [int(part) for part in header_parts[1].split()]
        data = header_parts[3]
        red_pixels = 0
        for index in range(0, min(len(data), width * height * 3), 3):
            if data[index] > 150 and data[index + 1] < 100 and data[index + 2] < 100:
                red_pixels += 1
        if red_pixels < 1500:
            raise AssertionError(f"expected red image pixels, found {red_pixels}")
        write_command(window, "printf '\\033_Ga=d,d=a;\\033\\\\'")
        time.sleep(0.8)
        subprocess.run(["import", "-window", window, str(capture)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ppm = subprocess.run(["convert", str(capture), "ppm:-"], stdout=subprocess.PIPE, check=True).stdout
        header_parts = ppm.split(b"\n", 3)
        data = header_parts[3]
        red_pixels = 0
        for index in range(0, len(data), 3):
            if data[index] > 150 and data[index + 1] < 100 and data[index + 2] < 100:
                red_pixels += 1
        if red_pixels != 0:
            raise AssertionError(f"image pixels remained after deletion: {red_pixels}")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI image protocol passed")
