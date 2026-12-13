# Parser Isolation: Threat Model and Architecture

Status: design (v0.1.31+), implementation in progress.

## Purpose

Move all parsing of adversary-controlled bytes into a memory-safe process
compiled with Fil-C, so that memory corruption in the terminal's largest
attack surface is impossible by construction — not mitigated, eliminated.

## Threat model

### Assets

1. Shell session integrity — commands run as the user must be the user's own
2. Data confidentiality — anything visible in or reachable from the terminal
3. Host integrity — the terminal is a shell multiplexer; compromising it is
   compromising the user's session

### Adversary capabilities

- Full control over bytes arriving at the PTY master: output of compromised
  remote servers, malicious files displayed with cat, exploit payloads in
  command output
- No control over keystrokes, local configuration, or the binary itself

### What the adversary cannot do after this architecture

- Corrupt memory in the parser process: Fil-C capabilities make every
  out-of-bounds access, use-after-free and type confusion a panic, with no
  unsafe escape hatch. Verified experimentally: mixed linking with unsafe
  objects fails by symbol mangling (pizlonation), and `zunsafe_call` is not
  used by the parser
- Reach the UI process with memory-corruption primitives: the UI receives
  only typed shared-memory state, never raw byte streams

### What remains possible (honest residual risk)

- Semantic attacks: correctly-parsed malicious escape sequences (OSC 52
  clipboard write, title exfiltration). These are logic-level, not memory —
  handled by confirmation prompts and existing UI policy, unaffected here
- UI-process memory bugs: renderer, SDL, font stack remain unsafe code.
  Mitigations: CFI, SafeStack, scudo, seccomp. The input they process is
  parser-validated typed state, not adversary-controlled bytes — the
  exploitability difference is fundamental, but not zero
- Font files are parsed by freetype/harfbuzz in the UI process. Fonts are
  system-provided (local trust anchor), not adversary-controlled in this
  model
- Kernel, X server, GPU drivers: out of scope for userspace memory safety

## Architecture

```
 shell/pty ──> [parser process: Fil-C, memory-safe]
                   termcore state machine, sixel, osc8, all protocol parsing
                   │
                   │ shared memory (memfd): screen state, seqlock-framed
                   │ control channel (socketpair): resize, input, queries
                   v
 [ui process: current binary, CFI+SafeStack+scudo+seccomp]
                   rendering, input, window management
 input path: ui ──> control channel ──> parser ──> pty
```

### Key design decisions

- State replication, not RPC: the parser publishes the visible screen into
  a seqlock-framed shared memory region. The UI reads it lock-free during
  rendering — no round trips in the per-frame hot path
- Cells in shared memory are self-contained: no pointers. Grapheme cluster
  strings and hyperlink targets are serialized into a string-table region
  of the same segment; cells carry offsets
- Scrollback is exposed through the same region as an extending ring; the
  UI maps it read-only
- The parser process additionally seccomp-confines itself (it needs only
  read/write/IPC syscalls — no exec, no filesystem)
- Failure policy: if the parser panics (a memory-safety violation Fil-C
  turned into a crash), the tab dies visibly. A crash is a safe failure;
  silent corruption is not

### Measured costs (v0.687, this machine)

- Parse throughput: 43.8 → 5.0 MiB/s core benchmark. Interactive workloads
  are unaffected (pty bandwidth is far lower); bulk output (cat of large
  files) may become parser-limited
- Memory: +19MB per parser process (concurrent GC runtime) — accepted per
  user policy: security over efficiency
