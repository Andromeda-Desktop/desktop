### 9.5 Buttons

Shape follows emphasis (macOS Tahoe, WWDC25): small and regular buttons are rounded rectangles r 8; large buttons
and the one primary action of a view are capsules. A button on a capsule surface (island, OSD, live activity) is a
capsule or circle. In a system dialog footer (portal and permission sheets) every button is a capsule, so Cancel
matches the primary action. Values (fields, pop-ups) are rounded rectangles r 8.

| Size | h | Text inset (R5) | Symbol | Min width |
|---|---|---|---|---|
| small | 24 | 8 (footnote 500) | 12 | 48 |
| regular | 32 | 12 | 16 | 64 |
| large | 40 | 16 | 16 | 80 |

| Variant | Rest | Hover | Pressed |
|---|---|---|---|
| primary | accent, white headline | accent + white 8 % | accent + black 8 % |
| secondary | fill_2, label_1 body 500 | fill_3 | fill_3 + P2 |
| plain | none, label_1 | fill_1 | fill_2 |
| destructive | danger, white headline | danger + white 8 % | danger + black 8 % |
| icon button | square = h, circle; symbol per size | fill_1 | fill_2 |

Buttons in a row: g 8, primary last (trailing). One primary per surface.

### 9.6 Fields and value controls

| Control | Spec |
|---|---|
| text field | h 32, r 8, p 0 / 12 (R5), fill `view` + 1 px separator inset; placeholder label_3; focus ring (§11) |
| search field | h 32, r 8, symbol 16 at inset 8, g 8, text; keycap hint at the end inset 8; h 40 in the launcher with r 12 (R7: 28 - 16); at the top of a sidebar under a window corner: capsule r 16 (R7: 24 - 8; user, 2026-11-15) |
| popup button | as text field, chevron 12 at inset 12 from the end |
| segmented | h 32 capsule track fill_1, inset 2, segments h 28 capsule; text inset 12; equal widths; the current segment is the lens (P1) |
| tabs | strip h 40, r 12, p 4, fill_1; tabs h 32 r 8 (R7: 12 - 4), favicon 16 at inset 8 (R5), g 8, text end 12; the current tab is the lens |
| toggle | 40 x 24 capsule, knob 20 white E1, inset 2; off fill_2, on accent (P4) |
| checkbox | 16, r 4, 1 px label_3 border; on: accent fill, white check 12; mixed: white dash; label g 8 |
| radio | 16 circle, 1 px label_3 border; on: accent fill, white dot 6; label g 8 |
| slider (window) | track h 4 capsule fill_2, fill accent, knob 20 white E1; hit h 24; tick dots 4 label_3 |
| stepper | two icon buttons small (24) in one capsule track fill_1, divider 1 x 12 separator |

### 9.7 Lists, tables, grids

| Part | Spec |
|---|---|
| grouped card (window) | r 12, p 4, fill `card`, E0 |
| row | h 40 one-line / 56 two-line (compact 32 / 48); r 8 (R7: 12 - 4); p 0 / 12, so text sits 16 from the card edge |
| row content | leading symbol 16 g 8 or avatar 32 g 12 (R4); label body; secondary footnote label_2; trailing value body label_2, control, or chevron 12 label_3 |
| separator | 1 px separator from the text line (R6) to the card edge; hidden next to a hovered or selected row |
| section header | footnote 600 label_2 on the text line (R6), 8 above its card |
| section footer | footnote label_2 on the text line, 8 below its card |
| group gap | 24 (R3) |
| table header | h 32, footnote 500 label_2, sort chevron 12; 1 px separator below |
| table row | h 32 (compact) / 40; cell p 0 / 12; numbers tabular, right-aligned; selection = lens r 8, inset 4 |
| icon grid (launcher) | cell 96 x 112: icon 64 at 8 from the top, label footnote 1 line centred, end ellipsis, 8 below the icon; g 4; current cell (keyboard or pointer, one highlight) lifts its icon: scale 1.05 on spring.snap and a label_1 12 % halo of 16 (component.launcher.hover_*), no lens box; keyboard focus adds the accent ring; pin glyph only on the current cell (R7 in the launcher: 28 - 16) |
| thumbnail grid | tile r 12, g 8; selected: 2 px label_1 ring at 2 px gap + check badge 20 accent at inset 8 |
| sidebar | w 240, p 12 (top included), thick glass or `sidebar`; rows h 32, r 8, p 0 / 8, symbol 16 g 8; a list whose items have a live status uses two-line rows h 48 (name body, status line footnote label_2, status first, trailing time footnote tabular; a row with no status line centres its name on the symbol; user, 2026-11-15); group header caption 600 label_2, 16 above, 4 below, or only a gap of 12 where every name should show at once (Settings, user 2026-12-24; in a window too short for that its rows close up, to 24 at the least, and the gaps to 6); selected row = accent tint (24 % dark, 32 % light) with label_1 content, the same in Settings and the control center; search field 32 at the top, 8 below it |

### 9.8 Indicators

| Part | Spec |
|---|---|
| progress bar | h 4 capsule, track fill_2, fill accent; indeterminate: 30 % segment, 1.4 s linear loop |
| progress ring | 16 / 24 / 32, stroke 2 / 2.5 / 3, track fill_2, arc accent |
| spinner | 16 / 24 / 32 arc of 270 degrees, label_2, 0.8 s linear rotation |
| badge (count) | h 16 capsule, min 16, p 0 / 4, caption 600; neutral fill_3 label_1; danger only for errors and the dock |
| chip | h 24 capsule, fill_1, p 0 / 8 (R5), footnote 500; remove symbol 12, g 4 |
| avatar | 24 / 32 / 40 / 64 circle; fallback fill_2 with initials label_2 600 |
| keycap | h 20, r 4, p 0 / 4, caption 500 label_2, 1 px separator border |
| divider | 1 px separator; vertical dividers in islands 1 x 12 |
| scrollbar | overlay, no track; thumb 4 wide capsule label_3 at inset 2 from the edge, 8 wide on hover; min length 32; shows while scrolling and on hover, fades out (fade_out) 800 ms after |

### 9.9 Menus

| Part | Spec |
|---|---|
| menu | r 18, p 4, menu glass (§5.2), E3; width 160 to 320, from the longest item |
| item | h 28, r 14 (R7: 18 - 4), p 0 / 8, so text sits 12 from the menu edge; body label_1 |
| check column | 16 wide, reserved when any item can check; check symbol 12 accent_text |
| symbol | 16, g 8 |
| shortcut | footnote label_3, trailing, inset 8 |
| submenu | chevron 12 label_3; opens after 200 ms hover, safe-triangle aim; first item aligns with its parent item (y - 4) |
| separator | an 8 high block with a 1 px line on the text line to the edge (R6) |
| header | h 24, caption 600 label_3 |
| current item | the lens (keyboard and pointer); disabled 38 % |
| destructive item | label danger_text |
| popover | r 20, p 12, menu glass (§5.2), E3; 8 from its anchor; content rows r 8 (R7: 20 - 12) |

### 9.10 Dialogs and alerts

| Part | Spec |
|---|---|
| alert | w 320, r 24, p 24, solid `popover`, E4; title-3, g 8, body 13 / 20 label_2; 24 above the buttons; 2 buttons side by side, equal widths, g 8; 3 or more stacked full width |
| dialog | width per dialog (file 880 x 560, colour 340, glyph 540 x 540, search picker 420 x 380, other 480); r 28 (sheet radius), p 12, g 12; header h 40 with title-3 at inset 12 and a close button 32; footer buttons h 40 trailing, g 8; a dialog may split into glass pieces g 8 (file: places + browser) (user, 2026-11-18) |
| scrim | 20 % black light, 40 % dark, on the parent window only (window-modal) or the output (system-modal) |
| focus | the default button has keyboard focus; Enter = default, Escape = cancel |

### 9.11 Notifications, toasts, tooltips

| Part | Spec |
|---|---|
| banner: place | the trailing corner on the bar's side, in every layout (user, 2026-12-28): the upper one, or the lower one over a bottom bar; beside a side bar the upper one. 8 from the bar and from the screen's end, measured from the bar at rest, so a bar that hides changes nothing. It opens past what reaches into the corner (8 from it): a dock, one that hides included, the screenshot preview, a recording's trim card; the preview opens past a banner that was there first. What is on the screen never moves aside. The clock and what opens under it stay where they are, and a level shows beside a banner; with a full-width bar all of them share the corner, and a level or a call covers the banner for as long as it shows |
| which notifications get a banner | people and what is about now: messages, calls, alarms, events, sign-in codes, warnings the user must act on, answers of the desktop to what the user just did. The rest (promotions, shared reels, mail, sync and update notices, tips, what the phone posts silently) goes to the notification center with no banner and no sound; "Always Show Pop-ups" in an app's bell menu lets one through. The desktop posts nothing about normal work, as a program that uses the CPU or keeps the computer awake |
| banner | §9.2; timeout 5 s, a critical one 10 s, hover pauses; only a call, a ringing alarm and a nearly empty battery stay until acted on. One banner at a time: the next message of the same chat takes its place on the card, whose first line then counts them ("WhatsApp · 3 messages"); other apps wait, first in first out, and no banner comes back; a critical one takes the card at once. Up to 2 wait, their edges 8 lower each as the back cards of a stack (0.96 per step), and a further one leaves the one that waits longest to the notification center; a reply draft with text holds the banner (no timeout, newer banners wait behind it); Enter sends, Esc returns to the actions; after "Sent" the banner closes and the notification with it |
| notification center | sheet from the center island: w 360, r 28, p 12; cards r 16 (R7), p 12, fill_1; same anatomy as a banner; app groups collapse to 2 peeking cards 8 lower each; "Clear" plain button small per group |
| notification center: sections | "Messages", then "Reminders and Alerts" (headings: footnote semibold, label_2), then the quiet ones folded into one row: h 40, r 16, glass_card, "Quiet" headline, its apps footnote label_2, the count with a chevron; a click unfolds them under it, with "Clear" in the row. An app's messages and its quiet notifications are two groups. A folded message shows its newest two lines |
| card under the pointer | the marks (bell, expand, clear: circles 24, g 4) take the place of the age, 4 from the top and 8 from the end, so they end above the title; the age keeps their width free, and nothing on the card moves |
| notification center: Focus and keys | while a Focus holds notifications a card on top names it, how many and from which apps, with "Turn Off"; a clear goes at once and "Undo" stays 8 s in the head (Ctrl+Z too), the next clear or closing makes it final; Up and Down choose a card (accent ring 2), Enter opens, Delete clears, Right and Left open and close its stack or text |
| pictures and running tasks | a picture (240 or more on its long side, not near square) shows across the card's text column, r 8, 72 to 160 high; a smaller or square image stays the 32 tile; the "value" hint (0 to 100) draws a bar 4 under the text with its percent on a card, and the bar alone on a banner; each step moves the bar in place, and a task cleared while it runs stays cleared |
| set a Focus | Settings, Notifications: per Focus the apps that break through, whose phone calls show here (everyone, contacts, nobody), repeated calls, alarms and critical alerts, and a schedule (on at, off at, days); a held call stays off the island while the phone itself rings |
| a click opens the app | a banner or card with a "default" action sends it; without one, or when the app has quit since, the click brings the app's window forward or starts the app; a phone's app that this computer does not have opens the phone's page; when nothing matches, a banner ends and a card shows its whole text |
| quiet one app | the bell mark beside clear and expand on a card, or the secondary click on a card or banner: a menu (for 1 hour, until tomorrow at 8:00, until turned back on, show again); its banners and sound stop, the notification center keeps them and the card's first line says until when; a critical notification still shows; Focus lists the quiet apps |
| toast (in an app) | h 40 capsule, thick glass, E3; symbol 16 inset 12 (R5), g 8, body, text end 16 (R5); 24 above the window's bottom edge, centred |
| tooltip | h 24, r 8, p 4 / 8, tip glass (§5.2), E3, footnote; 8 from the target; after 600 ms hover, at once while another tooltip shows |

### 9.12 Windows

| Part | Spec |
|---|---|
| frame | r 12 (radius set B, user 2026-11-08) with the 40 title bar and the 44 app header; E4 active, E3 inactive; 0.5 px stroke |
| title bar (server-side) | h 40, `header`; title headline centred, label_1 (inactive label_3) |
| window buttons | 24 circles at inset 8 (R7: 20 - 8 = 12 = circle 24), g 8, symbol 12 label_2; hover fill_1, close hover danger + white |
| app window buttons | follow the title bar style and side. Andromeda: the window buttons above. macOS: lights 12, g 8, pointer target 20 x 24, close #ff5f57, minimize #febc2e, zoom #28c840, all fill_3 while the window is inactive; black 60 % glyphs only under the pointer on the group; 0.8 brightness pressed; close outermost on either side. Windows: cells 46 x 24, no gap, label_1 glyphs always; hover fill_1, close hover danger + white; r 8 |
| app header (our apps) | h 44, including card captions; a control 32 has 8 over it, as beside it, and 4 under it, so nothing touches the top edge (user, 2026-12-28); back / forward icon buttons 32 at inset 8, title-3 g 12 (headline in a card), ellipsized at the end; Files shows the folder path in the title's place: r 8 fill_1 field h 32, each folder a button with a chevron menu of its subfolders after it, the leading folders folded behind … when narrow; a click on its end (empty, or the current folder) or Ctrl+L turns it into a text field in place. A sidebar toggle (F9) comes before back / forward; window buttons as above at inset 12 or native controls in the same row; plain window radius 12. With an inset content card, the default client-decorated frame follows R7: radius 16 + gap 8 = 24 before borders. The card follows the actual inside edge, including border and rule overrides. |
| resize | 8 px outside hit band, 16 x 16 corners |
| snap preview | a frosted pane at the target bounds: r 12, menu glass (§5.2) with its rim light, E3; under the dragged window; Grows from the pointer on open |
| active state | shadow and title colour only; no accent border |

### 9.13 States

| State | Spec |
|---|---|
| empty | centred column, max width 320: symbol 48 label_3, 16, title-3, 4, body 13 / 20 label_2 (2 lines max), 16, one regular button |
| loading | nothing for 200 ms; then skeleton blocks fill_1 with each element's radius and a shimmer (P21); unknown-size actions show a spinner 16 next to the action |
| error | inline where it happened: symbol 16 danger_text, g 8, footnote label_1 text, plain button "Try Again"; modal only when nothing else can continue |
| offline / no permission | as empty, with the action that fixes it ("Open Wi-Fi", "Allow") |
| longest text | ellipsis at the end (§3); a hover tooltip shows the full text after 600 ms |

