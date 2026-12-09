#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
jar=${TLA2TOOLS:-"$root/.deps/tla/tla2tools.jar"}
if [ ! -f "$jar" ]; then
    echo "missing tla2tools.jar; run tools/build-deps.sh or set TLA2TOOLS"
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

run_tlc() {
    module=$1
    workdir=$2
    output=$3
    (cd "$workdir" && java -XX:+UseParallelGC -cp "$jar" tlc2.TLC -nowarning -workers 2 "$module" >"$output" 2>&1)
}

cp "$root/verification/PtyStream.tla" "$tmp/PtyStream.tla"
cp "$root/verification/PtyStream.cfg" "$tmp/PtyStream.cfg"
if ! run_tlc PtyStream "$tmp" "$tmp/original.out"; then
    echo "TLC verification of production stream model failed"
    cat "$tmp/original.out"
    exit 1
fi
if ! grep -q 'Model checking completed. No error has been found.' "$tmp/original.out"; then
    echo "TLC did not report a clean production model result"
    cat "$tmp/original.out"
    exit 1
fi

cp "$root/verification/PtyStream.tla" "$tmp/PtyStreamMutant.tla"
cp "$root/verification/PtyStream.cfg" "$tmp/PtyStreamMutant.cfg"
python3 - "$tmp/PtyStreamMutant.tla" <<'PY'
import sys
path = sys.argv[1]
text = open(path).read()
text = text.replace('---- MODULE PtyStream ----', '---- MODULE PtyStreamMutant ----', 1)
old = '    /\\ Len(stored) < Capacity\n'
if old not in text:
    raise SystemExit('capacity mutation target missing')
text = text.replace(old, '', 1)
open(path, 'w').write(text)
PY

if run_tlc PtyStreamMutant "$tmp" "$tmp/mutant.out"; then
    echo "TLC failed to detect removal of stream backpressure"
    exit 1
fi
if ! grep -q 'Invariant BoundedInvariant is violated' "$tmp/mutant.out"; then
    echo "mutant did not violate the expected bounded invariant"
    cat "$tmp/mutant.out"
    exit 1
fi

echo "TLA+ stream model passed and detected removal of backpressure"
