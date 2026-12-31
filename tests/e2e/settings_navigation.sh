#!/usr/bin/env bash
# Settings navigation: 23 pages made of parts. Fails when:
#   - a config path is shown on two pages,
#   - an entry lands in a section the sidebar never shows,
#   - `settings-open <page>` (or `bar:<name>`) does not switch pages while Settings is already open (two pages
#     paint identically),
#   - the Windows page selects Desktop layout in the sidebar instead of its own name,
#   - an old page or section id (mouse, printers, templates, osd) no longer opens the page that absorbed it.
# Pages merged by the sidebar keep their old ids as aliases.
# Writes the registry listing and one screenshot per page to $OUT (default ./artifacts/settings-navigation).
set -euo pipefail
OUT=${OUT:-$(pwd)/artifacts/settings-navigation}
source "$(dirname "$0")/lib.sh"
boot_headless 1

run "$NOCTALIA" config settings-count --list > "$OUT/registry.txt"
[[ -s $OUT/registry.txt ]] || { echo "FAIL: empty registry listing" >&2; exit 1; }

# Entries without a config path are action buttons (reset usage, browse store); they carry no setting.
awk -F '\t' '$3 != "" { print $3 }' "$OUT/registry.txt" | sort > "$OUT/paths.txt"
dupes=$(uniq -d "$OUT/paths.txt")
[[ -z $dupes ]] || { echo "FAIL: paths on more than one page: $dupes" >&2; exit 1; }

# Registry sections (the ids `settings-count --list` prints); several now share one sidebar page.
sections=(appearance wallpaper text-scale motion dock panels launcher control-center notifications desktop overview
  windows services power security location calendar screenshot system shell hooks devices date-time layout window-style accessibility)
# Sidebar pages that need no system service; each must paint differently.
pages=(appearance wallpaper desktop-dock lock-screen notifications launcher windows apps-tools power sound
  keyboard-mouse accessibility wifi network phone-printers users-password privacy date-language updates-about)
for section in $(cut -f1 "$OUT/registry.txt" | sort -u); do
  [[ $section == bar ]] && continue
  [[ " ${sections[*]} " == *" $section "* ]] || { echo "FAIL: entries in unlisted section $section" >&2; exit 1; }
done

# One setting changed from Settings, so the Style page shows a row's reset control.
mkdir -p "$RUNTIME/home/.local/state/andromeda/shell"
printf '[theme]\npure_black_dark = true\n' > "$RUNTIME/home/.local/state/andromeda/shell/settings.toml"

aliases="templates:appearance osd:notifications andromeda:windows dock:desktop-dock panels:bar control-center:bar keybinds:keyboard-mouse security:privacy system:updates-about hooks:apps-tools mouse:keyboard-mouse printers:phone-printers sign-in:users-password language:date-language"

with_noctalia '
  shot() { "$NOCTALIA" msg settings-open "$1" > /dev/null; sleep 1.5; grim -g "0,40 1280x600" "$OUT/$2.png"; }  # real time: repaint; between the bar, whose clock ticks, and the dock, whose state varies
  shot wifi warmup  # the first page opened has no back history, so its back button paints differently
  for page in '"${pages[*]}"'; do shot "$page" "$page"; done
  shot bar:default bar
  # The sidebar scrolls to the open page where it is cut, so a page and its alias are both opened from Wi-Fi, one
  # right after the other: what the sidebar shows also depends on where it stood before.
  from_wifi() { "$NOCTALIA" msg settings-open wifi > /dev/null; sleep 0.5; shot "$@"; }
  for pair in '"$aliases"'; do
    target=${pair##*:}
    from_wifi "${target/#bar/bar:default}" "target-${pair%%:*}"
    from_wifi "${pair%%:*}" "alias-${pair%%:*}"
  done
  from_wifi windows own-windows
  from_wifi desktop-layout own-desktop-layout
  shot search:screenshot search-hit
  shot search:zzqqxx search-none
'

for page in "${pages[@]}" bar; do
  [[ -s $OUT/$page.png ]] || { echo "FAIL: no screenshot for $page" >&2; exit 1; }
done
repeated=$(for page in "${pages[@]}" bar; do md5sum < "$OUT/$page.png"; done | sort | uniq -d | head -1)
[[ -z $repeated ]] || { echo "FAIL: two pages painted identically; settings-open did not navigate" >&2; exit 1; }
[[ -s $OUT/search-hit.png && -s $OUT/search-none.png ]] || { echo "FAIL: no search screenshots" >&2; exit 1; }
cmp -s "$OUT/search-hit.png" "$OUT/search-none.png" && { echo "FAIL: search for an existing setting found nothing" >&2; exit 1; }
cmp -s "$OUT/search-hit.png" "$OUT/bar.png" && { echo "FAIL: search did not leave the page" >&2; exit 1; }
# An alias may open its page scrolled to the absorbed section: compare the sidebar column (240 wide, 64 from the
# screen's edge), not the page, and nothing above the window, where the bar's glass is redrawn.
sidebar() { magick "$OUT/$1.png" -crop 232x520+68+40 +repage "$OUT/sidebar-$1.png"; }
for pair in $aliases; do
  sidebar "alias-${pair%%:*}"
  sidebar "target-${pair%%:*}"
  same_shot "$OUT/sidebar-alias-${pair%%:*}.png" "$OUT/sidebar-target-${pair%%:*}.png" \
    || { echo "FAIL: settings-open ${pair%%:*} did not open ${pair##*:}" >&2; exit 1; }
done
sidebar own-windows
sidebar own-desktop-layout
same_shot "$OUT/sidebar-own-windows.png" "$OUT/sidebar-own-desktop-layout.png" \
  && { echo "FAIL: the Windows page has no place of its own in the sidebar" >&2; exit 1; }
echo "PASS: $(wc -l < "$OUT/paths.txt") settings on ${#pages[@]} sidebar pages, none lost or duplicated; artifacts: $OUT"
