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
| working directory (OSC7) | disclose | local only, no action taken on it |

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
