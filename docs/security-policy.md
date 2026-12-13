# Resource access policy

Terminal output is fully attacker-controlled: a remote host reached over
ssh can emit arbitrary byte sequences. Every escape-driven feature that
touches local resources is classified in `src/platform/resource_policy.h`
and enforced at a single decision point rather than ad hoc.

## Classification matrix

| capability | direction | policy |
|---|---|---|
| clipboard write (OSC52) | local write | config-gated (default off), size-capped, invalid base64 rejected |
| clipboard read | local READ | **never implemented** — exfiltration primitive |
| desktop notification (OSC9/777) | side channel | rate-limited (4 per 10s), length-capped, brokered |
| hyperlink open (OSC8) | process exec | user confirmation prompt + strict http(s) scheme validation in broker |
| kitty image file medium (t=f) | local READ | **always denied** |
| kitty image shm medium | local READ | never implemented |
| info queries (DA1/DA2/XTVERSION/DECRQM) | disclose | allowed — normal terminal operation, no sensitive content |
| color/palette queries | disclose | allowed — theme colors only |
| working directory (OSC7) | disclose | local only — used as the starting directory for new tabs/splits spawned afterward; never executed or written anywhere |

## Invariants

1. No escape sequence may cause a local file to be opened for reading.
   User-initiated actions (drag-drop path paste) never read file contents.
2. No escape sequence may cause clipboard contents to leave the process.
3. Externally visible side effects (notifications, window flash/raise)
   are rate-limited so a hostile stream cannot flood the user.
4. Anything that executes or opens an external program goes through the
   privilege-separated broker and requires either user confirmation or
   strict input validation.

## Verification

- `tests/protocol_combination_test.c` — OSC52 caps, invalid base64, reset
  state clearing, image lifecycle
- ASan/UBSan fuzz harness (`tools/fuzz_core.c`) — 18 adversarial inputs
  including huge OSC52/notification-style payloads

## reflection-safety proof (layered)

The absence of input-reflection injection primitives (the CVE class behind
title-report and answerback attacks) is established by three independent
layers, all enforced in the test suite:

1. **static alphabet audit** (`tests/response_alphabet_audit.py`): every one
   of the 27 `terminal_queue_output` construction sites is mechanically
   verified to embed only fixed protocol constants or numeric/hex-encodings
   (`%u`, `%d`, `%02x`, `%04X`) of internal numeric state. attacker-influenced
   bytes cannot survive numeric re-encoding, so no response path can carry
   them — including response types added in the future, as long as the audit
   keeps passing.
2. **dynamic canary sweep** (`tests/security_reflection_test.py`): all
   attacker-settable string state (title, icon label, palette entries,
   clipboard) is poisoned with a unique canary, then every known report query
   (22 types: DA1-3, DSR, DECRQM, DECRQSS family, xtgettcap, OSC 4/10/11,
   window-ops reports, kitty keyboard query, checksums) is fired. the canary
   must never appear in any response; positive controls confirm the legit
   report paths actually answer, so the sweep cannot pass vacuously.
3. **semantic neutralization**: the inherently dangerous reports themselves
   (CSI 20t/21t title/icon echoback, ENQ answerback, OSC 52 clipboard read,
   OSC 50 font query) are never answered at all — matching xterm's
   `allowWindowOps`-off default and kitty's behavior.
