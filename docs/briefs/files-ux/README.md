# Brief: Files and file dialog UX, batch A (fixes)

For an agent working in this repo. Written 2026-12-12. Read `docs/briefs/rules.txt` first (the repo rules; they
win). The maintainer asked for a UX pass on the existing apps, Files first ("reopening files doesnt let u go back
from the last folder", "file picker always opens in home not last", "the preview doesnt open on its own", "loads of
ux isssues i cant even mention here"). Two of those are already fixed on main: Back and Forward survive a restart
(620dfefcc) and the details pane opens by itself in Files and in the Open dialog (af84fe3ef).

This batch is the bugs from a walkthrough, ranked: each has a cause and needs no design choice. The parts that
change what users see (window and pane widths, text previews, search scope, the drop shelf) come in batch B once the
maintainer picks a design; do not start them from this brief.

How the walkthrough ran: a headless session at 1920x1200 with a lived-in home (busy Downloads, photos, notes, a long
name, hidden files). Shots are in `shots/` (crops of the Files window, 1 px = 1 logical px unless noted). To repeat a
step, use the E2E helpers in `tests/e2e/lib.sh` (`boot_headless`, `spawn`, `pointer-client`); the file-dialog setup
is in `tests/e2e/files_picker.sh`.

## Fixes

Each fix lands with the check named in it; a check must fail with the fix reverted.

### A1. Right-click menus open centred on the pointer
`shots/menu-centred-on-pointer.png`: the pointer (red ring) is in the middle of the menu's width, so the menu
covers what was clicked and a slight move lands on an item. Every desktop opens a context menu with its top-left
corner at the pointer and flips to the other side only when it would leave the screen.
- Cause: `AppWindow::openContextMenu` (`libdesk-app/src/app/app_window.cpp:492`) passes a 1x1 anchor at the
  pointer and no placement, so `ContextMenuPopup` uses its default (`libdesk-ui/src/ui/controls/context_menu_popup.cpp:78-80`):
  anchor Bottom, gravity Bottom, chrome centred, which is right for a menu under a button.
- Fix: a pointer menu asks for anchor BottomRight / gravity BottomRight with the chrome attached top-left, and keeps
  the xdg-positioner flip constraints so the compositor flips it at the screen edges. Menus under buttons keep the
  default. Check every caller of `openContextMenu` and the shell's own pointer menus (desktop, dock, panel plugins:
  `panel.openContextMenu`) so all pointer menus behave the same: one placement for "at the pointer", owned by
  ContextMenuPopup.
- Check: a libdesk-ui test or harness check that a pointer menu's top-left equals the pointer (and flips at the right
  and bottom edges).

### A2. A tooltip stays on screen after the content under it changed
`shots/stale-tooltip.png`: the tooltip "setup-1.2.3.tar.gz" stays where it was after a new folder was created and the
grid moved; it also stayed through navigating to another folder and through a search, and the Files log prints
"tooltip configured 455 912 114x24" after every window rebuild, so each rebuild shows the old tip again.
- Cause: not found yet; see "Code pointers" (TooltipManager and the rebuild path). Reproduce first.
- Fix: a tooltip belongs to the node that asked for it; when that node is gone (rebuild, scroll, navigation) or the
  pointer is no longer over it, the tip hides and is not re-shown until a new hover delay passes on a live node.
- Check: a libdesk-ui test: hover a node until its tip shows, rebuild the scene without that node, and the tip is
  hidden and stays hidden.

### A3. Icon-view names break at any character
`shots/name-wrap.png`: "setup-1.2.3.ta / r.gz", "invoice-0412. / pdf", "IMG_4001.pn / g". Finder, Nautilus, Dolphin and
Explorer wrap at spaces and separators, keep the extension whole, and put the ellipsis in the middle of the second
line ("Screenshot from 2… 1.png" is already right).
- Fix: break opportunities at spaces and after `-`, `_`, `.` (never inside the final extension); a name that still
  does not fit two lines gets a middle ellipsis that keeps the extension. Owner: the icon cell label layout (see
  "Code pointers"); the Gallery and the Open dialog use the same cell.
- Check: a unit test on the label layout for those three names at the cell width of scale 1 and 2.

### A4. Quick Look opens a landscape photo in a tall window
`shots/quicklook-portrait.png`: a 1920x1097 photo opens in a tall window with most of it empty. The shot's 1184 height
comes from the headless column layout; the preview itself asks for a fixed 784 x 760 for every image
(`andromeda-preview/src/preview_window.cpp:1099-1103`, `windowSizeFor` by file kind, never the content's shape), so on
a normal desktop a landscape photo still shows at 720 x 411 in a 784 x 760 window and a portrait one is cramped.
- Fix: the preview window's first size follows the content: fit the content's aspect inside 80% of the output's
  work area (minimum 480 x 360 logical, header and footer added), for images, video and PDF pages; text and
  unsupported files keep the current size. Moving to the next file (← →) does not resize the window.
- Check: harness or E2E shot: a landscape image opens in a landscape window.

### A5. Dialog buttons show GTK's mnemonic underscore
`shots/open-dialog.png`: "_Open"; the Save dialog shows "_Save". GTK apps send `accept_label` with an underscore before
the access key.
- Fix: parse the label as a mnemonic where the portal request is read: drop a single `_`, keep `__` as a literal
  underscore, and (if the app's buttons support access keys) underline that letter and bind Alt+letter.
- Check: extend `tests/e2e/files_picker.sh` (it already sends GTK dialogs): the primary button reads "Open".

### A6. Rename of a file scrolled out of view happens off screen
Select a file, scroll it out of view, press F2: the rename starts (log "rename …") but the field is not visible, and
typing renames a file the user cannot see. Same for any command that edits the selection in place.
- Fix: starting a rename scrolls the item into view first (as the cursor keys already do).

### A7. A failed file operation says nothing
With the file-operations service unreachable, Ctrl+Shift+N logs "NewFolder failed: …" and the user sees nothing.
- Fix: every FileOps1 call that fails before a job starts shows the job pill's error toast with the reason and a
  Retry where it makes sense. One owner: the FileOps client wrapper, not each command.

### A8. The details pane counts hidden files and clips long names
`shots/pane-count.png`: "home · Folder · 11 items" while the folder shows 7 (4 hidden). `shots/pane-name-clip.png`:
a long name is cut to two lines with a middle ellipsis though the pane has room.
- Fix: the count follows the view's "show hidden" setting ("7 items"); the name wraps to as many lines as it needs
  (up to 4, then a middle ellipsis), breaking like A3.

### A9. (Check first) The compact Save dialog is stretched to the full height
`shots/save-sheet-height.png`: Files asks for 456 x 272; in the headless session (column layout, the dialog's parent
a tiled window) the dialog floated at 456 x 1184 with its content in the top 120 px. The same layout stretched every
window there to full height, so this may be the headless layout only. Reproduce on a real session in the standard
layout before fixing; if it reproduces, the owner is the compositor's placement of floating child dialogs (they keep
their asked size), not Files.

### A10. Room for the files: a wider first window, and the pane yields (maintainer's pick, 2026-12-12)
`shots/narrow-content.png`: at the default 960 width the sidebar (240) and the details pane (280, now open by default)
leave about 440 for files: three icon columns, a Name column of about 200, no Kind column. The Open dialog (800) leaves
about 250. The maintainer picked "wider first window + the pane yields" over "the pane yields only" and "a narrower
pane".
- First size: with no saved size, the main window opens at 60% of the output's work-area width (clamped 960 to 1440
  logical) and 70% of its height (clamped 640 to 1000). On the maintainer's laptop (1920 x 1200 logical) that is
  1152 x 840. A saved size still wins. Owner: `AppWindow`'s first-size config in libdesk-app (today a fixed
  `width = 960`, `libdesk-app/src/app/app_window.h:61`), as an option any app can use, not a Files-only computation.
  When the compositor sizes the window itself (tiling), it wins as today.
- The pane yields: the details pane shows only while the file area (window minus the docked sidebar minus the pane)
  stays at least 560 wide; below that it slides out on its own and slides back when the window is widened. This
  replaces today's rule (pane closes below a 560 window, `kDetailsMinWidth` in `apps/files/src/files_window.cpp`).
  A pane that yields is not "turned off": the saved on/off setting (Alt+P, info button) does not change, and the
  info button stays lit while the pane is only waiting for room. Alt+P on a window too narrow for the pane shows it
  over the files (overlay, like the floating sidebar) until the next Alt+P or Escape.
- The Open dialog opens at 1040 x 600 so its pane fits beside a usable list; the same yield rule applies when the
  user narrows it.
- Check: E2E `files_views` (or a new one): narrow the window below the threshold, the pane leaves; widen it, the pane
  comes back; the saved setting is unchanged.

## Code pointers
Read from the code on 2026-12-12; confirm before you edit.
- A2 tooltip: `libdesk-ui/src/ui/tooltip/tooltip_manager.cpp` (`onHoverChange` :276-287 dismisses when the hovered
  area goes; `refreshFromArea` :564 and `refreshPopupContent` ~:600 act only while the area is hovered). A rebuild
  sets the scene root to null (`libdesk-app/src/app/app_window.cpp` ~1917), which sends a hover leave
  (`libdesk-ui/src/render/scene/input_dispatcher.cpp:98-107`), yet the shot shows the tip surviving rebuilds,
  navigation and search: find the path that keeps or re-shows it (reproduce first; "tooltip configured" is the generic
  popup configure log in `libdesk-ui/src/wayland/popup_surface.cpp:281`).
- A3 wrapping: the cell label (`libdesk-ui/src/ui/files/file_cells.cpp:120-126`: 2 lines, centred, middle ellipsis)
  goes through `libdesk-ui/src/render/text/cairo_text_renderer.cpp:585`, which sets `PANGO_WRAP_WORD_CHAR` for all
  text: with no space in a name, Pango breaks inside the word. The break rule belongs to the file-name label (Pango
  attributes or inserting zero-width break opportunities after separators), not a global change of wrap mode.
- A5 mnemonic: `apps/files/src/picker_portal.cpp:85` stores `accept_label` raw; `pickerPrimaryLabel`
  (`apps/files/src/files_window_picker.cpp:164-168`) returns it as is (used at `files_window.cpp:1264` and
  `files_window_picker.cpp:408`). Parse it once in picker_portal.cpp.
- A8 pane: the count is `apps/files/src/details_pane.cpp:100-102` (every directory entry), shown at :238; the name's
  2-line limit is :227-228.

## Batch B
- Ready: the Shelf (hold files across apps, drag recent files out) and text previews in the details pane, the Open
  dialog and Quick Look, in `shelf/README.md` with its mockup.
- Ready: B2 below, Super+E opens a floating Files window.

### B2. Super+E opens Files floating (maintainer, 2026-12-12)
The maintainer: "Super+E to open Files floating ... but don't force Photos or Player to float". For a press while
Files is already open, the maintainer picked "a new floating window each time" (as Win+E does), over "focus the open
one" and "toggle one floating window".

**What already works (no change):**
- Opening a photo or video in Files launches the default app from mimeapps and Files keeps its view
  (`apps/files/src/files_window.cpp:385-391`).
- Photos and Player have no float rule since 54d04aec2.
- Mod+E runs `shell:default-app-open files` (`compositor/examples/config.toml:164`), so it opens whatever file
  manager is set in Settings > Default Apps.

**What to build:**
- Only the launch from Mod+E floats. Files opened from the dock, the launcher or a folder link tiles as today. No
  window rule by app id: a rule would float every Files window.
- **Mechanism.** The compositor already records per-launch placement on the activation token (`ActivationTokenWatch`,
  `compositor/src/server/server.h:933`: workspace, output, scratchpad; set in `trackActivationToken`,
  `compositor/src/server/server_events_toplevels.cpp:600`; consumed at first map through `View::consumeLaunchActivation`).
  - Add floating as one more launch placement.
  - The keybind takes it as an option (for example `{ action = "shell:default-app-open files", float = true }`).
  - The compositor issues the token for that key press with floating set and hands it to the shell action. The shell
    launches with that `XDG_ACTIVATION_TOKEN`. The window floats on its first map.
  - A token that expires unused floats nothing.
  - Any app set as the file manager gets the same behaviour, because the placement rides on the launch, not on the
    app.
- **Placement and size.**
  - The window is centred on the output under the pointer.
  - Size: the window's saved floating size if it has one, else Files' first size from A10 (60% x 70% of the work
    area, clamped).
  - A second press opens another window, offset by 32 down and right so it does not hide the first exactly.
- **Not changed:** Super+E on the lock screen does nothing; in the overview it closes the overview first, like other
  app launches.
- **Check:**
  - harness check: Mod+E maps a floating Files at the output centre; launching Files from the dock in the same
    session tiles;
  - unit test on the token placement: expired or consumed tokens float nothing.
- Waiting: the file dialog opening in Home. The app's own remembered folder exists, but a caller's `current_folder`
  wins; it waits for a recorded real call to decide the rule.
