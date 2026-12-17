# Performance

## v0.1.38: multilingual logs, interaction and resize

The following incremental comparisons use `fe63a4c` as the baseline.
That commit already includes the earlier gains over v0.1.37 documented
below. Results are local x86-64 GCC ASan+UBSan medians, three runs per
build in alternating order. They are not end-to-end speedup guarantees.

Compile the same `tools/bench_core.c` with `gcc -O3 -fsanitize=address,undefined`
against each core, using the options below with `detect_leaks=1`. Run
`bench-core N MODE` with one million rows for the two ASCII modes and
100,000 for the others. Wall throughput in MiB/s:

| Mode | fe63a4c | v0.1.38 |
|---|---:|---:|
| ascii (repeated) | 1862.4 | 1912.9 |
| varying (numbered ASCII) | 154.7 | 161.5 |
| japanese | 12.7 | 200.2 |
| korean | 12.7 | 157.6 |
| arabic | 10.5 | 175.8 |
| hindi | 11.8 | 159.2 |
| colored | 11.7 | 35.1 |

Small ASCII differences are within run-to-run variability. The four
numbered language samples vary a counter before a fixed UTF-8 suffix;
the colored case also varies a full-width digit after SGR sequences.
The core checks actual wrapping before copying a template. It batches
complete scalars by width and grapheme boundaries, without language
selection. Split UTF-8, combining sequences and writes over wide pairs
can fall back to the scalar parser.

On private Xvfb with Openbox, XTest sent the next key as soon as the
previous response was visible. A raw PTY reader changed a colored strip
for each key. From key injection to the matching pixels in XGetImage,
the median of three 30-key run medians fell from **16.85 to 8.36 ms**
(first key excluded). This measures sustained input, not a physical
display or an isolated first keystroke. Local edits, IME updates and
wheel input can advance one presentation to an 8.33 ms deadline. Bulk
output keeps its 16.67 ms budget. Preedit uses the bounded shaped-run
cache and candidate buffers truncate at UTF-8 boundaries.

With both screens allocated, 10,000 identical multilingual lines and
1,024 history slots, 50 cycles of 80×24 → 512×256 → 80×24 took
**1.673 → 0.434 CPU seconds**. ASan live allocations after the last
shrink were **6,541,300 → 911,884 bytes** in the core probe, not GUI
RSS. Reflow borrows source rows, transfers unchanged history storage
and builds both grids at the requested size instead of retaining peak
dimensions.

## Earlier comparison: v0.1.37 to fe63a4c

Measurements below are medians of three alternating old/new runs on Debian
13, x86-64. Both builds used GCC with ASan and UBSan, the same sanitizer
options and the corresponding vendored fcft. The isolated application used
its own Fil-C parser and the normal sandbox in each build. These are local
measurements, not release-package or cross-architecture guarantees.

```sh
export ASAN_OPTIONS=detect_stack_use_after_return=1:detect_invalid_pointer_pairs=2:strict_string_checks=1:check_initialization_order=true:abort_on_error=1:detect_leaks=0
```

Leak checking runs separately on the core and renderer tests. The confined
GUI cannot run LeakSanitizer's end-of-process thread inspection.

### Core and renderer

Run these on the same CPU for both builds. For `varying`, compile the
updated benchmark driver against each core: the old driver ignores
unrecognized workload names.

```sh
./build-ship/bench-core 100000
./build-ship/bench-core 100000 grapheme
./build-ship/bench-core 100000 varying
./build-ship/bench-render
```

`bench-core` calls `term_write` once per CRLF record on an 80×24 terminal
with 1,000 history rows. The default and `varying` records are 73 bytes;
`varying` increments a ten-digit counter on every line. `grapheme` repeats
a 50-byte record containing a combining mark and a ZWJ emoji. The timer
includes filling the screen and history. Peak RSS comes from `getrusage`.
The renderer times 1,000 draws per case, including a forced redraw of
unchanged content where cached row rasters can still be reused.

| Metric (wall clock) | v0.1.37 | Optimized | Speedup |
|---|---:|---:|---:|
| Repeated ASCII, MiB/s | 7.0 | 1,070.5 | 153× |
| Repeated combining/ZWJ, MiB/s | 6.5 | 1,099.3 | 169× |
| Numbered ASCII, MiB/s | 7.3 | 131.6 | 18× |
| Unchanged frame, µs | 29.28 | 2.66 | 11× |
| One-cell update, µs | 133.60 | 39.06 | 3.4× |
| Repeated full redraw, µs | 1,669.14 | 87.54 | 19× |

Core peak RSS fell from 217,564 to 16,412 KiB on repeated ASCII and
from 217,780 to 18,344 KiB on numbered ASCII. The 100× result applies
to the repeated-record microbenchmarks, not arbitrary terminal output.

Only byte-identical, complete records can skip grid updates. The parser
first measures how many physical rows a record occupies and processes
enough copies to replace all visible and retained rows. It checks that
scrolling can no longer affect marks, command ranges or images. Further
copies advance events and the history epoch. Split records are processed
immediately. A changing ASCII counter can reuse the unchanged parts of a
row, but still scrolls and stores each distinct line.

### Isolated GUI

Use a private Xvfb with Openbox for X11 or a private Weston with the
pixman renderer for Wayland. Start an idle shell, wait 250 ms and time
the producer using external start and completion markers:

```sh
yes 'benchmark line 0123456789 abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789' | head -n 100000
```

The numbered case uses `cat` on a pre-generated file with the `varying`
payload and LF endings. The PTY converts LF to CRLF in both cases. These
times include producer work and PTY backpressure, not presentation of the
last pixel. The stream case prints 400 numbered lines at 10 ms intervals.
CPU is the difference in summed user and system times of live processes
from `/proc` including a 500 ms settling interval. RSS sums the UI, parser,
brokers, helper and shell at the end of that interval; it can count shared
pages more than once. Idle CPU is sampled over 1.5 seconds.

| Producer, 100,000 lines | v0.1.37, ms | Optimized, ms | Speedup | CPU, s (old → new) | Tree RSS, KiB (old → new) |
|---|---:|---:|---:|---:|---:|
| Wayland, repeated | 1,290.8 | 93.5 | 13.8× | 1.50 → 0.11 | 186,412 → 150,948 |
| X11, repeated | 1,232.3 | 85.5 | 14.4× | 1.44 → 0.10 | 182,960 → 149,912 |
| Wayland, numbered | 801.5 | 248.8 | 3.2× | 0.95 → 0.30 | 178,912 → 153,268 |
| X11, numbered | 832.2 | 243.3 | 3.4× | 0.99 → 0.29 | 184,304 → 151,900 |

For context, draining the repeated output through a PTY without a terminal
emulator took 83.3 ms (median of five runs, 9,200,000 bytes). This is a
separate measurement; producer, PTY and parser work overlap. The terminal
also has to handle input split across reads and publish intermediate frames.

With the paced stream, elapsed time stayed near 4.64 s. CPU time fell from
1.13 to 0.54 s on Wayland and 1.05 to 0.46 s on X11. Idle tree RSS dropped
from 169,376 to 141,324 KiB on Wayland and 169,480 to 141,344 KiB on X11.
Median idle CPU was unchanged (0% on Wayland, 0.66% on X11).

## Memory scaling

The older footprint examples below are from an Ubuntu 22.04 development VM
without GPU acceleration. They describe individual implementation changes;
the non-isolated builds are not comparable to the instrumented process tree.

Grid memory grows with the actual window size instead of being pre-allocated
at the maximum geometry:

- default-size window: ~2 MiB core RSS contribution
- 16K-class grid (2048x1024 cells): 66 MiB — memory proportional to use
- maximum geometry: 2048 columns x 1024 rows, covering 16K displays

## Scrollback memory

Scrollback lines use variable-length storage. Identical lines in a repeated
record can share immutable cells, with independent wrap flags and logical
references. Trailing never-written cells are not stored at all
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

### Long-running sessions

- Scrollback uses a fixed line count. Each slot stores only the drawn
  prefix, reuses space across small changes in line length and releases
  it when the line becomes empty or the allocation exceeds twice the
  required width. Optional persistent history stops appending at 64 MiB
  without truncating the file.
- Decoded images belong to a session. All tabs in one UI process share
  a limit of 16 images and 128 MiB of decoded pixels. The oldest entries
  are evicted first. Deletion, scrollback eviction and closing a tab also
  release images. A chunked transfer grows on demand up to 48 MiB of
  base64 (32 MiB decoded PNG); the decoder consumes the completed payload
  once. Per-image caps are 32 MiB input, an 8192-pixel side and 32 Mi
  pixels (128 MiB RGBA).
- The UI initializes FreeType through fcft once per process and releases
  it on exit. The renderer shares a single 2 MiB row cache across zoom levels.
  A renderer retains at most 128 shaped runs with at most 32 KiB of
  raster data each. Per-font glyph and grapheme limits decrease for
  larger fonts. Up to two recent zoom levels without their framebuffers
  and one cleared isolated view (at most 512 KiB) may be reused for
  three seconds. Expiry also runs when the UI is otherwise idle.

For a soak test, vary line lengths, colors and Unicode text so that the
exact-repeat shortcut cannot hide allocation traffic. Separately cycle
tabs, resizes, images and zoom, then stop input for longer than the cache
expiry. Compare equivalent phases after warmup. Track live allocations,
file descriptors, threads and child processes as well as RSS: ASan keeps
freed allocations in quarantine, and summing RSS over the process tree
counts shared pages in multiple processes.

In a diagnostic ASan UI build, 150 batches of 40,000 numbered, variable-width
lines with SGR and occasional Japanese text produced median live allocations
of 3,452,486, 3,452,696 and 3,452,696 bytes over successive 30-second
windows (`__sanitizer_get_current_allocated_bytes`). The UI held 27 file
descriptors throughout. Median UI RSS was 60,600 KiB in the first 25 batches
and 62,240 KiB in the last 25.

In 231 cycles of opening a tab, displaying Unicode, PNG and SIXEL, zooming,
resizing on alternate cycles and closing the tab, every post-close sample
had 7 processes, 14 threads, 53 open descriptors and no zombies. Median
live UI allocations settled at 6,055,686 bytes and fell to 4,407,385 bytes
after five idle seconds with no images or zoom entries retained. ASan UI
RSS still rose from 79,660 to 131,744 KiB (first and last 21-cycle medians);
the live allocation numbers do not imply constant resident memory.

### Sanitizer quarantine

Release builds run under ASan+UBSan by policy, and ASan does not reuse
freed memory immediately: it parks it in a quarantine so use-after-free
stays detectable. The quarantine is capped at 16 MiB globally and 128 KiB
per thread (`__asan_default_options` in `src/platform/main.c`; the
launcher wrappers set the same flags and `ASAN_OPTIONS` still overrides
them). Without the cap, a TUI refreshing every 100 ms grew RSS by several
MB per second without bound. Measured tree RSS after 60 seconds of a
100 ms-refresh TUI (full ASan+UBSan including use-after-return, no swap):

| quarantine | RSS after 60 s |
|---|---:|
| 8 MiB / 64 KiB per thread | 65 MiB |
| 16 MiB / 128 KiB per thread | 77 MiB |
| 32 MiB / 256 KiB per thread | 106 MiB |

Detection settings are unchanged; only the reuse delay is bounded.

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
