# Security architecture and current limits

The terminal treats all bytes arriving from the PTY as untrusted input. The child shell is a separate user process; sandboxing the terminal UI does not restrict what the user's shell itself is allowed to do.

## Linux sandbox

On Linux the UI process installs a `no_new_privs` seccomp-bpf filter after SDL, fonts, the X11 connection, thread state, and the initial glyph cache have been initialized, before terminal output reaches the parser. In the isolated architecture (niatemu-iso) parsing happens in a separate Fil-C memory-safe process, so the UI process never parses untrusted bytes at all; the PTY hub thread in the legacy architecture may copy bytes into the bounded ring before sandbox entry, but no escape sequence is interpreted pre-sandbox. The filter intentionally has no `open`, `openat`, `openat2`, `creat`, `fork`, `vfork`, `clone`, `clone3`, `execve`, `execveat`, `socket`, `connect`, `bind`, `listen`, or `ptrace` entries. Disallowed syscalls return `EPERM` rather than killing the process, so an unexpected libc or font fallback path cannot be turned into a denial of service.

The automated `sandbox blocks new filesystem access` test enters the real production filter and proves that both filesystem opening and `execve` are denied. The live GUI was also run with `Seccomp: 2`, rendered Unicode/color emoji, accepted input, and resized while keeping the filter active.

## FreeBSD sandbox

The platform boundary calls `cap_enter()` on FreeBSD at the same point in startup. This is implemented behind `src/platform/sandbox.c`, but it has not yet been executed on a FreeBSD machine. It must not be described as verified until the FreeBSD runtime matrix exists.

## Escape-vector policy

The parser consumes but does not trust network access or shell-integration command execution. OSC 52 clipboard writes are implemented but gated behind an explicit per-use confirmation prompt (and a disabled-by-default config flag). Image protocols (kitty/sixel) are implemented with strict dimension, size and count bounds, decoded in a separate helper process.

OSC 8 hyperlinks are stored only when they are bounded `http://` or `https://` URIs without control characters or whitespace. They are not launchable terminal commands. Opening requires ctrl-click followed by an explicit `y` confirmation. Confirmed URIs are sent through a fixed-length binary pipe protocol to a small broker process that is forked before the PTY, SDL, terminal buffers, and sandbox exist. The broker therefore does not inherit terminal output buffers or later file descriptors. It independently revalidates the same strict URI shape and invokes `xdg-open` with the URI as an argv string, never through a shell. This preserves hyperlink functionality while the sandboxed UI retains no `execve` capability.

Refusing shell-integration execution and network access is the current security control, not a claim of terminal-feature completeness. Clipboard writes always require an explicit user action and never execute shell commands derived from terminal output.

## Bounded queues and backpressure

PTY input uses a fixed 256 KiB single-producer/single-consumer ring. When full, the reader stops reading and operating-system PTY backpressure applies; bytes are not dropped and unbounded memory is not allocated.

Terminal-generated responses use a fixed output queue. If the queue is full, the whole response is dropped and `TERM_EVENT_OUTPUT_OVERFLOW` is set. Responses are never truncated mid-sequence, because a partial CSI/OSC response would corrupt the input stream of the child application.

## Explicit limitations

- `ioctl`, `fcntl`, shared-memory operations, and X11 socket messages are necessarily still allowed for the running GUI. This is not a complete sandbox.
- The X server, font libraries, URL broker, and `xdg-open` remain part of the trusted computing base. The broker is intentionally small and separated, but it is not itself seccomp-confined because its purpose is controlled process launching.
- Font fallback that requires opening a font not already initialized may fail with `EPERM` after sandbox entry. Common monochrome and color-emoji paths are warmed before sandbox entry, but complete font coverage is not claimed.
- The filter has x86_64 and aarch64 definitions; runtime verification is currently on x86_64 Linux only.
- `NIATEMU_DISABLE_SANDBOX=1` is an explicit debugging escape hatch. It is not influenced by terminal output because terminal output cannot modify the process environment.
