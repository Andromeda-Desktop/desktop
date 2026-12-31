#!/usr/bin/env bash
# A page flip that never comes leaves a screen on its last picture for good. The check after a resume switches such an
# output off and on, which brings a new flip. A panel that lights up again as the lid opens gets the same check.
set -euo pipefail
source "$ANDROMEDA_HARNESS_LIB"
AWAIT_TRIES=400 AWAIT_STEP=0.05

"$ANDROMEDA" settle > /dev/null
mark=$(wc -l < "$ANDROMEDA_LOG")
# Refused while a frame is on its way: its frame event would end the pretend flip.
await_until 200 0.02 "$ANDROMEDA" lose-flip > /dev/null 2>&1 || { echo "the output never came to rest"; exit 1; }
"$ANDROMEDA" sleep-signal resume > /dev/null
await_log_since "$mark" "its page flip was lost; switched it off and on"
await_log_since "$mark" "resume check: every shown output presented a frame"
"$ANDROMEDA" settle > /dev/null

"$ANDROMEDA" output-create eDP-9 > /dev/null
"$ANDROMEDA" lid-test closed > /dev/null
"$ANDROMEDA" settle > /dev/null
mark=$(wc -l < "$ANDROMEDA_LOG")
"$ANDROMEDA" lid-test open > /dev/null
await_log_since "$mark" "resume check: every shown output presented a frame"
echo "a lost page flip comes back after a resume, and an opened lid gets the same check"
