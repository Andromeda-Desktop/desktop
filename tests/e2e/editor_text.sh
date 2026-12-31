#!/usr/bin/env bash
# The user's own text on the desktop: the Text tab takes what is typed at once and puts it on the wallpaper, a font, a
# material and Nepali words change it in place, one undo step per run of keys, and Another adds a second one. Shots and
# logs go to $OUT (default ./artifacts/editor-text).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/editor-text}
source "$(dirname "$0")/lib.sh"
rm -rf "$OUT"
boot_headless 1
measured_at_scale_1
cat >> "$RUNTIME/home/.config/andromeda/shell/config.toml" <<CONFIG

[wallpaper.default]
path = "color:#3060c0"

[desktop_widgets]
enabled = true
schema_version = 3
CONFIG
export BEFORE_NOCTALIA=start_a11y_bus

with_noctalia '
  fail() { echo "FAIL: $*" >&2; exit 1; }
  WAIT_S=5
  mapped() { "$ANDROMEDA" layers --json | jq -e "any(.[]; .mapped and .namespace == \"$1\")" > /dev/null; }
  gone() { ! mapped "$1"; }
  type() { wtype "$1"; settle_shell; }
  # texts WANTED: what the saved texts say, as "words|font|material", sorted; "-": there is none.
  texts() {
    python3 -I - "$HOME" "$1" <<"PY"
import pathlib, sys, tomllib
home, wanted = pathlib.Path(sys.argv[1]), sys.argv[2]
now = {}
for root in (home / ".config/andromeda/shell", home / ".local/state/andromeda/shell"):
    for file in sorted(root.rglob("*.toml")):
        table = tomllib.loads(file.read_text()).get("desktop_widgets", {}).get("widget")
        now = table if table is not None else now
said = sorted("|".join(str(w["settings"].get(k, "-")) for k in ("text", "face", "material"))
              for w in now.values() if w.get("type") == "words")
print(f"the texts are {said}, wanted {wanted}", file=sys.stderr) if ",".join(said or ["-"]) != wanted else None
sys.exit(",".join(said or ["-"]) != wanted)
PY
  }
  are() { wait_for "the texts are not $1" texts "$1" 2> "$OUT/saved.txt" || { cat "$OUT/saved.txt" >&2; exit 1; }; }
  wtype -s 3600000 &

  "$NOCTALIA" msg desktop-widgets-edit > /dev/null
  wait_for "the editor did not open" mapped "andromeda-widget-edit"
  settle_shell

  # Nothing to press first: the keys go to the words.
  press "Text"
  type "Stay curious"
  press "Hand"
  press "Solid"
  stable_grim "$OUT/english.png"
  are "Stay curious|hand|solid"
  press "Undo"
  press "Undo"
  are "Stay curious|brush|-"
  press "Undo"
  are "-"
  press "Redo"
  press "Redo"
  are "Stay curious|hand|-"

  # A second one, in Nepali: its font writes it.
  press "Another"
  type "नमस्ते"
  press "Tillana"
  stable_grim "$OUT/nepali.png"
  are "Stay curious|hand|-,नमस्ते|tillana|-"
  press "Done"
  wait_for "Done left the editor" gone "andromeda-widget-edit"
  are "Stay curious|hand|-,नमस्ते|tillana|-"
  stable_grim "$OUT/desktop.png"
'
echo "PASS: the texts are typed, dressed and kept; artifacts: $OUT"
