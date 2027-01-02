## 9. Components

Notation: h height, r radius, p padding (vertical / horizontal), g gap. "R5" etc. name the rule that gives a value.

### 9.1 Bar islands

| Part | Spec |
|---|---|
| island | h 32, capsule, bar glass (§5.2), E2; both ends 16 (`island.end_inset`), items 12 apart (`island.symbol_gap`), a symbol and its own word 8. All three count from what is drawn, not from a symbol's square: a Bluetooth rune fills half of it, the wireless fan nearly all. A symbol's place follows its usual state, so a change of state moves nothing; its hit area keeps the whole square and half of each gap (user, 2026-12-23) |
| left islands | launcher 18 (`component.bar.icon`, user, 2026-12-27) and the workspace track in the first; app icon 18, g 8 (R4), app name headline in the second, at most 200 wide with its ends |
| workspace track | dots: 7 round, gap 5; the current workspace is a 20 x 7 capsule in label_1, others label_3 (user, 2026-11-02; replaces the lens cells); at most seven show, the current one in the middle, and an end dot is 4 while more follow; beside the dock (§9.4) the track has one length |
| right island | status symbols 18, in one even row with no hairline; clock headline, tabular |
| ends | the left island starts with a launcher button; the right island ends with a Control Center button; a status symbol (Wi-Fi, Bluetooth) opens its own detail page (user, 2026-11-18) |
| bell with a count | h 13 capsule, accent, 700 9.5 on_accent, "99+" cap, on the bell's upper right corner: it starts 10.6 into the bell's box of 16 and 3.8 above it, and the bell gives way with a gap of 1. The bell keeps its place while the count has one or two digits (user, 2026-12-27) |
| typing language | short name (US, NP) as body text before the status symbols, only with two or more typing languages; a click opens a menu (§9.9) of their full names, the current one checked, and Keyboard Settings |
| center rest | up to 280 x 32 capsule, p 8, g 8, width hugs content; date state: at least 160 wide, date (footnote 500) centred; media state: no minimum width, art 20 circle at the leading edge inset 6 (R5: (32 - 20) / 2), song title (footnote, label_1, one line, ellipsis; it shrinks first when the pill reaches 280), waveform, then the time alone (the date's style, the user's 12/24 h format; a vertical bar's lane shows no time); then divider 1 x 12 separator, privacy dots 6 (camera success, mic warning), unread count caption after a bell symbol (label_2, gap 4: a bare number reads as a workspace); a change between states runs P7a (7.6); tap: the privacy dots open the privacy card (9.2), a resting status's glyph (warning) opens its sender's page, anywhere else opens the calendar |

### 9.2 Center island, expanded

| State | Spec |
|---|---|
| OSD | w 240 or more (hugs content), h 40 (`osd_height`), capsule; symbol 16 inset 12, g 12; level h 4 capsule, level in full ink on the bar's track; the level moves on snap and retargets with no jump when the value changes fast; value caption ("60%") with tabular digits, width reserved for "100%"; the OSD takes the island over a live activity for its 1.5 s and the activity face returns; the separate OSD card shows only on an output without a center island, with the same capsule, level and value |
| live activity | w 240 to 360 (content), h 56 or more on the 4 grid, capsule at 56 (r 28), p 8; lead round icon 40 accent (R5: (56 - 40) / 2 = 8); a call has the caller's first letter on fill_2 there, since a phone in a coloured circle reads as Answer, and says "Answer on <phone>" while it rings; when the phone lets this desktop answer, it says "Incoming call" and its buttons are Silence, Decline (danger) and Answer (success), Answer at the trailing end, g 12, title headline + status footnote (ellipsis at 360); optional progress h 4 capsule (accent on fill_2) under the status, text column width; buttons 40 round, g 8 at the trailing end (decline and end call danger). A call timer uses tabular digits, so the width does not jitter |
| banner | in the corner (§9.11); w 240 to 360 (content), h = 12 + text block + 12 rounded up to the 4 grid, min 56 (1-line body 72, 2-line body 88), r 24, p 12, notice glass (§5.2), E3; app icon 32, g 12; line 1 caption app name label_2 + time right; title headline; body footnote label_2, two lines at most; actions h 32 r 8 (primary capsule), g 8, 12 above; reply (the notification takes an inline reply): Reply turns the action row in place into a text field (§9.4, flex, placeholder "Reply") and a send button (primary circle 32, arrow up, off while blank), height unchanged; then a check (accent) and "Sent" (footnote label_2) in the row for `component.notification.sent_ms`, or an alert and "Couldn't send" that returns to the field |
| safe mode | the mark stays while it lasts: shield-check + "Safe mode" semibold, an island of its own before the last ones; in a full-width bar a cell on `fill_2` before the symbols (menu bar h 24, taskbar h 32 r 12); below 1400 wide the symbol alone. Its card, w 336: why, "Save a report" and "Try normal again", then "What is off" opens the plugins with a switch each. It opens by itself once after the start, with no button focused |
| live card | everything live in one card, in every layout: what runs first, one row each with all its buttons, then what was left and what is ahead. w 336, r of a panel, p 8; rows 48 on `fill_1` r 12, g 4, 12 before the second group; at most 8 rows. It opens at its source (the clock between the pills, or the places) from a press on a pill or place that says "+1", or from Super+B; Up and Down move between rows, Tab reaches the buttons, Enter opens the row, Escape closes |
| timer card | under the timers' pill, place or capsule (over it on a bottom bar), w 336, p 16, g 12: the next to end with a ring 48, its time (title_1) and when it ends, and Pause, +1 min and Stop; a row with a small ring for each further timer; "Next:" with today's next event, since the timer stands where the event would; then the keys. Space pauses, + gives a minute, Del stops, Esc closes. It closes with the last timer. The calendar has the same card without the last two rows |
| privacy | opened by a tap on the rest pill's privacy dots (target: the pill's full height over the dots, at least `size_control_s` wide; while the pointer rests there the hover face waits; the rest of the pill keeps its tap); w 360, h = 12 + rows + 12 on the 4 grid, r 24 (a 56 card is a capsule), p 12, g 8; up to 3 rows, one per app (Link: one per phone in remote control), screen before camera before microphone, the rest folded into "N more apps"; row h 32: round icon 32 in the dot's colour (screen danger, else accent) with symbol `island_icon` on_accent, g 12, name headline + what it uses footnote label_2 ("Link · Screen · Microphone"), one line each, ellipsis; Stop h 32 capsule, destructive, trailing, only where the desktop can end the capture (Link remote control, the shell recorder); closes on pointer leave, a tap on the card, or when nothing captures |
| media | w 240 to 360 (content), h 88 (12 + art 48 + 12 + progress 4 + 12), r 24, p 12; art 48 r 12 (R7: 24 - 12), g 12, title headline + artist footnote; controls 32 round, g 8; progress h 4 capsule full width, 12 above. Every expanded state changes size on morph / collapse and retargets without a jump when its content changes |

**Between live pills** (the clock pill of an islands bar on the top or bottom edge): one living centre (user, 2027-01-02).
The clock pill itself holds what happens and grows into it: every expanded state is this one pill, stretched on morph and
back on collapse, with its middle in place. The pills beside it glide along with its edge, 8 from it, while the row has
room for that; for a wider card they fade out and come back as it closes. At rest the pill says, with 8 between the
parts: the playing song as cover, title and moving waveform; a call "phone 04:12 | 14:20", a recording "dot 04:12 |
14:20", a shared screen "Sharing | 14:20"; what does not fit leaves. A new song takes its width on the same spring while
its title fades in. A level stretches the pill for its 1.5 s. By itself the pill opens only for a level, a ringing call or
a state the user must act on; else on a press, or on pointing for 150 ms, and it closes 300 ms after the pointer leaves.
No app of the dock in the bar folds behind "+N" because the pill is open. Notifications do not open here but in the
corner (§9.11). While the screen is shared the card names no caller.

### 9.3 Control center sheet

| Part | Spec |
|---|---|
| sheet | w 360, r 28, p 12, g 8, thick glass, E3; columns (360 - 24 - 8) / 2 = 164 |
| tile | 164 x 56, r 16 (R7: 28 - 12), p 12 / 12, glass_card + 0.5 px glass_card_edge, hover fill_2 (P3), press P2 |
| round icon | 40 circle, symbol 16 (a 56 cap or tile keeps R5 inset 8); off fill_2 label_1, on accent white; g 12 to text (R4) |
| tile text | headline label_1 + footnote label_2 (500 on glass), one line each, ellipsis; block 32 = 16 + 16 (R2: (56 - 32) / 2 = 12) |
| slider pill | full width x 48, capsule (r 24, concept C; follows no corner scale); track `slider_track` (black 6 % light, white 10 % dark), no edge; level `slider_fill` (smoked glass #141418 10 % light, user 2026-11-19: a white level vanishes over white glass; white 24 % dark) from the start edge, no knob; symbol 16 at inset 16 (R5 in a 48 rect: (48 - 16) / 2) in `on_slider_fill` (label_1 light, white 92 % dark); value footnote at inset 16 from the end: label_2 on the track, `on_slider_fill` where the fill passes under it |
| media card | full width x 72, r 16, p 8 (image-led card: R7 gives art r 8); art 56 r 8; g 12; text block; controls 32, g 8 |
| phone card | full width x 56, as a tile: round icon 40 accent, name + status; actions 32 round fill_2, g 8, inset 12 |
| page dots | a 16 high row, g 8 after the last card; dot 6 circle label_3, current 16 x 6 capsule label_1, g 6; dots on the bare desktop have a 1 px dark ring (shadow 50 %) |
| layout | Wi-Fi, Bluetooth / Focus, Dark Mode / brightness / volume / media / phone. A row hides when its device is absent; the sheet height follows (R2) |

### 9.4 Dock

| Part | Spec |
|---|---|
| dock | h 64, r 24, p 8, regular glass, E2; 8 from the bottom (R8) |
| app icon | 48, g 8 |
| launcher, trash | glyph 38 (launcher grain), ink, its cell is 38 long on the main axis (gaps equal the gaps between app icons) and centred across the 48 row, no tile; a custom launcher image keeps the 48 cell |
| focused app | lens 56 x 56 r 20 (R7: 24 - 4), behind the icon; no running dot (the lens says it) |
| running | dot 4 label_2, centred in the bottom padding (2 below the icon), apps that are open but not focused |
| app progress | bar 4 (§9.8) on the line of the running dot and in its place, half as long as the icon; the taskbar's is as wide as the icon and takes the running bar's line. It shows what the app reports for its icon (LauncherEntry) and the file jobs of Files, also under a pinned app that is not open; it leaves with the work or with the app, and moves nothing |
| separator | 1 x 32 separator, centred vertically, g 8 each side |
| badge | h 16 capsule, min w 16, p 0 / 4, danger, caption 600 white, "99+" cap; overhangs the icon by 4 up and right |
| tooltip | app name, 8 above the dock (§9.11) |
| held drag | whatever is dragged can rest on an app, here and in the taskbar: after 500 ms its window comes up and the drag goes on, so the drop lands inside it. More than one window: their pictures open as on a hover, and resting 500 ms on one brings it up. An app that is not open starts after 1 s, for files only. A drop on the icon still opens the files with the app |

**In the panel** (user, 2026-12-24). An islands bar along the bottom or the top can hold the dock as one of its pills, after
the workspaces, where the app's name stands otherwise. By itself it does so only at the bottom, from the dock's default
place, in a bar nobody rearranged; Settings (Dock, Place, In the bar) does it anywhere. A dock that stood beside a
bottom bar before this keeps its place.

| Part | Spec |
|---|---|
| pill | h 32; icon 22 in a place of 32, no gap, 5 more at both ends: 10 before the first icon, between two and after the last |
| app in use | lens 30 x 28 r 12 behind the icon; it travels to the next app (P1) |
| open here | bar 8 x 2 label_1, 2 from the pill's edge, under the app in use too |
| open on another workspace | dot 3 label_2 on the same line |
| app progress | bar 22 x 2 on that line, in place of the mark |
| badge | h 13, danger, 700 8, inside the place's top right corner |
| pointer | the dock's own motion, from the same code: the icon under it grows (the dock's magnification, at most to 32) and its neighbours less, and they move apart so the gaps stay even. The lens keeps round its icon as that grows and moves. The pill's ends go out with the icons, by up to half of the gap to the next pill (4): nothing beside the pill moves, the clock neither, and the icon under the pointer stays under it. An icon grows up from its lower edge and stands up to 5 out of the pill, as out of the dock, so its mark stays free. On open, and back on close; from there to the screen's edge the pointer is still on the pill. Off where the dock's magnification is off, and with reduced motion: then the fill (user, 2026-12-28) |
| press | the place to 0.96 (P2) |
| what changes | an app that opens grows into its place while the others and the pill make room on move; one that goes fades where it stood; a mark changes its shape and size on snap (user, 2026-12-28) |
| order | an app keeps its place while it is there, whatever opens, closes or changes workspace; a new one comes last |
| workspaces before it | the track is 56 long, the room of four dots, however many there are, so a workspace that comes or goes moves no icon: the current capsule fills what the others leave (56, 44, 32, 20 with one to four); past four, four show, whole dots, the current one second while more follow on both sides |
| right click | the app's own menus first (File, Edit and the rest, each a submenu), a separator, then the icon's rows: for every open app, of its window in front, else of the one the user had last. A pick there brings that window to the front first. An app that answers later than 300 ms gets its menus in the next opening: no row moves under the pointer |
| touch | held 450 ms, the icon opens the same menu; moved on from there it sorts, and the menu goes |
| no more room | the pill ends 8 before the pills beside the clock, whose room is kept also while they say nothing. The rest wait behind "+N" (600 12), in the last place. It takes the lens while the app in use is behind it and a red dot 6 when one of them has something unread; no icon trades places |
| "+N" card | role menu, 8 from the bar, over a bottom bar and under a top one; places of 72 x 80, at most 5 in a row: icon 40, name 12 under it, the same marks and badges. A press on the app opens it, the right button opens its menu |
| Trash | a 16 symbol before the Shelf; accent while a file is held over it |
| left out | size, hiding, launcher and stacks: the panel has its own |

