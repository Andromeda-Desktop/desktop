# Brief: Terminal UX, batch A (sidebar search, Preferences, scrollback, close prompt)

For an agent working in this repo. Written 2026-12-13. Read `docs/briefs/rules.txt` first (the repo rules; they
win). The maintainer asked for a UX pass on the existing apps; this is the Terminal's (`apps/terminal`,
`libdesk-term`). The design is chosen and built: sidebar + grid ("D", 2026-11-15), split view A, Preferences
"Inspector" A (2026-11-16), workspaces foot bar C2 (2026-11-18). Tabs, splits, moves between windows and reopen were
audited and fixed on 2026-11-26, so they are not repeated here. Each item below is a gap against that design or a
plain bug in the installed Terminal (`/usr/bin/andromeda-terminal`, installed 2026-12-12). None needs a new design
choice.

How the walkthrough ran: a headless session at 1280x720, dark theme, a clean home (default settings), bash.
`scripts/term-audit.sh` with `CASE=first | find | paste | menu | close | sessions | prefs | misc | redo | finish`
replays it. It needs `compositor/build-debug` (pointer-client), writes to `./artifacts/`, and takes
`TERMINAL_APP=` and `ANDROMEDA=` to run a build instead of the installed binaries.

What already works and needs nothing: session row states (running, `exit 1 · sleep 12; false`, a seen success
gives line 2 back to the title as designed), the block captions (`exit 1 · 0.0 s`), find (`1 of 11`, next, `No
matches`, Escape), paste (bracketed paste in bash, the confirm only without it, as designed), the grid and row
menus, close of a running session asks, the command palette, hiding the sidebar, larger text, copy last output, the
agent session, browse files, Preferences with the live sample, a broken `terminal.toml` shown as a banner with
Show file in both windows.

Order: A1, then A2-A4 in any order. One commit per item, each with its check.

## A1. Sidebar search: Escape leaves a hidden filter that hides the shown session
Ctrl+Shift+K, type `src`, Escape. The field still says `src` and the list keeps only the matching row, so the
session shown in the grid (`/etc`) has no row (`shots/filter-hides-shown.png`). Sessions opened after that do
appear although none matches `src`, so the list is neither filtered nor whole (`shots/filter-new-sessions.png`:
`src` in the field, one match and seven `~` rows).
Causes: Escape only moves focus to the grid and keeps `m_filter` (`apps/terminal/src/terminal_window.cpp:224-230`);
rows added in place (`terminal_window.cpp:1072`) are never passed through `applyFilter()`, which runs only on a full
rebuild (`:316`) and on a keystroke (`:2103`).
- Fix: the search is a way to reach a session, not a saved view. Escape clears the filter and returns focus to the
  grid; Enter opens the first match, clears the filter and returns focus (`openFirstMatch`). While the filter has
  text, a row added in place goes through the same `matches()` check as the others.
  Rejected: keeping the filter after Escape and only forcing the shown session's row visible (the list would still
  hide sessions behind a filter the user no longer sees as active).
- Check: a model or unit test on the sidebar rows: filter `src`, add a session, its row is hidden; Escape, every
  row is visible. Screenshot: the `sessions` case shows all rows after Escape.

## A2. Preferences: typing does not search
Ctrl+, opens Preferences; typing `font` right away goes nowhere (`shots/prefs-typing-lost.png`: field empty). Only
Ctrl+F focuses the search field (`apps/terminal/src/prefs_window.cpp:174-183`). In the Inspector design the
settings are "one searchable column", and the window has no other text input.
- Fix: a printable key typed while no text field has focus goes to the search field and starts the search
  (type-to-search); arrows, Tab, Escape and shortcuts keep their meaning.
  Rejected: focusing the field on open (a blinking caret beside the live sample on every open, for a window most
  people open to click a theme).
- Check: the `redo` case's `prefs-type` shot shows `font` in the field and the matching rows only.

## A3. Show scrollback opens an unnamed pager that shows a temp path
Ctrl+Shift+H (or the row menu) opens a new session with no name, running `less` on the copied text, and the pager's
status line shows `/tmp/dsk.…/andromeda-scrollback-A3hR1n (END)` (`shots/scrollback-pager.png`). Nothing says which
session it is the scrollback of or how to leave; Escape does nothing, only `q` closes it.
Code: `TerminalWindow::showScrollback`, `terminal_window.cpp:1599-1626`.
- Fix: the new session is named `Scrollback · <session name>`. When `$PAGER` is unset (the default `less +G`),
  less gets a prompt `-Ps` with that name and `q closes` instead of the file path, and
  `--lesskey-content` binds Escape to quit (less 643+; the system has 710). A set `$PAGER` is used as is.
- Check: the `redo` case's `scrollback` shot shows the named row and the new prompt; Escape returns to the session.

## A4. The close prompt does not say what will stop
`shots/close-running.png`: "Close this session? A command is still running. Closing stops it." The session row
already knows the command (`running · sleep 300`, `vim -u NONE notes.txt`).
- Fix: the body names it: "`sleep 300` is still running. Closing stops it." (the command as on the row, cut at the
  end past one line). The window-close prompt was not walked; if it has the same generic text, name the commands
  there too (up to three, then "and N more").
- Check: the `close` case's shots.

## Not checked here
Light theme, the narrow-window icon rail (covered 2026-11-26), long-command notifications (the headless session
has no notification server; the row's `exit 1` state was checked), SSH and container sessions, the right-click on a
link in the grid (the hover card on a path was seen; the menu code at `terminal_window.cpp:1436-1448`).
