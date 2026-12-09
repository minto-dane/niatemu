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

## Known cost centers

- Scrollback insertion necessarily preserves rows; row ownership may be optimized later.
- Rendering currently redraws every cell when dirty. Damage tracking is intentionally not yet implemented.
- The UI polls the PTY on a short timeout. This is simple and correct for the vertical slice, but a wakeup-driven design should replace it after measurement.

## 2026-12-09 grapheme-core baseline

After adding bounded reference-counted grapheme storage and utf8proc segmentation, five consecutive `./build/bench-core` runs on the same VM produced a noisy range of about 17.5–28.7 MiB/s. A later 100,000-iteration run wrote 7,300,000 bytes in about 0.24 seconds (about 29 MiB/s) with 99% CPU and maximum RSS 4992 KiB. The large spread is currently machine noise; no stronger performance claim is made. This regression versus the pre-grapheme 44–46 MiB/s baseline is a known optimization target, not accepted as final.

GUI memory after loading color emoji shaping remained low in the same manually measured window: RSS about 16.7 MiB, PSS about 10.5 MiB.
