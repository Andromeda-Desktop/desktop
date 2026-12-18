# Reopen Settings from another workspace

A second Settings shortcut should find the existing window, not close it
or switch the user back to a previous workspace. This is deliberately
different from choosing a specific window in the switcher.

## Ownership

* The session shell registers its Settings root once. The role expires
  on unmap or disconnect. Titles and app IDs never select a candidate.
* A non-repeated seat key press bound to the plain `shell:settings-open`
  action can offer a single presentation of that root. Virtual input,
  IPC, generic user-action grants and activation tokens cannot ask for a
  move. The shell knows its pending edits; it declines during a draft,
  confirmation, chooser or modal, without reopening or navigating.
* The compositor owns the destination. Capture the keyboard output
  (pointer output only on a workspace without keyboard focus), active
  workspace and live source at the press. The reply must come from the
  same shell object for the same surface, within 750 ms. A newer action,
  changed session, workspace/focus change or retired object invalidates
  the offer. Recheck policy at use, before mutating anything.
* A visible utility is focused on its existing display. A hidden eligible
  root transfers into the existing active workspace and is then focused
  in one dispatch. Never activate a workspace, warp the pointer, force
  fullscreen exit, break a dialog relationship or override placement rules.

## Boundaries

For an installed session with layered shortcuts, the exact old shipped
`Mod+I` non-repeating `shell:settings-toggle` entry in the root config gives
way to the new shipped `shell:settings-open` binding. Explicit `-c` configs,
included bindings and customized options are unchanged. To keep the old
toggle deliberately, put it in an included config or bind a different chord.


Cold open, explicit toggle, deep links, gestures, unregistered utilities,
legacy shells and third-party applications keep their existing paths. Decline
unsettled placements, unsupported window groups and ambiguous destinations
rather than moving a different window. During a workspace transition or a
conflicting fullscreen or pending interaction, or when the registered root
is not eligible, the compositor makes no offer and sends the plain
`user_action`, so the press is never lost. Refuse moves between different layouts rather than
silently floating a tile or tiling a float. This is not a generic move API.

Verify with the compositor unit tests and `tests/e2e/settings_shortcut.sh`
on an isolated desktop with test IPC and the actual shell in the configured
bindir. This replay uses simulated seat input on one headless output, not
hardware. Test the two-output and unsaved-edit cases separately. An
ordinary test client is not the session shell.

## Activity Monitor

On protocol v11, a physical Ctrl+Shift+Esc can present an existing Activity
Monitor through the same compositor checks as Settings. A plain
`shell:activity-open` seat shortcut is the only equivalent. Activity
registers a separate owned root, replies through its own method, and
declines a pending Stop, Quit or Force Quit confirmation. Reopening via
IPC, selecting a detail, or choosing a window explicitly keep their own
paths. A Settings offer cannot be spent on Activity or vice versa.

`tests/e2e/activity_shortcut.sh` uses the private fake systemd service to
exercise a selected detail and confirmation without running a host unit.
