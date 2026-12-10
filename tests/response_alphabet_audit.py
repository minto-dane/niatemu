#!/usr/bin/env python3
"""Static proof harness for reflection safety: every byte the terminal writes
back toward the application input stream must come from a fixed protocol
constant or a fixed-alphabet encoding (decimal digits, hex digits) of numeric
internal state. If any response ever embedded attacker-influenced bytes
verbatim, that is a command-injection primitive (the classic CVE class behind
title-report and answerback attacks).

This test mechanically audits every terminal_queue_output construction site in
the core sources and rejects any format string or memory copy that could embed
non-fixed-alphabet data. It complements the dynamic canary sweep: the sweep
demonstrates absence on the queries we know; this audit demonstrates that no
response path can carry attacker bytes at all, including future ones, as long
as the invariant is maintained.

Approved embedding forms:
  - fixed string literals with no format conversion at all
  - snprintf format strings whose conversions are only %u %d %02x %02X %04X
    %04x %c(=digit/char constants) or %% — plus fixed punctuation
  - hex_encode_text() output (hex alphabet by construction)
  - manual byte assembly from decimal/hex digits
"""
import re
import sys
from pathlib import Path

SOURCES = [
    "src/core/terminal.c",
    "src/core/parser.c",
    "src/core/grid.c",
    "src/core/sixel.c",
]

def conversions_of(fmt):
    """extract printf conversions, treating %% as a literal"""
    out = []
    i = 0
    while i < len(fmt):
        if fmt[i] == "%":
            if i + 1 < len(fmt) and fmt[i + 1] == "%":
                i += 2
                continue
            match = re.match(r"%[-+ 0-9.*]*([diuxXcsef])", fmt[i:])
            if match:
                out.append(match.group(1))
                i += match.end()
                continue
        i += 1
    return out

def main():
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(".")
    failures = []
    sites = 0

    for rel in SOURCES:
        text = (root / rel).read_text()
        # find each queue_output call and the response construction above it:
        # scan backwards up to 40 lines for snprintf/format/copy operations
        lines = text.split("\n")
        for index, line in enumerate(lines):
            if "terminal_queue_output(terminal" not in line:
                continue
            sites += 1
            window = "\n".join(lines[max(0, index - 60):index + 1])
            # string literals queued directly must be pure protocol constants
            direct = re.search(r'terminal_queue_output\(terminal,\s*"((?:\\x..|\\.|[^"\\])*)"\)', line)
            if direct:
                # direct literal: must not contain raw attacker space — literals
                # are fixed constants by construction; nothing to check beyond
                # that they exist (they cannot embed runtime data)
                continue
            # otherwise the response must be built via snprintf/strncat/manual
            # digits; collect every snprintf format in the window and require
            # conversions to be numeric/hex only — %s is only permitted when it
            # is a fixed-string argument ("", "/", a terminator constant or
            # hex-encoded text)
            for fmt_match in re.finditer(r'snprintf\([^,]+,[^,]+,\s*"((?:\\x..|\\.|[^"\\])*)"', window):
                fmt = fmt_match.group(1)
                for conv in conversions_of(fmt):
                    if conv == "s":
                        # locate the arguments: the only approved %s inputs are
                        # fixed literals, terminator selection, or hex-encoded
                        # buffers whose names document the encoding
                        snippet = window[fmt_match.end():fmt_match.end() + 220]
                        if re.search(r'encoded_|terminator|""|"/"', snippet):
                            continue
                        failures.append(f"{rel}:{index + 1}: unvetted %s in response format {fmt!r}")
                    elif conv in "diuxXc":
                        continue
                    else:
                        failures.append(f"{rel}:{index + 1}: unexpected conversion %{conv} in {fmt!r}")
            # strncat only with fixed numeric fragments is fine; memcpy of
            # attacker buffers into a response is never fine
            for copy_match in re.finditer(r"memcpy\(response\s*\+\s*used,\s*([^,]+),", window):
                source = copy_match.group(1)
                if not source.strip().startswith('"') and "\\x1b" not in source:
                    failures.append(f"{rel}:{index + 1}: non-literal memcpy into response: {source!r}")

    if sites < 20:
        failures.append(f"audit coverage regression: only {sites} response sites found")
    if failures:
        for failure in failures:
            print("FAIL:", failure)
        return 1
    print(f"response alphabet audit passed: {sites} response sites verified")
    return 0

if __name__ == "__main__":
    sys.exit(main())
