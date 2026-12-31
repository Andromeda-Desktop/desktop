# Shared by the two real Link window tests, inside their private Wayland and accessibility session.
link_geometry() {
  local rows
  rows=$("$ANDROMEDA" windows --json | jq -c '[.. | objects | select(.app_id? == "dev.andromeda.Link" and .w > 0 and .h > 0)]')
  [[ $(jq length <<< "$rows") == 1 ]] || return 1
  read -r WX WY WW WH < <(jq -r '.[0] | [.x,.y,.w,.h] | @tsv' <<< "$rows")
  LINK_TITLE=$(jq -r '.[0].title' <<< "$rows")
}

link_at_page() { link_geometry && [[ $LINK_TITLE == "$1" ]]; }
view() {
  # Use the same public action as opening a page from the shell; require it in the mapped Link window.
  timeout 5 "$LINK_APP" --action=page -- "$1" >> "$OUT/app.log" 2>&1 || fail "cannot activate Link page $1"
  wait_for "Link did not show the $1 page" link_at_page "${1^}"
}
link_control() {
  link_geometry || fail "expected exactly one mapped Link window"
  python3 -I "$A11Y_DIR/link_control.py" "$1" "$2" "$WX" "$WY" "$WW" "$WH" "$POINTER" "$OUT/link-controls.txt" ||
    fail "cannot click $1: $2 in Link"
}
