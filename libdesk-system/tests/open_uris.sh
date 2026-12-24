#!/bin/bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
export HOME=$temp XDG_CONFIG_HOME=$temp/config XDG_DATA_HOME=$temp/data
mkdir -p "$XDG_CONFIG_HOME" "$XDG_DATA_HOME/applications"
cat > "$temp/record" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" > "$HOME/received"
EOF
chmod +x "$temp/record"
cat > "$XDG_DATA_HOME/applications/test-viewer.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Test Viewer
Exec=$temp/record %F
MimeType=application/pdf;
EOF
printf '[Default Applications]\napplication/pdf=test-viewer.desktop;\n' > "$XDG_CONFIG_HOME/mimeapps.list"
files=()
for item in handbook invoice 'Q3 review' lease appendix; do
  printf '%%PDF-1.7\n' > "$temp/$item.pdf"
  files+=("$temp/$item.pdf")
done
c++ -std=c++23 -I"$root/src" -I"$root" "$root/tests/open_uris.cpp" "$root/src/system/launch_context.cpp" \
    "$root/src/system/app_graphics.cpp" \
    $(pkg-config --cflags --libs gio-unix-2.0) -o "$temp/open"
"$temp/open" "${files[@]}"
for _ in {1..50}; do [[ -s $temp/received ]] && break; sleep 0.05; done
printf '%s\n' "${files[@]}" | diff -u - "$temp/received"
