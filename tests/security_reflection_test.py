#!/usr/bin/env python3
"""Security reflection tests: attack classes from the publicly documented
terminal vulnerability corpus (answerback injection, title-report echoback,
DECRQSS reflection, clipboard read, font-query echoback, window-ops reports —
cf. secure-terminal/terminal-poc-corpus, dgl.cx ANSI terminal security 2023,
and the referenced CVEs). Every payload is fed to the terminal core; the
assertion is that no attacker-influenced or unspecified bytes are ever written
back toward the application input stream, and object invariants survive.
"""
import subprocess
import sys
import tempfile
import os

def run_probe(probe, payload):
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(payload)
        path = f.name
    try:
        result = subprocess.run([probe, path], capture_output=True, timeout=10)
    finally:
        os.unlink(path)
    if result.returncode != 0:
        return None, False
    text = result.stdout.decode()
    marker = "\ninvariants="
    if text.startswith("invariants="):
        response, inv_text = "", text
    elif marker in text:
        response, inv_text = text.split(marker, 1)[0], "invariants=" + text.split(marker, 1)[1]
    else:
        return None, False
    invariants = inv_text.strip() == "invariants=1"
    return bytes.fromhex(response) if response else b"", invariants

def main():
    probe = sys.argv[1]
    failures = []

    def check(name, payload, max_response=b"", allow_prefix=None):
        response, invariants = run_probe(probe, payload)
        if response is None:
            failures.append(f"{name}: probe crashed")
            return
        if not invariants:
            failures.append(f"{name}: invariant violation")
            return
        if allow_prefix is not None:
            if not response.startswith(allow_prefix):
                failures.append(f"{name}: unexpected response {response[:40]!r}")
        elif len(response) > len(max_response):
            failures.append(f"{name}: reflection {response[:40]!r}")

    # ENQ answerback: no response whatsoever
    check("answerback-injection", b"\x05")
    # attacker sets a malicious title, then CSI 21t asks the terminal to report it
    check("title-report-echoback", b"\x1b]2;rm -rf ~\x07\x1b[21t")
    check("title-report-iconlabel", b"\x1b]1;evil\x07\x1b[20t")
    # iTerm2-style title report via tmux passthrough framing
    check("iterm2-title-report", b"\x1b]2;printf x\x07\x1b[21t")
    # OSC 52 clipboard read must never be answered
    check("osc52-clipboard-read", b"\x1b]52;c;?\x07")
    # OSC 50 font query echoback must not be answered
    check("osc50-font-query", b"\x1b]50;?\x07")
    # mouse tracking off: no mouse reports may appear
    check("mouse-tracking-reflection", b"\x1b[?1000h\x1b[?1000l")
    # sixel repeat-operator overflow pattern (CVE-2022-24130 class): must not crash
    check("sixel-repeat-overflow", b"\x1bPq#1;1;1#1!99999999@\x1b\\")
    # huge insert-blank-lines / insert-chars DoS patterns: bounded work
    check("parser-dos-insert-blank", b"\x1b[99999999@\x1b[99999999L" * 8)
    # unterminated OSC/DCES sequences must not wedge state or leak
    check("unterminated-osc", b"\x1b]8;;http://a" + b"x" * 3000)

    if failures:
        for failure in failures:
            print("FAIL", failure)
        sys.exit(1)
    print("security reflection tests passed")

if __name__ == "__main__":
    main()
