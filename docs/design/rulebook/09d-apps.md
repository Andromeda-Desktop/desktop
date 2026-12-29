### 9.17 App windows: the calm page

The design language for every Andromeda app (user, 2026-12-23). Reference: the Notes app in
`.agent/mockups/desktop-notes.html`, light in section 3 and dark in section 4. Shared parts keep their own sections
(§9.5 to §9.13); this section says how an app puts them together. Where it differs from an older app rule, this wins
for a new app and for an existing app from its own approved redesign on.

**What makes it this look**

1. **The content is the design.** One page of large, quiet type; the controls around it are nearly colourless.
2. **Columns, not boxes.** Places, items, page: flush columns with a 1 px separator. No card around a column, no
   toolbar band, no status bar.
3. **One line of controls.** Title, actions and window buttons share the top line of their own column.
4. **One accent job per column.** The current item, the one primary action, the marks the user made. Nothing else is
   accent.
5. **Colour belongs to the user.** Photos, notebook dots and marks carry colour. Amber (`warning`) means due or needs
   you, nothing else.
6. **Show the result beside the source.** When an app makes something that lives elsewhere (a desktop card, a print, a
   shared page), a small live preview sits next to the page.
7. **Every object looks the same everywhere.** A note is one object in the app, on the desktop, in capture and in a
   small window: same words, order, marks and time chip.

**Columns**

| Part | Spec |
|---|---|
| window | r 12, solid page plane, sidebar on thick glass (§9.7 sidebar); default 1280 x 804, least 480 x 400 |
| sidebar (places) | w 240; search capsule h 32 at inset 12; places with counts, group header, the user's groups with a 12 dot; rare places (Recently Deleted) alone at the bottom |
| sidebar selection | accent tint of §9.7; name label_1 600, symbol accent_text; never accent text on the tint (3.2:1 in light) |
| list (items) | w 280; plane one step from the page (`sidebar` solid, light #f7f7f9); title-2 at 20 / 16; the one "New" button is a 32 accent circle at the top end |
| list row | h 68, r 12, inset 8, g 4, p 12; title headline, one line of the content footnote label_2, time footnote label_2 tabular at the end; a picture shows as a 44 thumb r 8 at the end; selected = accent at 14 % (30 % dark) |
| page | the rest; top line 56 high: place and state footnote label_2 at the start, actions, then window buttons at the end |
| page column | text starts 56 from the page's edge (28 for marks in the margin), at most 640 wide, left-aligned |
| inspector | w 216 at the page's end, 32 from the edge, no separator: a live preview r 16, then its few options; hides below a page width of 720 |
| floating tools | capsule h 40, page plane, E3, on the page column's line, 20 from the bottom; symbols 16, g 20, at most 6; for making content only |

**Page type**

| Element | Spec |
|---|---|
| page title | large (28 / 36, 600) |
| section | title-2 (17 / 24, 600), 20 above, 8 below |
| reading text | reading (15 / 24, 400), §3 |
| list or check line | reading, rhythm 36; check circle 16 with its line starting 28 later; done = accent check, label_2, struck through |
| user's mark | bar 4 x 24 r 2 accent in the margin; hover shows it at 28 % with a tip that names the action |
| highlight | accent 22 % behind the words, r 4 |
| time chip | h 20, r 10, p 0 / 8, footnote 600 tabular; due today `warning` on its 14 % (18 % dark) tint, later fill_2 |
| pictures | r 12, g 8, page column width |
| empty line | "Write, or drop a file here" in label_3 |

**Overview page** (Key Points): cards in two columns, page padding 24, g 16; card r 16, p 20, fill_1, 1 px separator
outline; title-3 with the group's dot, count at the end, lines on a rhythm of 36; a segmented filter (§9.6) above.

**Small window** (kept on top): 304 x 392, one page without sidebar or list; the pin and "On top" in accent_text at the
top start, close at the end, title-1, then reading text.

**Behaviour**

| Case | Rule |
|---|---|
| narrow | below 960 the inspector goes, below 800 the sidebar is a strip of icons that opens over the content (§8, narrow windows; F9 or the sidebar button that then leads the list's header) and search moves over the list, below 616 list and page become one column with Back |
| rest | no visible save button and no saved message: content saves itself; the page line says "Edited 10:02" |
| keyboard | Up and Down in the list, Enter to the page, Escape back to the list, Ctrl+N new, Ctrl+F search |
| empty app | §9.13: one sentence and one button on the page; the list shows nothing |
| motion | selecting an item swaps the page at once; only the lens, sheets and the inspector move (§7.6) |

**Existing apps** move to this look one at a time, each with its own mockup and approval. What each keeps: Files its
views and split panes, Photos and Viewer the picture edge to edge, Player the artwork, Terminal its grid and Editor
its code page (mono, no reading type), Settings its cards.
