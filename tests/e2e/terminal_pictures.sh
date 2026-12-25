#!/usr/bin/env bash
# Throwaway: runs the two Terminal scripts and prints their pictures into the log.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
base=${OUT:-$(pwd)/artifacts/terminal-pictures}
rc=0
for s in terminal_links_by_letter terminal_full_pane; do
  mkdir -p "$base/$s"
  OUT="$base/$s" "$here/$s.sh" || { rc=1; echo "SCRIPT FAILED $s"; }
  for p in "$base/$s"/*.png; do
    [[ -s $p ]] || continue
    magick "$p" -quality 85 "${p%.png}.jpg"
    echo "SHOT $s-$(basename "${p%.png}") $(base64 -w0 "${p%.png}.jpg")"
  done
done
exit $rc
