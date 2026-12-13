# Brief: Quick Look (Preview) UX, batch A

For an agent working in this repo. Written 2026-12-13. Read `docs/briefs/rules.txt` first (the repo rules; they
win). The maintainer asked for a UX pass on the existing apps; this is Quick Look: `andromeda-preview`, opened from
Files with Space (bus name `org.gnome.NautilusPreviewer`, the Sushi API). The reference is the Files design's
Quick Look rules, copied here:

- Keys: arrows walk, Space / Escape close, Enter opens with the default app and closes, F fullscreen, Ctrl+= /
  Ctrl+- / Ctrl+0 zoom, PgUp / PgDn pages (PDF), K play/pause (media), Left/Right in a video still walk files.
  Two-finger pinch zooms the preview.
- Walk rule: arrows walk the selection when 2+ items are selected, else the folder in view order. The footer
  "3 of 23" counts the walked set; the accessible description is "3 of 23".
- States: loading keeps the old preview (none: spinner 24 after 200 ms); unsupported or failed: "Can't preview this
  file" + icon 128, name, kind, size, "Open With…"; no permission: "No permission" (message only); title one line,
  middle ellipsis.

Not here: the window's first size (Files brief A4, `docs/briefs/files-ux/`) and text previews (Files batch B,
`docs/briefs/files-ux/shelf/`).

How the walkthrough ran: a headless session at 1280x720, dark theme, a clean home, the installed Files and Preview
(2026-12-12), one sample of each kind (landscape and portrait JPEG, 5-page PDF, H.264 clip, Ogg tone, Python, TTF,
folder, zip, random bytes, an unreadable file, Markdown, a broken JPEG). `scripts/ql-audit.sh` with
`CASE=kinds | walk | keys | multi` replays it; it needs `compositor/build-debug`, writes to `./artifacts/`, and
takes `FILES_APP=` / `PREVIEW_APP=` / `ANDROMEDA=` to run builds. The test bus has no service directories, so the
script starts the previewer itself.

What already works: image, PDF with its page strip and "Page 1 of 5", video with scrubber and K, audio with
waveform, code with line numbers and colours, font specimen, folder "4 items · 21 bytes" with its contents, the
spinner while a video loads, Enter opens the default app and closes, Space and Escape close, "Open With <app>" in
the header.

Order: A1 first (a plain bug), then A2-A4. One commit per item, each with its check.

## A1. Left and Up walk forward
In the walk case, Right six times goes photo, portrait, PDF, video, tone, script, font; then Left shows the zip that
comes after the font (`shots/left-walks-forward.png`, font then zip). Every arrow walks forward.
Cause: the preview sends GtkDirectionType values, all positive (Up 2, Down 3, Left 4, Right 5:
`andromeda-preview/src/preview_service.h:37-43`), and Files reads a value below 0 as back
(`apps/files/src/files_window.cpp:857-865`, `walk(direction < 0 ? -1 : 1)`).
- Fix: `QuickLookClient` (`libdesk-system/src/dbus/preview/quick_look_client.*`, the one owner of the Sushi
  protocol on the client side) turns the GTK direction into a step: Left and Up = -1, Right and Down = +1, other
  values ignored; Files walks by that step. Sushi itself sends the same values, so the client stays correct
  against either previewer.
- Check: a unit test on the client's mapping (4 and 2 give -1, 5 and 3 give +1); the walk case shows the script
  after Left.

## A2. Zoom, fullscreen and PDF page keys do nothing
On the PDF, PgDn, Ctrl+= and F leave it on page 1 at the same size (`shots/pdf-pgdn-no-change.png`). The key handler
knows only Escape, Space, K, Enter and the arrows (`andromeda-preview/src/preview_window.cpp:1665-1697`).
- Fix: PgUp / PgDn (and Home / End) move between PDF and office pages, as a click on the page strip does. Ctrl+= /
  Ctrl+- / Ctrl+0 and a pinch zoom images and pages around the pointer (keys: around the centre), with drag to pan
  when zoomed; walking to the next file resets the zoom. F toggles fullscreen on the preview window (Escape in
  fullscreen leaves fullscreen first, then closes). The footer hint and tooltips name the new keys only where they
  apply (PDF: "PgUp PgDn pages").
- Check: the keys case: after PgDn the header reads "Page 2 of 5"; after Ctrl+= the page is wider; after F the
  window covers the output.

## A3. No position in the footer
The footer reads "← → next file · Space closes" for every file (`shots/footer.png`); nothing says where you are in
the walk. The design asks for "3 of 23" over the walked set, and the same text as the accessible description.
The preview cannot count it: only Files knows the selection and the view order.
- Fix: the caller sends the position with each show. Add a method on our own interface beside the Sushi one, e.g.
  `dev.andromeda.Preview1.ShowFileAt(uri, handle, closeIfShown, index, total)`; Sushi callers keep using
  `ShowFile` and see no count. `QuickLookClient::show` takes an optional position and Files passes the cursor's
  index in the walked set (selection when 2+ are selected, else the folder in view order). The footer shows
  "3 of 23" with the arrows beside it; the hint moves to the arrow tooltips.
  Rejected: the preview listing the folder itself (it does not know the selection, the sort or the filter).
- Check: the walk case footer reads "1 of 13" on the photo, "2 of 13" after Right.

## A4. Unsupported, unreadable and broken files
- Random bytes (`shots/unsupported.png`): "No preview for “j-blob.bin”" and "No app is set to open this kind of
  file", no kind, no size, no way to pick an app.
- An unreadable file (`shots/no-permission.png`, mode 000): "This file cannot be previewed" and a button "Open With
  LibreOffice Writer", which cannot open it either.
- A broken JPEG (`shots/broken-image.png`): "This file cannot be previewed", no kind or size.
- Fix, one state view for all three as in the design: icon 128, name (middle ellipsis), kind and size on one line
  ("Binary file · 4 KB"), then:
  - unsupported or failed: "Can't preview this file" and "Open With…", which calls
    `org.freedesktop.portal.OpenURI.OpenFile` with `ask: true` (the portal shows the app chooser that Files serves,
    `apps/files/src/app_chooser_portal.cpp`), plus "Open With <app>" when a default exists;
  - no permission (EACCES on open, checked before decoding): "No permission", no open button.
- Check: the kinds case shots for j-blob, k-locked, m-broken.

## Not checked here
Archive listing (it comes from FileOps1, which the test bus does not run), audio playback (no audio device in the
headless session), the Grow / Return motion from the icon, walking inside a 2+ selection (the test selection covered
almost the whole folder), remote files, very long names.
