# Architecture

Aegis Term is a C17 terminal emulator built as a small verified core behind replaceable platform adapters.

## Layers

1. `src/core`: pure terminal semantics. No SDL, fontconfig, PTY, heap-owned external resources, or platform includes.
2. `src/render`: converts immutable core snapshots into pixman images and glyph-cache operations.
3. `src/platform`: SDL3 windows/events and POSIX PTY integration. This is the only layer that may depend on platform APIs.

The UI is intentionally replaceable. Core code never exposes SDL types, pixman types, file descriptors, or UI concepts.

## Ownership

- The terminal state machine owns the screen grid and scrollback.
- A future terminal thread will be the only writer of grid state.
- The UI receives immutable render batches or read-only snapshots. It never mutates terminal state.
- Input is encoded as commands sent back to the terminal owner.

## Memory policy

- Storage is bounded by explicit configuration: maximum columns, rows, scrollback lines, parser parameters, and response bytes.
- Allocation is concentrated at initialization and resize boundaries.
- The parser is not allowed to allocate per input byte.
- No recursive descent and no variable-length arrays.

## Verification boundary

Frama-C/CBMC and semantic tests target `src/core`. SDL/font/OS adapters are tested with runtime behavior, sanitizers, fuzzing at their input boundaries, and platform CI. A verification pass never claims more than the checked scope.
