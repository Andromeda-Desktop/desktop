#!/bin/sh
set -eu
dir=$(mktemp -d)
trap 'rm -f "$dir/locked.pdf"; rmdir "$dir"' EXIT
"$1" -q -dBATCH -dNOPAUSE -sDEVICE=pdfwrite -sOwnerPassword=owner -sUserPassword=secret \
  -sOutputFile="$dir/locked.pdf" -c '72 72 moveto 140 140 lineto stroke showpage'
"$2" "$dir/locked.pdf"
