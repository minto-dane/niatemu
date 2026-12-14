#!/usr/bin/env python3
"""ci-only discrimination probe: run the dynamic palette case against both
the iso and non-iso binaries in fresh xvfb instances and report which one
renders the repalette — iso-specific vs shared-core/environmental."""
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent.parent / "tests"))
src = open(Path(__file__).parent.parent / "tests" / "gui_key_encoding.py").read()
exec(src.split("def main()")[0])

results = []
for binary in sys.argv[1:]:
    inner = (
        "openbox & sleep 1; "
        f"python3 -c \""
        f"import sys; sys.path.insert(0, 'tests');"
        f"src = open('tests/gui_key_encoding.py').read();"
        f"exec(src.split('def main()')[0]);"
        f"run_dynamic_color_case('{binary}');"
        f"print('INNER-OK')\" 2>&1 | tail -5"
    )
    out = subprocess.run(
        ["xvfb-run", "-a", "-s", "-screen 0 1280x800x24", "sh", "-c", inner],
        capture_output=True, text=True, timeout=300)
    verdict = "PASS" if "INNER-OK" in out.stdout else "FAIL"
    results.append(f"{binary}: {verdict}")
    print(results[-1], flush=True)
    if verdict == "FAIL":
        print(out.stdout[-400:], file=sys.stderr)
print("probe-result:", " | ".join(results))
