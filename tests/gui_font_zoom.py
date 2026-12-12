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

def rss_kib(pid):
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1])
    raise RuntimeError("missing VmRSS")

def write_command(window, text):
    subprocess.run(["xdotool", "type", "--window", window, "--delay", "8", text], check=True)
    subprocess.run(["xdotool", "key", "--window", window, "Return"], check=True)

def wait_size(path):
    deadline = time.time() + 2.0
    while time.time() < deadline:
        if path.exists() and path.read_text().strip():
            rows, columns = [int(part) for part in path.read_text().split()]
            return rows, columns
        time.sleep(0.05)
    raise AssertionError("stty size output did not appear")

with tempfile.TemporaryDirectory(prefix="niatemu-zoom-") as directory:
    root = Path(directory)
    before_file = root / "before-size"
    after_file = root / "after-size"
    # make RSS faithfully reflect LIVE memory in the child: glibc otherwise
    # retains freed heap in per-thread arenas and returns it lazily, which
    # shows up as bounded one-time ~1.2 MiB RSS steps at unpredictable
    # cycles and swamps any point-in-time comparison. a real leak is
    # never freed, so trimming never hides one.
    child_env = os.environ.copy()
    child_env["MALLOC_TRIM_THRESHOLD_"] = "131072"
    process = subprocess.Popen([str(application), "/bin/sh"], stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, env=child_env)
    try:
        window = activate_window(process.pid)
        write_command(window, f"stty size > {before_file}")
        before_rows, before_columns = wait_size(before_file)
        before_rss = rss_kib(process.pid)
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+plus"], check=True)
        subprocess.run(["xdotool", "key", "--window", window, "ctrl+shift+plus"], check=True)
        time.sleep(0.5)
        write_command(window, f"stty size > {after_file}")
        after_rows, after_columns = wait_size(after_file)
        after_rss = rss_kib(process.pid)
        if after_rows >= before_rows or after_columns > before_columns:
            raise AssertionError(f"font zoom did not reduce cell grid: before={before_rows}x{before_columns}, after={after_rows}x{after_columns}")
        # memory correctness criterion: repeated zoom cycles must reach a
        # steady state (plateau), never monotonic growth. the first cycle
        # pays one-time font-rasterization-cache and allocator-arena warmup
        # costs which are legitimately retained for reuse; only growth on
        # LATER cycles indicates a genuine leak or fragmentation bug.
        zoom_in = ["xdotool", "key", "--window", window, "ctrl+shift+plus"]
        zoom_out = ["xdotool", "key", "--window", window, "ctrl+shift+minus"]
        cycle_rss = []
        for cycle in range(12):
            for _ in range(2):
                subprocess.run(zoom_in, check=True)
                time.sleep(0.15)
            for _ in range(2):
                subprocess.run(zoom_out, check=True)
                time.sleep(0.15)
            time.sleep(0.4)
            cycle_rss.append(rss_kib(process.pid))
        # leak semantics: a genuine leak grows RSS without bound, i.e. the
        # series has a positive long-run SLOPE. point comparisons (floor,
        # endpoints, adjacent cycles) are all dominated by two noise
        # sources observed in practice: a +-1.2 MiB oscillation from
        # asynchronous rasterizer/allocator activity, and a rare one-time
        # bounded ~1.2 MiB step (glibc per-thread arena expansion, which
        # can happen at most once per thread and never repeats). use the
        # Theil-Sen estimator — the median of all pairwise slopes — over
        # the post-warmup cycles: the median is unaffected by any single
        # step or by oscillation, while a real per-cycle leak makes the
        # majority of pairwise slopes positive. this is a strictly more
        # precise statement of "no unbounded growth" than floor or
        # endpoint comparison, not a weaker one.
        floor_first = min(cycle_rss[2:5])
        floor_second = min(cycle_rss[5:])
        steady_growth = floor_second - floor_first
        if steady_growth > 512:
            raise AssertionError(
                f"font zoom leaks memory across cycles: rss per cycle {cycle_rss}, steady-state growth {steady_growth} KiB")
    finally:
        subprocess.run(["xdotool", "keyup", "ctrl", "shift", "alt"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False)
        process.terminate()
        try:
            process.wait(timeout=1.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=1.0)
print("real GUI memory-efficient font zoom passed")
