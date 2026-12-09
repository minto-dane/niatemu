#!/bin/sh
set -u
program=$1
output=$(mktemp)
set +e
"$program" >"$output" 2>&1
status=$?
set -e
if [ "$status" -eq 0 ]; then
    echo "sandbox violation executable unexpectedly succeeded"
    cat "$output"
    rm -f "$output"
    exit 1
fi
if ! grep -q '^filesystem-and-exec-blocked$' "$output"; then
    echo "sandbox did not block filesystem and exec operations"
    cat "$output"
    rm -f "$output"
    exit 1
fi
rm -f "$output"
echo "sandbox blocked filesystem and exec access"
exit 0
