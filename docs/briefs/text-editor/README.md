# Brief: Andromeda Text Editor (D8), and a better UI/UX than the first mockup

For an agent working in this repo. Written 2026-12-12. Read the root `CLAUDE.md` and module `AGENTS.md` files
first; their rules win. The user picked this app on 2026-12-12 to replace GNOME Text Editor as the default for
text. Calculator and Clock / Calendar come later (`docs/briefs/system-apps/README.md` §C).

## Goal
A first-party text and code editor on libdesk-ui, opened from Files, Terminal and the launcher, that looks and
behaves like part of Andromeda, never loses an edit, and stays fast on large files. Scope and engine plan:
`docs/apps.md` §6 (steps P9 text engine, P10 app).

## What exists
- Direction A "Calm" (user, 2026-11-08): GNOME Text Editor / TextEdit shape: tabs in the header, floating status
  chip, capsule find bar, Markdown preview split, recovery banner; files over 100 MB read-only by chunks.
- Mockup round 2026-11-29 (user picked `A · Viewer Twin`, `F1` floating Find/Replace capsule, `M1` auto-hiding
  metadata chip): `docs/briefs/text-editor/page.html` (+ `data.js`, `wireframes.html`, `FRAME.txt`, renders in
  `shots/`). Open item from that round: remove the `.side` `border-right` seam at the `.doc-card` corner.
- No code yet. libdesk-ui has no multi-line text engine (piece table, line layout with shaping, selection, undo,
  text-input-v3 preedit, a11y text interfaces).

## Improve the UI/UX (user, 2026-12-12: "add to improve the UI UX for text editor")
The 11-29 mockup is a start, not the final design. Do a new `/ui-design`-style round on it, show the user, and
let them pick before code. Problems seen in its renders (`shots/page-top.png`):
1. The code canvas uses a proportional serif. Code and plain text use the mono token (`font.mono` in
   `protocol/design-tokens.toml`); prose (Markdown) may offer the UI font as a per-file choice.
2. Two document lists compete: "Open & Drafts" plus Folder / Outline / Search tabs stacked in one sidebar, against
   the picked direction's "tabs in the header". Pick one model for open documents (header tabs, or the sidebar
   list), and keep the sidebar for the folder / outline / search, collapsible.
3. Dirty state is a small dot on the list row and a "Draft · Autosaved" pill. Make saved, unsaved-but-safe
   (autosaved draft) and read-only clear at a glance in the title and the tab, without a modal.
4. The find capsule covers the top-right of the text. It must never hide the match it jumps to; scroll the match
   clear of it. Replace, regex, case and word modes stay in the capsule; "replace in all open files" and "in
   folder" go to the sidebar's Search.
5. The status chip (Ln/Col, language, indent, encoding, line ending) floats over the last lines. Each part should
   be clickable to change it (language, indent, encoding, line ending) and must not cover the caret.
6. Wide windows show an empty right half: decide on a readable max line width for prose and soft wrap, and what
   fills the space (Markdown preview split, minimap or nothing).
7. Missing states to design: empty window (recent files, New, Open), quick open (Ctrl+P: files, `@` symbols,
   `:` line), command palette (Ctrl+Shift+P), recovery after a crash, file changed on disk, external delete, large
   file chunk bar, permission denied with "Edit as administrator", a split of two views, and the 760 px width.
8. Keyboard-first: every command lives in the app's command table (menu, shortcuts, launcher actions, a11y),
   standard shortcuts (`.agent` keybind rules apply: Ctrl+S, Ctrl+Shift+S, Ctrl+W, Ctrl+Tab, Ctrl+F, Ctrl+H,
   Ctrl+G, Ctrl+/, Alt+Up/Down move line, multi-cursor with Ctrl+D).
9. Never ask "Save before closing?" for drafts: unsaved buffers persist as drafts and come back on the next start
   (GNOME Text Editor drafts, Sublime hot exit). Ask only for files whose save would overwrite a newer disk copy.

References for workflow (shape only; the look comes from `docs/design/rulebook.md` and tokens): GNOME Text
Editor (drafts, session restore), Sublime Text (Goto Anything, hot exit, large files), Kate (split views,
sessions, folder search), macOS TextEdit (calm canvas), Zed (fast quick open).

## Rules that apply
- UI work order: mockup, spec, build, then a 1:1 screenshot compare with the mockup crop before commit.
- Every mockup passes `just design-check`; gaps go in `docs/design/deviations.md`.
- UI values come only from `protocol/glass_material.h` and `protocol/design-tokens.toml`; it must work at any
  `ui_scale` and `corner_radius_scale`.
- The app spec has a `Perf:` block before code (worst-case data, rulebook §16): typing latency on a 1 MB file, open
  time and memory for a 100 MB and a 2 GB file, syntax highlight time per keystroke. No per-frame work while idle.
- Starts through the `andromeda-appd` zygote with a normal start as fallback; apps use only libdesk-app,
  preview and D-Bus API.
- The text engine (P9) is shared: Settings fields, the launcher's long fields and Viewer PDF forms will use it, so
  it lives in libdesk-ui with unit tests, not in the app.
- Linux-only calls stay in the platform layer (libdesk-ui cross-compiles for macOS: `just macos-check`).

## Steps
1. Design round: fix the problems above in a new mockup (keep the picked shape unless the user picks another);
   user picks. Then the spec with the `Perf:` block.
2. P9 text engine in libdesk-ui: piece table, line layout with shaping, selection, undo, preedit, a11y text;
   unit tests; Pinyin preedit in a multi-line field.
3. P10 the app: open/save, drafts and recovery, find/replace, quick open, palette, tree-sitter colours, large
   files read-only by chunks, Markdown preview.
4. Default app for `text/plain` and code types in `session/applications/andromeda-mimeapps.list`.
5. Check: edit, autosave, kill the app, restart: the unsaved text comes back (docs/apps.md §8 P10).
