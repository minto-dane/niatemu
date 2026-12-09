#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

run_cbmc() {
    source_file=$1
    output_file=$2
    if cbmc "$root/verification/cbmc_unicode.c" \
        "$source_file" \
        "$root/verification/utf8proc_cbmc_stub.c" \
        -I "$root/src" -DTERM_CBMC_MINIMAL --compact-trace >"$output_file" 2>&1; then
        return 0
    fi
    return 1
}

if ! run_cbmc "$root/src/core/unicode.c" "$tmp/original.out"; then
    echo "CBMC verification of production UTF-8 code failed"
    cat "$tmp/original.out"
    exit 1
fi
if ! grep -q 'VERIFICATION SUCCESSFUL' "$tmp/original.out"; then
    echo "CBMC output did not prove success"
    cat "$tmp/original.out"
    exit 1
fi

cp "$root/src/core/unicode.c" "$tmp/unicode_mutant.c"
python3 - "$tmp/unicode_mutant.c" <<'PY'
import sys
path = sys.argv[1]
text = open(path).read()
old = "    if (scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu)) {\n        scalar = 0xfffdu;\n    }"
new = "    if ((scalar > 0x10ffffu || (scalar >= 0xd800u && scalar <= 0xdfffu)) && false) {\n        scalar = 0xfffdu;\n    }"
if old not in text:
    raise SystemExit("mutation target missing")
open(path, "w").write(text.replace(old, new, 1))
PY

if run_cbmc "$tmp/unicode_mutant.c" "$tmp/mutant.out"; then
    echo "CBMC failed to detect intentionally broken UTF-8 canonicalization"
    exit 1
fi
if ! grep -q 'VERIFICATION FAILED' "$tmp/mutant.out"; then
    echo "mutant run did not produce a verification failure"
    cat "$tmp/mutant.out"
    exit 1
fi

echo "CBMC UTF-8 proof passed and detected the intentional mutant"
