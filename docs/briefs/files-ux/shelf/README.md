# Brief: the Shelf (hold files across apps, drag recent files out) and text previews

Files UX batch B. The maintainer asked for it ("there is no quick file picker floating to drag and drop") and picked:
- **A + B** of the three directions in `shots/directions.png`, over C (a top-bar island). A is the drag shelf at the
  screen edge; B is the dock stacks.
- **Leaves on drop:** a file dragged out of the shelf leaves it, over "stays until cleared".
- **Keep across restarts:** held files survive logout and restart, over "start empty".

The mockup is `page.html` (open it in a browser from this folder); `shots/s00.png` to `s31.png` are its eight frames.
It passes `just design-check`.

**You may do better than the mockup.** The maintainer: "shelf can be designed better i feel but okkay lets brief astra
can improve where it feels ui ux and motion can be better". Keep the behaviour below and the rulebook. Improve the look,
the flow and the motion where you see a better way, and say what you changed and why in the PR, with before/after
shots. Change a rule only through `docs/design/deviations.md`.

## What the user can do
1. **Park files while dragging.** Start dragging any file, from any app. A shelf slides in at the side edge nearest the
   pointer (frame 1). Drop on it to park the file. The dock's Shelf stack takes the same drop.
2. **See what is parked.**
   - With the dock shown, parked files show on a Shelf stack at the dock's end, beside a Downloads item (frame 2): the
     top three fanned on a tray, photos in front, and an accent count.
   - With the dock hidden or off, they sit in a 64-wide pill 8 from the edge they were dropped on (frame 5). The pill
     can be dragged along that edge.
3. **Open the shelf.** Click the stack or the pill, or press **Super+.**, to open the panel (frames 3 and 6).
   - The Downloads dock item opens the same panel on its Downloads tab.
   - The panel has, from the top:
     - a tray of parked files, with a "3 files" chip that drags them all, a remove (×) on hover and a Clear button;
     - Recent / Downloads / Screenshots tabs;
     - a search field;
     - a 4-column grid grouped by day (Today, Yesterday, then dates);
     - "Show all in Files".
4. **Drag out.** Drag one tile or the "N files" chip into any app (frame 4).
   - On a successful drop the parked files leave the shelf. Alt at drop time keeps them.
   - A toast offers Undo for 5 s; Undo puts them back where they were.
   - Recent, Downloads and Screenshots tiles are never removed by a drag out.
5. **Keyboard.** Super+. opens the panel with focus on the first tile. Arrows move between tiles; Enter opens the
   file; Space opens Quick Look; Delete removes a parked file; Escape closes the panel.
   - Ctrl+C on a tile copies the file (as `text/uri-list`, the same as copying it in Files): the keyboard way to
     "drag out".
   - Ctrl+V into the open panel parks the files on the clipboard.
6. **Scroll while dragging.** Over the panel's grid or the parked tray, a drag held near the top or bottom edge scrolls
   it, faster nearer the edge. This is the same rule as Files.
7. **Text previews** (frames 7 and 7b). The Files details pane, the Open dialog's pane and Quick Look show text files
   as their content, not the kind icon:
   - Markdown rendered (headings, lists, emphasis; no images, no links followed);
   - CSV/TSV as a table: header row, number columns right-aligned with tabular digits, the first 6 to 8 rows, then a
     "+N more rows" line;
   - code with syntax colours from the terminal palette tokens: first 14 lines, no wrap, a 24 px end fade on long
     lines;
   - plain text as its first lines.
   - The preview ends on a whole line with a 24 px fade. Binary files, or text over the size cap, keep the kind icon.

## Behaviour details and edge cases (all required)
- **What a parked file is.**
  - A parked file is a reference (its path), never a copy.
  - A drop that carries no file (an image dragged out of a browser, a text snippet) is saved into
    `$XDG_DATA_HOME/andromeda/shelf/` under the name the source gave, or under its kind and time.
  - That saved copy is deleted 7 days after it leaves the shelf, not at once: an app the file was dropped into may read
    the path later.
- **Gone files.** A parked file that is moved or deleted disappears from the shelf at the next look: when the panel
  opens, at startup, or through the file watcher if the shell already has one for that path.
  - A move that stays on the same volume should follow the file, if the watcher owner reports renames. Otherwise the
    file disappears.
- **Persistence.** The parked list (paths, order, time parked) is saved in the shell's state. Load it on start and drop
  the missing files. Write it atomically, at most once per second, never on a UI frame.
- **Duplicates.** Dropping a file that is already parked moves it to the front; it does not add it twice.
- **Count.** At most 200 parked files. The 201st drop pushes out the oldest, with a toast naming it.
- **Leaves on drop.** Decide from the drag source's result (`wl_data_source` dnd_drop_performed + dnd_finished, and the
  chosen action):
  - copy or move, finished → remove the files (keep them if Alt was held at drop);
  - cancelled, or no target → keep them.
  - Never remove before the target has finished.
- **When the edge shelf shows.**
  - It shows only for drags that offer `text/uri-list` or image/text data, and only while the drag is over an output.
  - It leaves when the drag ends, with a short delay if the drag ended on it (the drop animation).
  - It never takes focus and never moves windows.
  - With two outputs, it shows on the output under the pointer.
- **Drag that starts on the shelf.** When the drag starts from the shelf panel itself, the edge drop shelf does not
  appear.
- **Locked session, fullscreen and gaming.**
  - The shelf and its shortcut do nothing while the session is locked.
  - In a fullscreen window, the edge shelf still appears on drag, because the user is dragging.
  - The pill hides while a fullscreen window is focused.
- **Scale.** Everything follows `ui_scale` and `corner_radius_scale`. A defect at one scale is a bug: check at 1, 1.5
  and 2.
- **Badge colour.** The count badge is accent, not the dock's danger red: red would read as an unread alert. Add this
  line to `docs/design/deviations.md` in the same PR.

## Motion (rulebook §7; improve freely)
- **Edge shelf in:** slides from its edge on the open curve and fades in.
- **Edge shelf out:** slides back on the close curve.
- **Armed:** the drop slot grows from 96 to 152 high under the drag (morph) and its fill brightens.
- **Drop:** the drag image shrinks into its tile position. The new tile settles with a small overshoot. The dock stack
  re-fans.
- **Panel:** grows from its source (the dock stack or the pill), as other popovers do (rulebook §7, "Source hand-off").
- **Drag out:** the tile lifts (scale 1.04, E3). On a finished drop, the tray closes the gap (collapse). On Undo, the
  files fly back to their places.
- **No idle work:** nothing animates while the shelf is at rest, and no timers run (rulebook: no per-frame work while
  idle).

## Owners (extend these; `just core-check` blocks copies)
- **Drag-start signal: new, the compositor tells the shell.**
  - The compositor knows when a client starts a data drag (`compositor/src/input/cursor_data_drag.cpp`). The shell
    does not.
  - Add one event pair to the shell-only protocol (`protocol/dsk-surface-v1.xml` or `desktop-unstable-v1.xml`,
    whichever already speaks to the shell): drag started (the offered mime types and the output) and drag ended.
  - Send it to the trusted shell client only. Never send other clients' mime lists to ordinary clients.
- **Shelf state and surfaces: new, one owner in the shell** (for example `shell/src/shell/shelf/`). It owns:
  - the parked list, its persistence and its file watching;
  - the edge shelf, the pill and the panel (layer surfaces);
  - the Super+. action.
  - The dock does not keep its own copy: the dock model asks the shelf for the top three and the count.
- **Dock:**
  - the Shelf stack and the Downloads item are new dock items (`shell/src/shell/dock/dock_model.cpp`);
  - drops on them go through `shell/src/shell/dock/dock_drop.h` (`localPaths` already parses `text/uri-list`).
- **Drag source:** reuse the existing system-drag path. `shell/src/shell/launcher/launcher_panel.h:396` drags
  `text/uri-list` with `libdesk-ui/src/wayland/drag_icon_surface.h`. The fanned multi-file drag image belongs in the
  drag icon owner, so Files can use it too.
- **Recent files:** `shell/src/launcher/files_provider.cpp` already parses `recently-used.xbel` on a worker, newest
  first, re-parsing only when the file changes. Share that one reader; do not parse it a second time.
- **Downloads and Screenshots:**
  - list them newest first through the file index (`andromeda-index`) when it runs, else a capped directory scan on a
    worker;
  - Screenshots is the folder the screenshot service saves to (`shell/src/capture/screenshot_service.cpp`, its
    `directory` option).
- **Thumbnails:** the existing preview and thumbnail service. Request only the tiles that are visible.
- **Edge scroll during a drag:** `FileBrowser::updateEdgeScroll` (`libdesk-ui/src/ui/files/file_browser.cpp:4740`).
  Move it into the toolkit's scroll view (`libdesk-ui/src/ui/controls/scroll_view.cpp`) as a drag-hover option, and
  have both Files and the shelf use it.
- **Shortcut:** Super+. is a default keybind (`compositor/src/config/keybind_parse.cpp`, `action_groups.cpp`) and
  shows on the Shortcuts settings page (`shell/src/shell/settings/settings_content_shortcuts.cpp`).
- **Text previews:**
  - Quick Look already reads text through the preview helper (`HelperKind::Text`,
    `andromeda-preview/src/preview_window.cpp:425-438`). Extend that helper to return the shaped preview (Markdown
    blocks, CSV cells, code tokens).
  - The details pane (`libdesk-ui/src/ui/files/details_pane.cpp`) and the Open dialog use the same helper, not a
    second parser. New parsing of untrusted input stays in the helper process.

## Perf (rulebook §16; worst case first)
- **Worst data:**
  - Downloads with 20,000 files;
  - `recently-used.xbel` with 5,000 entries;
  - 200 parked files;
  - 50 MB text and CSV files, a minified 5 MB one-line JSON;
  - a drag that crosses two outputs at 120 Hz.
- **Opening the panel:** the first frame within one frame budget from a warm list. List work runs on a worker and
  never on the UI thread. Load thumbnails only for visible tiles (16 at most at once).
- **Drag start:** the edge shelf's first frame within 2 frames of the drag start. The drag-start event is sent once per
  drag, not per pointer motion.
- **Text preview:** read at most 64 KB from the file head and stop at 14 lines or 8 rows. A single-line file is
  clipped by bytes. Never read a whole file.
- **At rest:** with the shelf holding files and the panel closed, 0 wakeups per second from the shelf.
- **Glass budget:** the edge shelf and the panel are glass surfaces. Measure with `tests/glass-live.sh` on the HD 520:
  own GPU p99 4.17 ms or less, 0 missed frames.
- Log the measurements in `.agent/PERF-AUDIT.md` (or the PR, if you have no `.agent`).

## Done when
- E2E (new):
  - drag a file from Files onto the edge shelf; switch to another window; drag it from the panel into a drop-target
    test client: the client gets the URI and the shelf is empty;
  - repeat with Alt held: the file is still parked;
  - cancel a drag: the file is still parked.
- E2E: park 3 files, restart the shell: the 3 are back. Delete one while it is parked: it is gone on the next open.
- E2E: hide the dock: the pill shows. Super+. opens the panel, and Escape closes it.
- E2E (extend `files_views`): the details pane shows a Markdown, a CSV and a code preview, and a binary file keeps its
  icon.
- `just design-check` passes on any mockup you change. A 1:1 screenshot compare of each frame with the mockup crop
  passes (`tools/ui-pair.sh`), at ui_scale 1 and 1.5, light and dark.
- Perf numbers above, measured and logged.
