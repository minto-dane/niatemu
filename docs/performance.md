# Performance

This document describes the performance characteristics of niatemu as
currently implemented, how each number is measured, and what the numbers
do and do not mean. All measurements come from the development VM
(Ubuntu 22.04, x86_64, no GPU); treat them as engineering observations,
not latency guarantees on other hardware.

## How measurements are made

- Core throughput: `./build-release/bench-core N` writes N/20000 x 73,000
  bytes of repeated printable terminal lines through the full parser/grid
  path and reports CPU-time throughput and peak RSS (getrusage).
  A `grapheme` argument switches the payload to combining-mark and ZWJ
  emoji clusters.
- Renderer frame cost: `./build-release/bench-render` renders a grid of
  cells with pixman and reports per-frame time for three workloads:
  unchanged frame (damage cache hit), one newly written cell, and forced
  full-frame invalidation.
- End-to-end throughput: a terminal runs
  `sh -c 'cat /tmp/bench_data.txt; exit'` over a 9.7 MiB text file. PTY
  backpressure means the child cannot exit until every byte is consumed,
  so wall-clock time measures real read/parse/scroll throughput.
- GUI memory: `/proc/<pid>/status` RSS and `/proc/<pid>/smaps_rollup`
  PSS of the running application, plus the broker/helper processes.

## Current core numbers (this VM)

| metric | value | workload |
|---|---|---|
| printable throughput | median 55.6 MiB/s (range 53.7-56.8) | bench-core, 5 runs, CPU-pinned |
| grapheme throughput | median ~27-45 MiB/s | combining/ZWJ payload; hash-interned grapheme pool |
| core peak RSS | 4608-5248 KiB | same runs; scrollback included |
| unchanged frame | ~6 us | damage cache, 80x24 |
| one-cell update | ~210 us | includes glyph rasterization |
| full-frame redraw | ~2780 us (80x24); 184 ms at 1920x576 | worst case, no cache hits |

The grapheme fast paths matter: the printable path preserves grapheme
correctness but skips segmentation work for non-combining ASCII, and the
grapheme pool uses hash/free-list interning instead of linear scans.
Shaped text runs are cached by content hash, which is what makes large
grids practical: a 1920x576 redraw dropped from 1.49 s to 0.18 s when
shaping results were cached.

## Shipping configuration memory (iso + sanitizers)

The released binary trades memory for safety: the UI process carries
ASan+UBSan instrumentation (shadow memory, redzones, allocation
quarantine) and every tab runs its own Fil-C parser process with an
isolated heap. Measured on this VM with the shipping build (`build-ship`,
idle windows):

| configuration | total RSS | processes |
|---|---|---|
| 1 idle tab (shipping deb, measured) | ~78 MiB | 5 (ui, broker, parser, shell, helper) |
| 1 idle tab (earlier dev build) | ~98 MiB | 9 |

Multi-tab scaling is favourable because all tabs share the single UI
process and its sanitizer shadow: each additional tab costs only its own
Fil-C parser process plus its shell. Measured on the uninstrumented
build the per-tab delta is ~17 MiB; with instrumentation the parser's
runtime and quarantine put the real per-tab cost in the ~20-30 MiB
range, so a 5-tab session lands around ~180 MiB — still a fraction of
GPU terminal emulators, which typically cost that much per window.

The dominant cost is the sanitizer shadow memory and quarantine in the
UI process — the accepted price for turning any residual memory error
into immediate safe process death. The monolithic non-instrumented
numbers below still describe the terminal core itself and the legacy
build target; they show what the architecture costs without the
runtime-checking tax.

## Memory scaling

Grid memory grows with the actual window size instead of being pre-allocated
at the maximum geometry:

- default-size window: ~2 MiB core RSS contribution
- 16K-class grid (2048x1024 cells): 66 MiB — memory proportional to use
- maximum geometry: 2048 columns x 1024 rows, covering 16K displays

## Scrollback memory

Scrollback lines are variable-length allocations sized to each line's
significant content: trailing never-written cells are not stored at all
(they read back as blanks, matching the rewrap semantics the terminal
already used). Widening the window no longer migrates scrollback storage,
because line memory is independent of the grid stride. Measured at a
1400x900 window with 1000 lines of history: instance RSS ~26.9 MiB versus
~34.6 MiB with fixed-stride storage — and filling the scrollback after
resizing adds no measurable memory for typical line contents.

## Presentation memory

The pixman renderer draws directly into the windowing system's presentation
buffer (the X11 shared-memory segment / wayland wl_shm pool): there is no
private framebuffer copy and no SDL texture staging copy. Row counts are
clamped so the renderer surface always fits the window, keeping the direct
binding valid at every window size. Measured effect at a 1400x900 window:
instance RSS drops from ~47.5 MiB to ~29.7 MiB; at the default small window
from ~25.3 MiB to ~22.3 MiB (PSS ~11.5 MiB). The escape hatch
`NIATEMU_TEXTURE_PRESENT=1` restores the texture path.

Scrollback is bounded by configuration (default 1000 lines, ~1.6 MiB at
80 columns). Images are bounded: at most 16 placements per terminal,
4096x4096 pixels each, decoded pixels kept only while referenced, and
reassembly buffers freed after each transmission.

### glibc allocator behavior

glibc's default per-thread arenas retain freed heap as RSS indefinitely.
niatemu caps arenas (`M_ARENA_MAX=2`) and calls `malloc_trim` when the
UI has been idle for 60 seconds, which measurably returns memory: after
a font-zoom workout, RSS drops back by ~4 MiB once idle. This is a real
effect of the allocator, not of terminal logic, and is worth knowing
when interpreting RSS measurements of short-lived workloads.

## GUI memory footprint

| configuration | total tree RSS | notes |
|---|---|---|
| X11 idle, one shell | ~18-20 MiB | sandbox + font broker + shaping caches included |
| Wayland (wl_shm path) | ~23 MiB total, ~10 MiB private dirty | parity with X11 |
| GNOME Wayland with libdecor cairo decorations | ~31 MiB | distro decoration plugin cost included |
| Wayland via GL fallback (not used) | ~114 MiB | listed only to explain why wl_shm is patched in |

The wl_shm window framebuffer (local SDL patch) is what keeps Wayland at
parity with X11: no Mesa/libLLVM GL stack is ever loaded.

## End-to-end comparison with other terminals

Same machine, same 9.7 MiB output workload, peak RSS of the whole
process tree sampled every 20 ms. No GPU on this VM, so GL terminals run
on software GL, which inflates their memory somewhat.

| terminal | median time | peak tree RSS |
|---|---|---|
| **niatemu** | **0.45 s** | **30 MiB** |
| gnome-terminal (VTE) | 0.63 s | 17 MiB |
| wezterm | 0.56 s | 158 MiB |
| kitty 0.21.2 | 0.47 s | 146 MiB |
| ghostty 1.1.3 | 0.88 s | 228 MiB |
| konsole | 2.06 s | 440 MiB |
| xterm | 1.31 s | 9 MiB |

How to read this honestly:

- niatemu is in the fastest tier (statistically tied with kitty) while
  using roughly 5x less memory than feature-comparable terminals
  (images, ligatures, unicode, splits/tabs, modern key protocols).
- gnome-terminal/VTE uses less memory (17 MiB) and is only modestly
  slower, but has far fewer features: no splits, no image protocols, no
  modern keyboard protocols, weaker unicode handling. xterm is smaller
  still and correspondingly minimal.
- ghostty is designed for GPU rendering; its software-GL numbers here
  are not representative of its performance on real GPU hardware.
- Memory is the primary design goal of this project; throughput parity
  with the fast tier is a secondary achievement, not the objective.

## Robustness under adversarial input

The parser and grid must not crash, hang, or corrupt memory under any
input. Current status, all passing under ASan/UBSan:

| input | result |
|---|---|
| 8 MB random binary garbage | pass, 0.36 s |
| malformed escape sequences x50000 | pass, 0.02 s |
| 1 MB single line without newlines | pass, 0.02 s |
| 500 KB OSC title string | pass, <0.01 s |
| combining-mark flood (100 marks per base char) | pass, 0.04 s |
| 4 MB invalid UTF-8 | pass, 0.11 s |
| alternate-screen enter/exit churn x2000 | pass, 0.07 s |
| 2 MB garbage into a 4x2 terminal | pass, 0.07 s |
| DCS/sixel torture x200 | pass, 0.01 s |
| control-character soup x30000 | pass, 0.04 s |

## Known cost centers and non-goals

- Scrollback insertion preserves rows by design; copies are limited to
  the active width rather than the maximum width.
- Complex-script shaping costs more than ASCII; shaped runs are cached,
  so steady-state frames do not re-shape.
- Partial-margin scroll operations still normalize rows because column
  clipping can split wide-cell pairs; full-width scrolling does not.
- GPU rendering is a deliberate non-goal: CPU pixman rendering is what
  keeps memory an order of magnitude below GPU terminals and removes the
  entire GL driver attack surface.
- Text is rasterized with the fontconfig subpixel order: systems with
  LCD subpixel rendering enabled (rgba=rgb/bgr) get per-channel coverage
  compositing, systems without it keep the grayscale fast path. Both
  modes composite glyph masks directly into the framebuffer with no
  per-glyph allocation; output matches the generic pixman compositor
  within one rounding step per channel.
