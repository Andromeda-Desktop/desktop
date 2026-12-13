#!/usr/bin/env bash
# Synthetic fdinfo and report inputs only. No device, privileges or remote copy.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
source "$root/tools/soak/sample.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/fdinfo"
expect() {
  local got
  got=$(gpu "$tmp/fdinfo")
  [[ $got == "$1" ]] || { printf 'expected %q, got %q\n' "$1" "$got" >&2; exit 1; }
}

expect $'\t'
echo 'drm-client-id: 1' > "$tmp/fdinfo/3"
echo 'drm-total-cycles-rcs: 2048000' >> "$tmp/fdinfo/3"
expect $'\t'
echo 'drm-total-memory: 0 KiB' >> "$tmp/fdinfo/3"
expect $'0\t'
echo 'drm-resident-memory: 0' >> "$tmp/fdinfo/3"
expect $'0\t0'
cat > "$tmp/fdinfo/3" <<'FD'
drm-total-vram: bad
drm-memory-vram: 2 MiB
drm-resident-vram: 2 MiB
drm-client-id: 1
drm-pdev: 0000:00:01.0
FD
expect $'\t2048'
echo 'drm-total-memory: 1024' >> "$tmp/fdinfo/3"
expect $'\t2048'
sed -i 's/drm-total-vram: bad/drm-total-vram: 3 MiB/' "$tmp/fdinfo/3"
cp "$tmp/fdinfo/3" "$tmp/fdinfo/4"
expect $'3073\t2048'
echo 'drm-client-id: 1' > "$tmp/fdinfo/5"
echo 'drm-pdev: 0000:00:02.0' >> "$tmp/fdinfo/5"
echo 'drm-total-memory: 1 KiB' >> "$tmp/fdinfo/5"
expect $'3074\t'
echo 'drm-resident-memory: 3 KiB' >> "$tmp/fdinfo/5"
expect $'3074\t2051'
echo 'drm-total-memory: 0' > "$tmp/fdinfo/6"
expect $'\t'

# Exercise the TSV consumer with a missing final reading and a genuine zero.
mkdir -p "$tmp/tools/soak" "$tmp/.agent/soak/test"
cp "$root/tools/soak/analyze.py" "$tmp/tools/soak/"
cd "$tmp"
python3 -I - <<'PY'
from pathlib import Path
import runpy
import sys
from unittest.mock import patch

tsv = Path(".agent/soak/test/samples.tsv")
tsv.write_text("t\tkind\tpid\tname\tcpu_ms\twakeups\tthreads\tfds\tpss_kb\tpdirty_kb\tanon_kb\tgpu_kb\tgpu_res_kb\tpower_w\tload1\tmemavail_kb\tswap_kb\ttemp_c\tnote\n"
               "1\tmachine\t\tmachine\t\t\t\t\t\t\t\t\t\t\t1\t1024\t0\t\t\n"
               + "".join(f"{t}\tproc\t{pid}\tapp\t0\t0\t1\t2\t1024\t0\t0\t{gpu}\t\t\t\t\t\t\t\n"
                         for t in (1, 601, 1201, 1801, 2401)
                         for pid, gpu in [(1, "" if t == 2401 else 2048), (2, 0)]))
with patch("subprocess.run"), patch.object(sys, "argv", ["analyze.py", "test"]):
    runpy.run_path("tools/soak/analyze.py")
report = Path(".agent/soak/report-test.md").read_text().splitlines()
assert any("| app(1) |" in row and "| n/a | 2/1 |" in row and row.endswith("| +0.0 |") for row in report)
assert any("| app(2) |" in row and "| 0 | 2/1 |" in row for row in report)
PY
echo "soak metrics: ok"
