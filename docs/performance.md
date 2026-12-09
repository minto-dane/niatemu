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
- Grapheme segmentation reduced core throughput versus the pre-grapheme baseline and remains the main optimization target.

## 2026-12-09 grapheme-core baseline

After adding bounded reference-counted grapheme storage and utf8proc segmentation, five consecutive `./build/bench-core` runs on the same VM produced a noisy range of about 17.5–28.7 MiB/s. A later 100,000-iteration run wrote 7,300,000 bytes in about 0.24 seconds (about 29 MiB/s) with 99% CPU and maximum RSS 4992 KiB. The large spread is currently machine noise; no stronger performance claim is made. This regression versus the pre-grapheme 44–46 MiB/s baseline is a known optimization target, not accepted as final.

GUI memory after loading color emoji shaping remained low in the same manually measured window: RSS about 16.7 MiB, PSS about 10.5 MiB. With the pre-sandbox URL broker enabled, the main GUI measured about 15.8 MiB RSS and the mostly copy-on-write broker child about 0.7 MiB RSS on this VM.

## 2026-12-09 presentation-path memory observation

With `SDL_FRAMEBUFFER_ACCELERATION=0`, the X11 pixman framebuffer path remained at about 15.8 MiB RSS and two threads even when linked against an SDL build that contains OpenGL support. The Wayland fallback cannot use an SDL software window framebuffer because SDL's Wayland backend does not implement one; on this VM it initializes the accelerated renderer and, under headless Weston/software GL, reached about 109 MiB RSS with driver helper threads. This is a platform dependency cost rather than terminal-core allocation, but it is a significant unresolved memory regression for Wayland.
