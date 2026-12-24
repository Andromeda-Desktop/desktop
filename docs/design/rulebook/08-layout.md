## 8. Layout and composition

- **Bar:** islands 32 high at the chrome gap (8) from the screen edge. Windows start at 8 + 32 + 8 = 48 from that edge.
- **Islands:** left (app + workspaces), center (rest pill, morphs), right (status + clock). Each island is its own
  glass capsule; no full-width bar.
- **Sheets under islands:** 8 below the island, aligned to the island's outer edge (right sheet: right edges equal).
- **Dock:** 8 from the bottom edge, centred. Windows end 8 above it when it is not set to hide.
- **Tiling:** 8 between windows and between a window and the screen, bar or dock. Maximize keeps the 8 gaps and the
  radius; fullscreen removes both.
- **Window content:** page padding 24; content column max 640 for forms (a Settings page of pieces is not one); beside a sidebar it starts one page padding right of the sidebar and spare width stays at the far end (user, 2026-11-19: a centred column left an empty band at the sidebar); without a sidebar it is centred; group gap 24.
- **Settings** (user, 2026-12-24: "the same design our all app uses", "not everything needs to be list"): the first
  screen shows every page at once in five columns under a picture each; a taller window gives its rows and gaps more
  air, never an empty foot. A page stands in one card r 16 inset 8 on the glass, beside a sidebar (w 240) that names
  every page and never moves; the first screen leads to it with a plain fade. The page is at most 960 wide and starts one page
  padding right of its card's edge. Its settings are pieces, not one list: a choice is a row of pictures (80 x 50), an
  amount a slider, an on or off thing one small piece, two to four side by side, 16 apart; lists are for devices and
  other things people add. The common settings come first, the rare ones further down the same page under More. Pages
  still made of rows keep their cards: one column up to 720, two once the window gives each at least 480.
- **Document apps** (Viewer, Terminal, Files) share one chrome: glass window, sidebar (w 240) on the glass, content
  in a card r 16 inset 8 under one 40 caption. The chrome above the content is one band; no title bar repeats the
  document name (user, 2026-11-16). Files keeps a second fixed band below it: the tab strip,
  which shows with one tab too, so opening a second never moves the files.
- **Sidebars never collapse for good:** each has a toggle in the caption (F9) and a key that reopens it into its main
  task (Ctrl+F opens the Viewer sidebar with focus in search).
- **Content that appears on input** (search results, filters) takes an existing slot and never pushes siblings: in a
  sidebar it becomes one more choice of the list switch; everything above the switch keeps its position.
- **Pane commands:** a command surface that acts on one pane (Terminal palette, Ctrl+Shift+P) docks to the bottom of
  that pane: a 40 line (r 8, inset 8), results card above it (r 12, p 4, rows 32 r 8, lens on the current row), list
  read upward; only that pane dims. A pane narrower than 400 docks the line to the window bottom at full width. Where one table holds
  a window's commands (Files), the palette covers the content and lists all of them; one that cannot run now is dimmed and says so.
- **The More menu ("…") is short:** up to six commands people open it for, then one submenu per group with something
  to run now. A menu past ten rows is a list to search: the palette, and the shortcut sheet on F1, hold the rest.
- **Settings More options:** rare rows sit in named clusters with an in-page index (Changed filter, changed dot,
  scroll tracking). Opening More shows only that view. At window width >= 1400: main sidebar + More; below it the
  main sidebar hides and the More index takes its place, with a back link on top.

