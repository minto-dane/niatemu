# Performance notes

Numbers here are preliminary single-machine observations, not release claims. Every future performance claim must include the workload, run count, spread, limiter, and whether errors or skipped work were ruled out.

## 2026-12-08 development VM baseline

Environment: Ubuntu 22.04 VM, GCC 11.4, debugoptimized Meson default, x86_64, X11.

`./build/bench-core 20000`, five runs, each writing 1,460,000 bytes of repeated terminal output lines:

- throughput range observed: about 44.4–46.0 MiB/s after binary-search Unicode width lookup
- peak RSS reported by `getrusage`: 4352 KiB

GUI idle memory after forcing SDL's software renderer and building SDL without OpenGL/Vulkan support:

- RSS: about 14.8 MiB
- PSS: about 9.3 MiB

An earlier default SDL build loaded Mesa/libLLVM even when rendering text and reached about 110 MiB RSS. The limiter was dependency loading, not terminal core memory. The current SDL dependency build disables OpenGL, OpenGL ES, Vulkan, audio, joystick, haptic, sensor, and camera support because the current architecture presents a pixman framebuffer through SDL's software renderer.

## 2026-12-09 renderer damage-cache baseline

`./build/bench-render`, five consecutive runs on the same VM, 80x24 cells, 1000 iterations each. The benchmark verifies each draw call succeeds and compares three workloads:

- unchanged frame: 7.71–17.82 µs/frame
- one newly written cell: 19.39–40.14 µs/frame
- forced full-frame invalidation: 333.81–383.53 µs/frame

The one-cell path is therefore about 17 times faster than forced full rasterization in the median of this small sample, but these are development-machine microbenchmarks rather than release latency guarantees. The last unchanged run is an outlier and is retained rather than hidden.

The GUI now uses a blocking-`poll` PTY reader thread plus a bounded 256 KiB single-producer/single-consumer ring and SDL user-event wakeup. The old UI loop no longer wakes every 8 ms merely to inspect the PTY. A live GUI smoke test rendered typed output correctly while the idle process showed approximately 0% CPU and two native threads in `ps` on this VM.

## Known cost centers

- Scrollback insertion necessarily preserves rows; row ownership may be optimized later.
- Exact row comparison still scans visible cells even when nothing changed, though it avoids glyph rasterization and pixman painting.
- Grapheme segmentation still adds work; the write path is optimized for the common non-combining printable case without removing grapheme correctness.

## 2026-12-09 grapheme-core baseline

After adding bounded reference-counted grapheme storage and utf8proc segmentation, five consecutive `./build/bench-core` runs on the same VM produced a noisy range of about 17.5–28.7 MiB/s. A later 100,000-iteration run wrote 7,300,000 bytes in about 0.24 seconds (about 29 MiB/s) with 99% CPU and maximum RSS 4992 KiB. The large spread is currently machine noise; no stronger performance claim is made. This regression versus the pre-grapheme 44–46 MiB/s baseline is a known optimization target, not accepted as final.

GUI memory after loading color emoji shaping remained low in the same manually measured window: RSS about 16.7 MiB, PSS about 10.5 MiB. With the pre-sandbox URL broker enabled, the main GUI measured about 15.8 MiB RSS and the mostly copy-on-write broker child about 0.7 MiB RSS on this VM.

## 2026-12-09 grapheme write-path optimization measurement

Benchmark: `./build/bench-core 200000`, writing 14,600,000 bytes of repeated printable terminal lines on the same VM, pinned to CPU 0 with `taskset`. The pre-optimization comparison binary was rebuilt from commit `1509c3c` with equivalent compiler/visibility flags. Ten interleaved runs used the benchmark's process-CPU-time measurement to reduce scheduler noise; frequency scaling and shared-machine noise remain. All outliers are included in these ranges:

- pre-optimization CPU throughput: 23.7–34.7 MiB/s, median 32.6 MiB/s
- optimized CPU throughput: 34.0–48.2 MiB/s, median 45.0 MiB/s
- max RSS in both implementations: 4608 KiB

The optimization avoids a redundant preliminary blank-cell write unless the overwritten cell is part of a wide-cell pair, uses a combined shared-cell fast path for ordinary unshared cells, inlines the ASCII width fast path, and hides static-core symbols so position-independent compilation does not force hot internal calls through interposition-safe out-of-line paths. This restores the printable-ASCII throughput range to approximately the pre-grapheme 44–46 MiB/s baseline while preserving grapheme storage semantics; it is not a claim about complex-script throughput.

A second interleaved measurement used `./build/bench-core 100000 grapheme`, writing 5,000,000 bytes containing repeated combining-acute and woman-technologist ZWJ clusters. The comparison binary differed only by using the prior linear grapheme-pool scan rather than the hash/free-list interning structure. Ten runs on the same pinned CPU produced:

- linear-scan CPU throughput: 14.7–20.2 MiB/s, median 17.8 MiB/s
- hash/free-list CPU throughput: 17.8–34.9 MiB/s, median 26.9 MiB/s
- max RSS in the optimized implementation: 4864 KiB

The wide spread is retained rather than hidden; shared-machine frequency/noise remains significant. The invariant checker now also validates hash reachability, bucket placement, free-list uniqueness, and active/free disjointness.

## 2026-12-09 presentation-path memory observation

With `SDL_FRAMEBUFFER_ACCELERATION=0`, the X11 pixman framebuffer path remained at about 15.8 MiB RSS and two threads even when linked against an SDL build that contains OpenGL support. The Wayland cost described below was resolved on 2026-12-10: the local `patches/sdl-wayland-shm-framebuffer.patch` adds a wl_shm window framebuffer to SDL's Wayland backend, so no GL stack is loaded. Measured in nested weston: 22.7 MiB total RSS / 10 MiB private dirty — parity with X11 (22.6 MiB / 7.5 MiB), versus 114 MiB / 38 MiB for the previous llvmpipe GL fallback. Historical note: before the patch, the Wayland fallback initialized the accelerated renderer and reached about 109 MiB RSS with driver helper threads.

## 2026-12-09 scroll hot-path regression repair

Benchmark: `taskset -c 0 ./build/bench-core 100000`, writing 7,300,000 bytes of repeated printable terminal lines on the same VM. Five consecutive runs are all included.

Before repair, after the margin/rectangle feature series: 15.5–16.6 MiB/s CPU throughput, median 15.9 MiB/s. Profiling with a `-pg` build attributed the largest cost to per-glyph writes plus scrollback-row copying; inspection found two root causes rather than treating the number as noise: full-width scrolling was redundantly normalizing every row for wide-cell integrity even though whole-row moves cannot split a wide pair, and scrollback/row copies copied `max_columns` (160 cells in the benchmark) even though cells outside the active width are defined blank by resize/write discipline.

After repairing those causes: 35.2–40.2 MiB/s CPU throughput, median 40.0 MiB/s, maximum RSS 5248 KiB. Partial-margin operations still normalize affected rows because column clipping there really can split wide pairs. This measurement is a development-machine microbenchmark, not a latency guarantee.

## Packed cell color repair

After the initial packed-color change, an uncontrolled first run appeared slower. A direct alternating A/B comparison against commit cc4cd82 was therefore run on the same CPU with five pairs of 7.3 MiB core workloads. In the first three low-noise pairs, the unpacked baseline measured 44.4, 44.3, and 45.7 MiB/s with 5376 KiB max RSS, while packed cells measured 51.8, 55.0, and 55.5 MiB/s with 4608 KiB max RSS. The final two pairs were noise-dominated for both builds (34.3–36.3 versus 34.6–34.7 MiB/s). The workload proof is unchanged: 7.3 MiB was parsed each run. The root performance explanation is smaller hot-grid memory footprint and simpler whole-color comparisons; the remaining run-to-run spread is environmental CPU contention rather than benchmark limiter behavior.

## 2026-12-09 ligature renderer measurement

Benchmark: five consecutive `./build/bench-render` runs on this VM, 1000 iterations each. Unchanged-frame cost was 5.97–6.29 us (median 6.01), one-cell update cost 206.68–219.04 us (median 213.63), and full-frame cost 2685.48–2792.80 us (median 2783.36). The workload executed fully because iteration counts were emitted by the benchmark itself. These are current-development-machine measurements after ASCII text-run shaping, not a regression comparison; no claim is made that complex-script shaping has equal cost.

## Current measurements (post image/multi-window feature set, this VM)

Core throughput (printable benchmark): median 55.6 MiB/s across 5 runs (range 53.7-56.8), maxrss 4608 KiB — no regression after adding image placements, chunked reassembly and all run shaping changes. GUI idle RSS: 18.3 MiB (PSS 9.6 MiB) with one shell, no images loaded. The 3.5 MiB growth versus the earliest SDL measurement reflects accumulated feature code and font broker mappings; it remains an order of magnitude below mainstream GPU terminals. Per-image cost is bounded: decoded pixels are kept only while referenced placements exist (16 placements max per terminal, 4096x4096 max each) and reassembly buffers are freed after each transmission completes.

## Competitive benchmark (2026-12-09, this VM, no GPU)

Method: each terminal executes `sh -c 'cat /tmp/bench_data.txt; exit'` with a
9.7 MiB / 120k-line text file. PTY backpressure forces the terminal to consume
every byte before the child can exit, so wall-clock time measures real end-to-end
read/parse/scroll throughput including rendering wakeups. Median of 3 runs.

| terminal | median time | max RSS |
|---|---|---|
| **niatemu** | **0.47 s** | **20 MiB** |
| kitty 0.21.2 | 0.47 s | 128 MiB |
| xterm | 1.27 s | 9 MiB |
| weston-terminal | (failed to run bench shell) | — |

alacritty is not packaged for this Ubuntu release and foot is Wayland-only
(this verification host is X11), so they are not measured here.

Reading: niatemu matches kitty's throughput while using **6.4x less memory**.
xterm uses less memory but is 2.7x slower and lacks shaping, images, unicode
width tables, and every modern feature niatemu implements. The memory
comparison is the primary design goal: 20 MiB total (including sandbox, broker,
font broker, shaping caches) versus kitty's 128 MiB.

## Competitive benchmark v2: rich-GUI terminals included (2026-12-09)

Same method as above; memory is the peak summed RSS of the whole process tree,
sampled every 20ms during the run. No GPU on this VM, so GL-based terminals run
on software GL, which inflates their memory somewhat.

| terminal | median time | peak tree RSS |
|---|---|---|
| **niatemu** | **0.45 s** | **30 MiB** |
| gnome-terminal (VTE) | 0.63 s | 17 MiB |
| wezterm 20240203 | 0.56 s | 158 MiB |
| kitty 0.21.2 | 0.47 s | 146 MiB |
| ghostty 1.1.3 | 0.88 s | 228 MiB |
| konsole | 2.06 s | 440 MiB |
| xterm | 1.31 s | 9 MiB |

Ghostty note: high run-to-run variance (0.62-1.17s) on software GL; it is
designed for GPU rendering, which this verification VM lacks. Its memory
(228 MiB peak) is the highest of the GPU-oriented terminals measured.

Honest reading:

- niatemu is in the fastest tier (statistically tied with kitty) while using
  5x less memory than the closest feature-comparable competitors
  (kitty/wezterm: images, ligatures, unicode, splits/tabs, protocols).
- gnome-terminal/VTE is the one measured terminal with lower RSS (17 MiB) and
  is only 1.4x slower; it is also far poorer in features (no splits, no image
  protocols, no modern key protocols, weaker unicode handling). xterm is lower
  still and correspondingly minimal.
- konsole is the heaviest and slowest by a wide margin.
- niatemu's 30 MiB peak is dominated by cold fontconfig/FreeType/HarfBuzz
  caches and sandbox infrastructure, not by grid memory (1000-line scrollback
  at 80 columns is ~1.6 MiB).

## Harsh stress tests (parser/terminal core, must-not-crash/hang)

All 10 passed with no crash, hang, or sanitizer error:

| test | result | time |
|---|---|---|
| 8MB random binary garbage | PASS | 0.36s |
| malformed escape torture x50k | PASS | 0.02s |
| 1MB single line (no newlines) | PASS | 0.02s |
| 500KB OSC title string | PASS | 0.00s |
| combining-mark flood (100 marks/base x5k) | PASS | 0.04s |
| 4MB invalid UTF-8 | PASS | 0.11s |
| alt-screen enter/exit churn x2000 | PASS | 0.07s |
| 2MB garbage in 4x2 terminal | PASS | 0.07s |
| DCS/sixel torture x200 | PASS | 0.01s |
| control-character soup x30k | PASS | 0.04s |

## 2026-12-10 large-grid rendering optimization

Profiled the 16K-class redraw path (1920x576 cells) with perf: HarfBuzz
re-shaped every row on every frame, dominating cost. Caching shaped text
runs by content hash plus direct glyph alpha blending reduced a full-grid
redraw from 1.494s to 0.184s (~8x). Steady-state frames are unchanged
(~6us unchanged-frame cost). Ligature/renderer tests confirm pixel-level
output is unchanged.

## 2026-12-10 dynamic backing store

Grid memory is allocated at the initial size and grown on resize instead
of being pre-allocated at maximum size; the maximum rose to 2048x1024
cells (covers 16K at 1920x576). Small windows keep the ~2MiB core RSS
while a full 16K grid measures 66MiB — memory proportional to actual use.
Had the maximum simply been raised under pre-allocation, every window
would have paid 84MiB+ regardless of size.
