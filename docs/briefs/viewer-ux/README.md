# Brief: Viewer UX, batch A (fixes against the chosen design)

For an agent working in this repo. Written 2026-12-13. Read `docs/briefs/rules.txt` first (the repo rules; they
win). The maintainer asked for a UX pass on the existing apps; this is the Viewer's. The design is already chosen:
chrome v2 "C, terminal twin" (user pick 2026-11-16), copied here: spec `mockup/design-viewer.txt` (its "Chrome v2"
section wins over the older toolbar layout below it), mockup `mockup/concept-c.html` (`#state=browse|collapsed|
edited|noresults|loading|empty|error|locked|immersive|dark`, `#data=worst`), its renders in `mockup/states/`. The
spec says rules live in DESIGN.md "Viewer (user pick C)"; no such section exists in DESIGN.md, so the spec and the
mockup are the reference.

Everything here is a gap between the installed Viewer (`/usr/bin/andromeda-viewer`, installed 2026-12-12) and that
design, or a bug. None needs a new design choice, except where a note says to ask.

How the walkthrough ran: a headless session at 1280x720 (the mockup's size), dark theme, no shell (black behind the
window). Sample files: a 12-page report with and without a nested outline, a password-locked PDF (ghostscript,
user password `secret`), random bytes named `.pdf`, a 400-page PDF, a folder of five photos, a 90-character file
name. Scripts in `scripts/`: `viewer-audit.sh` (states), `viewer-audit2.sh` (outline, two documents, image hover
and zoom), `viewer-crash.sh` (A1), `viewer-multi.sh` (A9-A15), `viewer-edit.sh` (A16-A18). They need `compositor/build-debug` (pointer-client),
write to `./artifacts/`, and take `VIEWER=` and `ANDROMEDA=` to run a build instead of the installed binaries.

What already matches the design: the empty state's text and caption "Viewer"; Documents-only sidebar for error and
locked; search in the sidebar with Pages / Outline / Results, the "3 of 17" count line, snippet rows with
"Page N", the current hit as a raised row, Return to the next hit; "No results" with the view left still; Esc
closes search and goes back to the earlier tab; F9 hides the sidebar and puts a search button in the header;
F11 fills the window with the page.

## Fixes, ranked by what the user loses

Each fix lands with the check named in it; a check must fail with the fix reverted.

### A1. A 400-page PDF crashes the Viewer about half the time
**Done 2026-12-13, on main in bfc518d6d (PR #79): do not build this item.** Cause: `Box` (libdesk-ui) kept a raw
pointer to its own background rect; the Viewer's `fillMarks` empties each page's mark layer, a `ui::box`, of every
child, so the next palette change wrote into the freed rect. Box now forgets the rect when it is removed and rebuilds
it. The lead below was not the cause.

Installed build: segfault in 2 of 5 opens of a 400-page PDF alone, and 3 of 6 when it opens as a second tab (any
outline or none). A 12-page PDF never crashed (10 runs). Stack (coredumpctl): `SEGV_MAPERR` in
`RenderContext::renderScene` walking the node tree (libandromeda-desk), from `Surface::drainPendingRenders`, right
after the rebuild that adds the new document; the stack is 15 frames, so a dangling node, not a deep recursion.
The same script against a debug build of the branch term-bugs (since 2026-12-11 its Viewer and libdesk-app
changed only for Terminal splits and launch tokens) did not crash in 10 runs: either fixed since, or the
slower build hides the race. Reproduce on main's release build first.
- Lead, not a cause: the thumbnail sidebar keeps a node and a texture per page (`m_thumbImages`, `m_thumbFrames`
  in `apps/viewer/src/viewer_window.cpp`, reset in `forgetSidebar`), and pages fill in asynchronously from the
  helper; a callback that writes through a pointer from before the rebuild would match.
- Check: `CASE=alone viewer-crash.sh` passes 20 times in a row on the release build; if the cause is in
  libdesk-app, a unit test there that rebuilds while a deferred fill is pending.

### A2. A password-protected PDF cannot be opened at all
`shots/locked-now.png` vs `shots/locked-mockup.png`: the Viewer says "This file cannot be opened." The design has a
lock symbol, "This document is locked", "Type the password to open <name>.", a password field with Unlock, and
"Wrong password" under the field on a wrong try. Nothing in `andromeda-preview`
or `apps/viewer` handles a password today.
- Fix: the helper reports "needs a password" as its own open result (poppler's encrypted error) and takes a
  password on open; the Viewer shows the locked state from the mockup and retries with the typed password. The
  password is never logged or kept after the document opens. Same states in Preview (Quick Look) if it opens
  PDFs through the same helper: ask the maintainer whether Preview gets the field or only says "Locked; open in
  Viewer".
- Check: a helper test (locked fixture: wrong password, right password) and an E2E shot of the locked state.

### A3. Images cannot be zoomed
`shots/image-now.png`: a photo always fits the window. Ctrl+= changed no pixel; there are no zoom controls in the
header, and the code has no pinch or Ctrl+scroll for images. `ViewerWindow::zoomTo` returns for anything but a PDF
(`viewer_window.cpp:1260`), and the image is a fixed `ImageFit::Contain` node (`viewer_window.cpp:1480`). The spec
gives images the same zoom group as PDFs (out / percent, click = fit / in), Ctrl+scroll and pinch, and
the zoom keys PDFs already use; a zoomed image pans by drag and scroll.
- Check: a unit or harness check that Ctrl+= on an image scales it about the pointer and Ctrl+0 fits it again.

### A4. No previous / next arrows for a photo folder
The spec: `[<] [>]` at the canvas edges on hover for images. Hovering either edge shows nothing (no arrow exists in
the code); Left/Right keys do step the folder ("3 of 5" -> "4 of 5"). A mouse-only user cannot find the next photo.
- Fix: the two arrows from the mockup, shown while the pointer is over the canvas, hidden at the first/last image,
  fading on `spring.fade`. Also translate "3 of 5" (`viewer_window.cpp:1514`, a bare `std::format`).

### A5. The zoom readout shows the zoom of the layout before
`shots/zoom-readout-sidebar-hidden.png`: after F9 hides the sidebar the page is redrawn to fit at 174% (measured: the
page is 1036 px wide, 595 pt x 1.74) while the readout still says 135%. `shots/zoom-readout-after-fullscreen.png`:
after F11 and Esc the page is back at 135% (804 px) and the readout says 174%. Any width change does it. Zoom in/out
after that steps from the wrong number.
- Cause not found. `build()` sets the fit width before the caption on purpose (`viewer_window.cpp:1463-1465`), yet
  the readout lags by one layout: trace the resize path (sidebar toggle, fullscreen) for a caption built before the
  new content width is known.
- Fix: one owner for the shown zoom; the readout reads the model after the fit, on every layout.
- Check: a unit test or harness check that hides the sidebar and reads the readout equal to the drawn scale.

### A6. A broken file gives no reason
`shots/error-now.png` vs `shots/error-mockup.png`: "This file cannot be opened." and nothing else. The design adds the
helper's reason under it ("The file is not a PDF or it is damaged (xref table not found).") so the user can tell a
damaged download from an unsupported type. `ViewerWindow::fail` takes a reason but the PDF path passes only the
generic line.
- Fix: the helper's open error maps to a short translated reason (not a PDF, damaged, unsupported encryption, no
  permission, file gone); the raw detail goes in parentheses as in the mockup.

### A7. A long file name loses its end
`shots/long-name.png`: "a-very-long-file-name-for-the-quarter…" hides the version and the extension, the part that
tells two drafts apart. The spec says the title ellipsizes in the middle. The header title is libdesk-app's
(`libdesk-app/src/app/app_window.cpp:1708`, `TextEllipsize::End`), and rulebook 9.12 says titles end-ellipsize, so
this is a shared-component change: add a title ellipsize option to the window config, Middle for apps whose title is
a file name (Viewer, Text Editor, Preview), End stays the default. Ask the maintainer before changing the rulebook.

### A8. Empty state button is not the primary action
`shots/empty-now.png` vs `shots/empty-mockup.png`: "Open…" is a neutral button; the mockup has it as the accent
(primary) button, the one thing to do on that screen.

## Opening several files (batch A, part 2)

Walkthrough: `viewer-multi.sh` with `CASE=cli` (five PDFs in one launch), `files` (five launches at once, as Files
sends a multi-selection), `dup` (one file three times, then once more), `mixed` (two PDFs and three photos),
`state` (page, search and close across two documents). Shots in `shots/multi-*.png`.

### A9. The same file opens again as another tab
`shots/multi-dup.png`: opening one PDF three times gives three identical "Q3 performance review.pdf" rows; opening
it again from outside adds a fourth. Preview, Papers and browsers' "switch to tab" bring the open copy forward.
- Fix: `ViewerTabs::add` (`apps/viewer/src/viewer_tabs.cpp:160`) focuses the tab that already shows that file
  (same file on disk: compare device and inode, so a symlink or `./x` vs `/abs/x` match), in any window of the
  app (`ViewerApp::open`, `viewer_app.cpp:181` picks the window first). A file with unsaved edits is focused too,
  never reloaded.
- Check: a unit test on the tab set or ViewerApp: open A, B, A -> two tabs, A focused.

### A10. A multi-selection from Files arrives in random order
`shots/multi-files.png`: five files selected in Files and opened land as "handbook-v7, invoice-0412, Q3 performance
review, ..." with whichever arrived last on screen. Files launches every selected file on its own, each with its
own activation token (`apps/files/src/files_window.cpp:4024-4031`), so five single-instance forwards race.
- Fix: Files groups the selection by its default app and launches each app once with all its URIs, in the
  selection's order (`app_launch::launchUris` already takes a list), so one token and one forward carry them.
  Every other opener of several files (Open With, a drop on the dock) goes through the same grouping.
- Which document shows after several open at once: A14 (the first). Today the last one shows
  (`shots/multi-cli.png`, "handbook-v7.pdf" of five).
- Check: E2E or harness: open five selected PDFs from Files; the Documents rows read in selection order.

### A11. Past four documents the list reorders itself
`shots/multi-cli.png`: with five documents and the last one open, the group shows "Q3 performance review",
"lease-2026-signed", "handbook-v7" and "2 more": the open one took the third slot, and the two between it and the
others are hidden, so the rows are no longer in tab order and the row under the pointer changes as you switch
(`viewer_tabs.cpp:531-535`). The mockup only drew the open document in the first row.
- Fix: the cut keeps tab order: three consecutive rows that contain the open one, "N more" for the rest (a click
  shows all, as now). Ctrl+Tab moves through every document.

### A12. A document can only be closed by opening it first
No close button on a Documents row, and its right-click menu has only "Split" / "Leave split"
(`viewer_tabs.cpp:391-393`). To close the third of five documents you switch to it and press Ctrl+W.
- Fix: a close button on the row on hover (and on the open row always), middle-click closes, and the row menu
  gets "Close" and "Close Others". Unsaved edits ask first, as Ctrl+W does (`closeActive`).

### A13. Search starts from page 1, not from where you are
`shots/multi-search-from-page4.png`: on page 4, searching "latency" jumps back to the first match on page 1
("1 of 32"). Preview, Papers and browsers start at the first match at or after the current position, so the
user keeps their place.
- Fix: the current hit after a new query is the first one at or after the top of the visible page; the count
  still covers the whole document.
- Check: unit test on the hit selection: hits on pages 1, 4, 6, viewing page 4 -> current is the page-4 hit.

What already works: each document keeps its own search and results when you switch away and back; closing the
open document shows the one before it.

### A14. Several files opened at once show the first of them (maintainer pick 2026-12-13)
Over "last opened" (today's rule). The documents keep the selection's order as rows and the first one is on screen;
with one launch per app (A10) that is the first URI of the launch. Opening one more file later still shows that
file.

### A15. Photos opened together are one set (maintainer pick 2026-12-13)
Over "one row each" (today, `shots/multi-mixed.png`: each photo is a row and each row also steps the whole folder,
so the same photo is reachable two ways). Photos opened in one launch form one Documents row; Left/Right and the
A4 arrows step through just those photos, "2 of 3" counts the set, and the row is named for the photo shown. A
single photo opened alone still steps through its folder, as today. PDFs in the same launch stay one row each.
- Check: unit test on the open grouping: (pdf, jpg, pdf, jpg, jpg) -> rows pdf, pdf, set of three photos, first
  row shown.

## Selection, annotations and split panes (batch A, part 3)

Walkthrough: `scripts/viewer-edit.sh` with `CASE=select`, `annotate`, `sign`, `split`.

What already works: drag, double-click (word), triple-click (line) and Ctrl+A select text, and Ctrl+C copies it
(checked with wl-paste); Highlight, Note (field beside the pin, "Return adds · Esc cancels"), Draw and Ctrl+Z; the
title shows "Edited" as in the mockup; Ctrl+W with edits asks "Save changes to "report.pdf"?" with Save / Don't
Save / Cancel; Ctrl+S writes the file and clears "Edited"; a Documents row dragged onto the page shows the half it
will take (`shots/split-row-drag.png`) and drops into a split; Ctrl+W closes the focused pane.

### A16. Right-click on the page does nothing
`shots/page-right-click.png`: right-click on selected text shows no menu. Every reader offers one there (Preview,
Papers, browsers): the user who selected text with the mouse expects Copy under the pointer.
- Fix: a page context menu at the pointer (placement as in the Files brief A1): with a selection, Copy, Highlight,
  Search for "<selection>" (fills the sidebar search); without one, Select All. Entries reuse the existing commands (`edit.copy`, `edit.find`, the tool setters) so the
  shortcuts show beside them.

### A17. The signature pad draws dots, and saves something else
`shots/sign-pad-dots.png`: a stroke drawn at normal hand speed shows as separate dots (one 3 px box per pointer
event, `apps/viewer/src/viewer_window.cpp:2522-2528`); only very slow strokes look solid. The saved signature joins
the points with lines (`annotations.cpp:150-154`), so the user approves a picture that differs from what is placed.
Each pointer move also rebuilds the whole window with one node per point (`viewer_window.cpp:2544`, up to 4096 per
stroke).
- Fix: the pad draws its strokes as joined, rounded lines with the same width and smoothing as the saved PNG, in
  one node that redraws on motion (no window rebuild); the pad preview and `saveSignature` share one stroke path.
- Check: a unit test that the preview and the saved PNG cover the same pixels for a three-point stroke.

### A18. In a split, the focused pane's name shrinks to one letter
`shots/split-name-squeezed.png`: the focused pane's header reads "r…" while the page box, "/ 6", the zoom group,
the tool button and share keep their full width (the tools already fold into one button in a split,
`buildCaption`). The name is what tells the two panes apart.
- Fix: in a narrow pane header the name keeps at least about 12 characters (middle ellipsis, A7) and the controls
  give way first: the zoom group folds into its percent button (a click opens zoom out / fit / in), then share moves
  into the pane's menu.

## Not checked here
Loading (the 400-page file opened in under 50 ms, so the page placeholders never showed), the dark mockup's
Results-above-Documents order, Ctrl+click on a Documents row to split (the walkthrough's click missed the row),
reading a note after it is added (the pin sits over the text where it was placed).
