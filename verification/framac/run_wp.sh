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
# every RTE memory-safety/arithmetic goal must be proved; unproven goals
# would mean a potential runtime error the proof could not rule out
if [ "$proved" != "$total" ]; then
    echo "WP: only $proved/$total goals proved"
    exit 1
fi
echo "WP: all $total goals proved"
