#!/bin/bash
set -eu
OUT=$PWD/artifacts/viewer-audit
export VIEWER=$PWD/apps/viewer/build-debug/andromeda-viewer
export ANDROMEDA_PREVIEW_HELPER=$PWD/apps/viewer/build-debug/subprojects/andromeda-preview/andromeda-preview-helper
source tests/e2e/lib.sh
boot_headless 1
gs -q -dBATCH -dNOPAUSE -sDEVICE=pdfwrite -dDEVICEWIDTHPOINTS=595 -dDEVICEHEIGHTPOINTS=842 -dFIXEDMEDIA -sOwnerPassword=owner -sUserPassword=secret \
  -sOutputFile="$RUNTIME/lease-2026-signed.pdf" -c '72 72 moveto 140 140 lineto stroke showpage'
spawn env DBUS_SESSION_BUS_ADDRESS="$BUS_ADDRESS" "$VIEWER" "$RUNTIME/lease-2026-signed.pdf"
pid=$!
mapped() { run "$ANDROMEDA" windows --json | jq -e '[.. | objects | select(.app_id? == "dev.andromeda.Viewer")] | length > 0' > /dev/null; }
WAIT_S=10 wait_for "no Viewer window" mapped
run "$ANDROMEDA" msg maximize > /dev/null || true
sleep 2
shot locked
run wtype -s 50 wrong -k Return
sleep 2
shot wrong-password
run wtype -s 50 secret -k Return
sleep 2
shot unlocked
kill -0 "$pid"
python3 - <<'PY'
from PIL import Image, ImageChops
def image(name):
    return Image.open('artifacts/viewer-audit/'+name+'.png').convert('RGB')
before, wrong, after = map(image, ['locked','wrong-password','unlocked'])
for a,b in [(before,wrong),(wrong,after)]:
    delta = ImageChops.difference(a,b).convert('L')
    count = sum(delta.histogram()[24:])
    print("changed pixels",count)
    assert count > 200
PY
run wtype -k F9
sleep 2
shot collapsed
run wtype -k F9
sleep 2
shot browse
python3 apps/viewer/tests/zoom_readout.py "$OUT/browse.png" "$OUT/collapsed.png"
