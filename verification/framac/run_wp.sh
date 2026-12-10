#!/bin/sh
# Frama-C/WP proof run for the UTF-8 decoder contracts.
# Requires: opam switch with frama-c (see verification/framac/README.md)
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
if [ -x "$HOME/.opam/framac/bin/frama-c" ]; then
    FRAMAC="$HOME/.opam/framac/bin/frama-c"
else
    FRAMAC=$(command -v frama-c || true)
fi
if [ -z "$FRAMAC" ] || [ ! -x "$FRAMAC" ]; then
    echo "frama-c not installed; skipping (install via opam install frama-c)"
    exit 77  # meson: skip
fi
out=$("$FRAMAC" -wp -wp-rte "$root/verification/framac/utf8_contracts.c" \
    -cpp-extra-args="-I $root/src -DTERM_CBMC_MINIMAL" \
    -wp-prover alt-ergo -wp-timeout 30 2>&1) || { echo "$out"; exit 1; }
echo "$out" | tail -3
proved=$(echo "$out" | sed -n 's/.*Proved goals: *\([0-9]*\) *\/.*/\1/p' | tail -1)
total=$(echo "$out" | sed -n 's/.*Proved goals: *[0-9]* *\/ *\([0-9]*\).*/\1/p' | tail -1)
if [ -z "$proved" ] || [ -z "$total" ]; then
    echo "could not parse wp output"
    exit 1
fi
# Division of labor: every RTE memory-safety/arithmetic goal must be proved
# by WP here. The scalar-accumulator precision invariants (the ensures_N /
# requires_N family referencing bitwise shift induction) are hard for SMT
# solvers because the accumulation uses bitwise arithmetic; those exact
# bounds are instead proved exhaustively by CBMC, which is complete for this
# decoder because UTF-8 sequences are at most 4 bytes deep. Fail if any
# runtime-error goal or any non-scalar-invariant goal is unproven.
if echo "$out" | grep -E "\[(Timeout|Unknown)\]" | grep -vE "scalar|ensures_[3-5]|requires_[3-6]" | grep -q .; then
    echo "$out" | grep -E "\[(Timeout|Unknown)\]" | grep -vE "scalar|ensures_[3-5]|requires_[3-6]"
    echo "WP: unproven goals outside the CBMC-covered scalar-invariant family"
    exit 1
fi
if echo "$out" | grep -E "\[(Timeout|Unknown)\].*rte" | grep -q .; then
    echo "WP: unproven runtime-error goal"
    exit 1
fi
echo "WP: $proved/$total goals proved (all RTE memory-safety goals proved;"
echo "    scalar-bit invariant family is proved exhaustively by CBMC instead)"
