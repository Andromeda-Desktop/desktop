### 9.14 Launcher

One sheet of glass (user 2026-12-23, "Two panes" with a small right side; it replaces the separate capsule, mode
buttons, results panel and footer of 2026-11-19). Super (or Super+Space with one typing language) opens the search line
only; typing Grows it down into the list.

| Part | Spec |
|---|---|
| sheet | w 780 (Settings: 560 to 1100), a pill (r 32) while it is the search line alone, sheet radius (r 28) once the first row is open under it, centred, top at 1/5 of the output height; panel glass (§5.2), E3; one glass piece, nothing floats beside it |
| search line | h 64: symbol 20 label_2 at inset 24, g 12, field 21, placeholder label_3. Right end: Apps, Files, Clipboard, Emoji and Power as plain 32 buttons while the field is empty (the mode in use on fill_2, accent_text), then "Actions Ctrl K", and "Back Esc" while the actions are open |
| grow | typing Grows the sheet down, top edge fixed (P19); an empty field shrinks it back until Down asks for suggestions |
| list | inset 12, rows h 50 r 16: icon 30, g 12, title body label_1, kind footnote label_2 at the row's end; current row = accent fill, on_accent text. Best match first, no section headers in a search ("Show All Files" and the web row close it); the clipboard and emoji modes keep their headers. 8 rows visible, then it scrolls; height follows content (R2) |
| preview | w 212, no box: a file's picture (max 212 x 158) or icon 64, name body 600, size and age footnote label_2, centred; a file found by its text adds the line that matched, footnote label_1, g 12, 3 lines, and its name keeps to one. It opens on the first file the user reaches and stays for that search, so the list changes width once; a search with no file reached has no right side. Clipboard: w 320, the text in a fill_1 box or the picture |
| actions | Ctrl+K, Shift+Enter or right-click: w 312 in the preview's place, rows h 37 r 11: symbol 19 label_2, title body, key cap fill_1 at the end, a chevron for a submenu; current = accent, destructive = danger. The field filters them ("Open With: Viewer" is found by "viewer"); the other rows of the list go to 42 %. Up and Down wrap; Esc, Backspace on an empty filter or Ctrl+K go back. 10 rows visible |
| keys | Enter the first action, Ctrl+Enter the second; Ctrl+C copy, Ctrl+Y Quick Look, Ctrl+. pin, Ctrl+Delete trash or close: they work without opening the actions. Ctrl+C with text selected and Ctrl+Delete with text after the cursor stay text editing. Left and Right move the text cursor in a list, and the selection in a grid; Right after the text goes into the folder in the current row |
| paths | "~/" or "/etc/" lists that folder instead of searching: the folder itself first, then folders, then files; more letters narrow it. The rows are file rows |
| drag | a row dragged past the edge of the sheet carries its app or file out, under the file's icon at 64, and the sheet closes when it lands |
| settings | a toggle (§9.6), a level (180 track, value 40 at its end) or a choice (its label, chevron) stands at the row's end and the page's name follows the title; on the current row it is on_accent. Enter flips the toggle; it starts a level, which Left and Right move by one step (Shift ten) between two chevrons while the hint reads "Keep ↩", Enter keeps and Esc puts back; it opens the choices in the actions' place, on the one in use, ticked. The sheet stays open, except after a change of the launcher itself. Ctrl+K adds Open in Settings and Put Back the Default. Text, lists, colours, shortcuts and everything on Privacy and Security and Lock Screen open Settings |
| commands | what Settings > Shortcuts can bind is a result by the same name, with its key (or "Command") at the row's end. "Volume", "Brightness" and "Microphone Volume" are levels as in settings; a typed number ("volume 40", "volume 40%") makes the row "Set Volume to 40%", and Enter sets it with the sheet still open. The Control Center's switches are toggles in their row, and "wifi off" names the direction. A command that acts on what is under the sheet runs 150 ms after it closed |
| answer | a sum's result is the first row, h 92 on a fill_1 card of the row's r 16: the result centred, title-1 semibold, over the typed sum in footnote label_2. Enter copies it |
| nickname, key | Ctrl+K > "Set Nickname…" and "Set Key…" turn the filter into the question; one row says what Enter does ("Use “gimp”", "Use Super+J instead of “Browser”"). Both are taken back in the same place. A nickname typed in full is the first row |
| your picks | what the user chose for a text leads for that text: once raises it among its kind, from the second time it is first. Off with the usage switch, cleared by Reset Usage Data |
| addresses, quicklinks | a typed address is the first row, "Open github.com". A quicklink's short name and a space ("gh ") turn into the Files token's capsule with the site in it, and the text after it is the value: "Search github.com for “…”" leads, the rest of the search stays under it. Backspace on the empty value gives the letters back, Esc drops the token. Ctrl+K on an address saves it under a short name |
| scripts, plugins | an executable file in the scripts folder is a command (its header's title and symbol, "Script" at the row's end); one that takes text shows what it wants there, and "Add Note buy milk" is the row "Add Note: “buy milk”". A plugin's row has the actions, keys and preview text its script lists, drawn as any other |
| suggestions | Down on the empty field Grows the sheet into up to 8 rows: what the user pinned (Ctrl+.), then what they used last, then the last search (symbol history, "Last Search"). Up on the first row goes back to the bare field; Up there puts the last search in the field, selected, and again the one before it. Without usage tracking only the pins are left. Ctrl+K takes a row off |
| windows | an open window is a result of its title, with its app and workspace at the row's end; it ranks under an app of that name. Ctrl+K closes, minimizes, floats or moves it to another workspace, and the sheet stays open |
| ask twice | an action that cannot be undone (Restart, Shut Down, Log Out, Force Quit) asks in its own row, "Restart? Press Enter again": the second press counts only after the key went up and 400 ms passed, and moving away takes the question back. Trash does not ask: its toast has Undo |
| apps | the query "apps" or the dock launcher button shows the grid under the line: 6 columns x 3 rows, g 4 (§9.7); pages Slide (P12) with page dots below (§9.3). In the app grid the actions open as a menu at the icon (§9.9); a nickname or key is asked in the grid's place |

The other layouts (Start sheet, dmenu lists) show the same actions as a context menu (§9.9), where an ask-twice action
opens a submenu with the one confirming row.

### 9.15 Lock screen

Mockup: `.agent/mockups/lockscreen.html` (approved 2026-11-03). Plan and security rules: `.agent/TASK-lockscreen.md`.
Two themes: Andromeda (this section, the default) and Ryoku (the old look, kept as a theme outside the rulebook;
listed in `deviations.md`). Values are at scale 1 on a 1280 x 800 output; fractions are of the output height.

**Backdrop and text**

| Part | Spec |
|---|---|
| backdrop | Picture: the wallpaper stays sharp, also while the user unlocks; at rest it has half the Dim, and more only where a text needs it; while the field shows, a shade of black 45 %, more where its texts need it for 4.5:1, comes up behind it at the foot of the screen, and the rest of the picture stays as it is. The other layouts: at rest the lock wallpaper is sharp; while the user unlocks it is blurred (same recipe; Blur 0-100, 0 = stays sharp). Glance: the blur fades with the auth column. Layouts that always show the column: it fades in with the first character typed or a click on the field, and out when the field is empty and 10 s passed without input, or on Escape. Reduced motion: at once. Always dimmed (Dim 0-60 %, default 20 % black) |
| legibility clamp | sample the backdrop under the clock, date and name; raise the dim until white text is 4.5:1, whatever the user's Blur, Dim or colour choice |
| text | the lock screen is always the dark scheme (also in light mode): white with a 0 / 1 / 2 black 30 % shadow (the shell's label shadow has no blur yet: 0 / 1 / 0); label_1 / label_2 / label_3 = white 96 / 70 / 46 % |
| fonts | the one exception to §3: the clock uses its clock style's font; "Text font" (bundled OFL, Inter default) sets the date, name, cards and widgets at the §3 sizes, weights <= 600; the password field always stays Inter |
| clock | Picture: glass in the Flex style, as large as the picture allows (see Picture). The other layouts: hero role, tabular figures; sizes S 64 / M 80 (default) / L 96 / XL 120, line height = size; clock styles are presets of font, weight, layout and effect and may use any weight of their font |
| date | title-3 (15 / 20, 600), 8 above the clock (Minimal: 8 below, label_2). Picture: title-2, 12 from the digits, where along them the picture is calm and nothing stands in front; dark ink over a bright part (grey above 0.7), a soft dark halo of up to 50 % over a busy one |
| materials | dark glass in both modes: regular = rgb 28 28 32 at 40 %, thick = rgb 32 32 36 at 56 %, 0.5 px white 14 % stroke. Cards, widgets, island, session button = regular; password capsule, auth sheet, call card, reason card, menus, editor chrome = thick. The values are the `[component.lock]` tokens; the lock screen, its editor and the greeter read them through `shell/auth/lock_ink.h` |
| logo | the Andromeda logo without its tile (`lockscreen.logo`; on the login screen `lockscreen.logo_on_login`; both off by default), the A 13.4 % of the output height (64 to 160), 24 above the date (Minimal: above the clock); it takes only free room and hides under 64. Glance and Split move the clock block down for it |
| eye | where the logo is off, its eye alone (`lockscreen.eye`, on by default), as large as on the logo; it stands over the top or bottom edge of the screen, away from the clock, the chrome and the field's texts, and takes no press. The login screen has none of its own |

**Auth area** (one component; every layout places it, no layout covers it)

| Part | Spec |
|---|---|
| column | avatar 64 (circle), g 12, name title-3, g 16, password capsule, g 12, hint, g 24, owner message |
| capsule | w 240, h 40, r 20, thick glass; text inset 16 (R5), trailing inset 8; placeholder "Password" body label_3; typed dots 15 px, tracking 3 |
| trailing | idle: one unlock glyph per way in that is set up (face symbol when a face is enrolled, fingerprint symbol when a finger is), 16 label_2 in a 24 slot; the last takes the end slot, face 4 to its left; a machine with only a reader shows the fingerprint alone. Typing: go button 24 circle, accent, white arrow 12 |
| show password | while something is typed, an eye 16 label_2 in a 24 slot, 4 before the go button. Held by a mouse button, a finger, Enter or Space it shows the password in body label_1, its symbol struck through; the end of a long one shows. It hides on letting go, 8 s after the last key or press, when the password goes to be checked, before sleep and when the screen turns off, and no unlock ends before a frame without it is drawn. Tab from the password goes to it first |
| unlock glyphs | face scanning: label_1, an accent_text line 1.5 tall sweeps down and back over the glyph (2 x 1.2 s, loops); finger on the sensor: label_1, an accent_text copy of the glyph is revealed from the bottom up (0.9 s, loops); fingerprint glyph appears: one reveal, then the copy fades (1.2 s); match: success; miss: danger_text (face: face-id-error) and 2 swings of 3 px on snap, back to rest after 1.5 s; reduced motion: colours only. The face glyph is a button that starts face unlock |
| hint | footnote (12 / 16) label_2, one line, ellipsis; error hints danger_text |
| owner message | footnote label_2, two lines max, max width 320 |
| reason card | lock from phone: thick glass, w 360, r 24, p 16; symbol 24, g 12, title-3 "Locked from <device>" + footnote label_2 "<time> · Face unlock off until you type your password"; 32 above the account column |
| after crashes | the second crash within 10 minutes opens the plain lock screen until an unlock and "Use mine again": Centered with the Classic clock, the compositor's blur of the desktop behind it (`#1e1e22` without one), the clock, the password and the session button; it loads no pictures, widgets, cards, face or finger; the reason card with a lock symbol, "Simple lock screen" and "Yours kept closing. Same password." |

**Auth states** (the capsule and hint change; the column never moves)

| State | Capsule | Hint |
|---|---|---|
| idle, face enrolled | placeholder, face glyph (scans while the camera looks) | "Looking for you…" while the camera scans |
| idle, no face enrolled | placeholder, fingerprint symbol or none | none |
| fingerprint ready | placeholder, fingerprint glyph (reads while a finger is on the sensor) | "Touch the sensor" |
| fingerprint reading | as fingerprint ready | "Reading fingerprint…" while the finger is down; back to "Touch the sensor" when it lifts |
| fingerprint miss | as fingerprint ready | danger_text "Fingerprint did not match", kept until the next touch |
| too many fingerprint misses | placeholder; fingerprint off until the next lock | danger_text "Too many fingerprint attempts. Enter your password to unlock.", whenever no other error shows, until the next lock; typing hides it |
| too many face misses, camera unusable | placeholder; face glyph gone until the next lock | danger_text "Face unlock off (too many attempts). Use your password" or "Face unlock is unavailable", as for fingerprint; both off: "Too many face and fingerprint attempts. Enter your password to unlock." |
| face and fingerprint off until a password (3 wrong tries of any kind, 72 hours without a password, lock down) | placeholder; both glyphs gone | one line under the field, no card: danger_text "Locked down. Enter your password to unlock." first; then a reader's own line above; else danger_text "Too many attempts. Enter your password to unlock." or label_2 "Your password is needed every 3 days. Enter it to unlock."; typing hides it. Only a lock from the phone has the reason card |
| reader in use by another app | placeholder; no fingerprint glyph | danger_text "Another app is using the fingerprint reader. Enter your password." |
| reader stopped (disconnected, overheated) | placeholder, fingerprint symbol | once: as fingerprint ready, tried again quietly; twice or more in a row: "Fingerprint reader paused. Type your password or try again in a minute." |
| account locked (PAM notice on a refused password) | as wrong password | danger_text with PAM's notice, kept while typing until the next attempt |
| typing | dots, go button | none |
| caps lock | as typing | "⇪ Caps Lock is on" |
| wrong password | shakes 3 x 8 px on snap; text clears | danger_text "Wrong password" (+ " — try again or touch the sensor" when a reader is present); the third in one lock: "Wrong password. Forgot it? Another administrator of this computer can set a new one.", two lines |
| more than the password (a one-time code, a PIN, a new password for an expired one) | placeholder names it ("Verification code"); face and fingerprint rest | label_2 with what the system said, or none |
| fail delay | 60 % opacity, input off; placeholder "Try again in m:ss" (tabular) | "N failed attempts" |
| PAM error | input off until the error clears | danger_text with the PAM message, prefixed "Can't check your password: " |
| locked from phone | placeholder; face and fingerprint off | "Password required" |
| checking | input off; go button at 50 % | none |

**Layouts** (starting points; the editor can move any widget, never the auth area)

| Layout | Spec |
|---|---|
| Picture (default) | at rest only the picture, the time and the date (with a song, a notification or a greeting: its card where the field comes). The time stands behind what is in front in the picture, see "The time in the picture". Any key, click, touch or pointer move brings the field, and the key counts: capsule w 312, h 48, centred, its middle at 0.815 of the height, fill_3 with a 1 px edge of `zone_edge`, avatar 32 and go button 32 in it, 8 from its ends; the name 12 above, the hint 12 below, the owner message under that (the field moves up 56 for it). It grows from 80 % on the open spring while the card fades out, and goes after 10 s idle with an empty field or on Escape. A refused password, a stopped reader or a reason card keeps it on the screen. The row along the foot (see Chrome) comes and goes with the field |
| Centered | clock top at 1/4, date 8 above it, centred; media card w 360 20 below the clock; chips row 8 below the card; auth column centred with the capsule centre at 3/4; status island and session button |
| Glance | glance layer: clock block at left 96, top 120; card column left 96, top 252, w 400, g 8; footnote label_2 "Press any key or look at the camera to unlock" centred, 72 from the bottom. A key press, click or pointer move Grows the auth sheet (P5 shape, from the centre): thick glass, w 360, r 28, p 32 / 24 / 24, g 12, E3, centred; the capsule inside uses fill_1 instead of glass; the glance layer recedes to 40 %. The first key press goes into the field. Face works on the glance layer |
| Split | clock block (size L) left 96, vertically centred; widget row 24 below the clock; auth column right edge 160 from the output edge, vertically centred |
| Minimal | clock (size L) centred, top at 2/5; date below it; capsule only (no avatar, no name), centred, 96 from the bottom; island and session button hide until the pointer moves |

**The time in the picture** (`shell/auth/clock_spot.h`; worked out once for a picture, a screen and a clock look, off the UI thread, and the same at every minute)

| Part | Spec |
|---|---|
| sizes | digits 42, 37, 32, 27, 22 or 18 % of the short side high (two rows 1.4 times that), at most 86 % of the width; Flex comes in three widths, from narrow and tall to wide and low, unless the user set its axes; a size the user picked is kept |
| band | from 10 % of the height to 24 above the name, at most 70 %; higher with a reason card |
| behind | the picture may cover 4.5 to 24 % of the digits, at most 42 % of any digit that can stand in a place, 25 % of the colon, and cut two digits at most; best is 15 %. Every time of the day counts, not the one shown. A level edge that the picture does not show, like the line where a table or water comes in front, counts against a place: a digit that ends there looks cut off. The best places are drawn with the picture's real front, and one where a digit falls apart or the front is a haze gives way to the next |
| open | nothing stands in front of the digits |
| over | something stands everywhere: small, over the calmest part, whole |
| choice | large before small, calm before busy, near the middle, a third down; behind before open where both suit |
| wait | the clock shows once its place and what is in front of it are known, and fades in. While the lock screen comes in over the desktop (0.8 s) glass digits come when three fifths of the desktop is gone, so they never stand on it. The last eight places are kept, so the next lock with the same picture has the time at once |

**Chrome**

| Part | Spec |
|---|---|
| status island | §9.1 island at top 8, right 8: h 32, r 16, p 0 12 0 8, g 8; symbols 16; text headline; battery, network, keyboard layout; charging adds the bolt; at the battery warning level without a charger the battery reads "Battery low · 8%" in danger_text, and Minimal shows the island at once |
| session button | icon button 40 (circle), regular glass, symbol 16; right 24, bottom 24; opens the power menu |
| power menu | thick glass, r 20, p 4, w 256, E3; 8 above the session button, right-aligned with it; items h 36, r 16 (R7), p 0 / 12, symbol 16, g 12, body label_1; current item = fill_2. Sleep, Restart, Shut down; no Log out |
| switch user | only with another account: a pill for one person, h 48, regular glass, left 24, bottom 24, p 8; avatar 32, g 10, name headline over footnote label_2 "Logged in"; with more people a button h 32 on fill_2 at its end, "N more" and a chevron. A press anywhere on it opens the people list, also with one person: one stray touch never switches |
| people list | everybody else on the computer, the person in the pill too; a press on a row switches. Opens over the pill: thick glass, r 20, p 4, w 280, 8 above it, left-aligned with it; rows h 44, r 16, avatar 28, g 12, name headline, "Logged in" footnote label_2 at the end; logged-in people first, then the most recent; five rows, then it scrolls. The power menu shows the same person and list in its own materials |
| the row | Picture has one row along the foot in place of the island, the session button and the pill: its middle 38 above the bottom, every control 40 high, no glass (the shade at the foot is behind it), fill_3 under the pointer. It comes and goes with the field. At the start, 12 in: up to three faces of 24, 19 apart, then the person's name or, with more people, "Other people"; a press opens the people list; then the session where there is more than one. At the end: the keyboard layout by name (a press takes the next one), the on-screen keyboard, the network, the battery, and power on a 40 circle of fill_2. At rest a low battery is a chip with the other chips |
| keys | in every layout Tab and Shift+Tab walk the controls and end at the password; a 2 px ring in label_1 stands 2 outside the focused one. Arrows move along the row, or in the open menu; Enter and Space press; Escape closes the menu, then goes back to the password. A letter is always the password's. Every control has a name for a screen reader |
| login screen | in Picture the same screen as the lock: the picture sharp and at half the dim, the time in its place behind the same front, the field and the row on any input. The row has the session where more than one is installed, and says the keyboard layout without a press. What stands in front comes with the synced picture, as one small picture with a mask (`shell/auth/still_front.h`): the login screen makes no mask and reads nothing of the user's |
| avatar without a picture | one flat colour per account, by its number (`component.person.color_*`), white initial, no gradient; a success dot with a 2 px rim marks who is logged in |
| inhibitor alert | §9.10 alert, title-3 "Shut down anyway?" / "Restart anyway?", body "An app is preventing shutdown. Unsaved work in open apps is lost."; names no app while locked; Cancel (regular, default) + destructive capsule |

**Cards and widgets** (regular glass, r 16, p 12, g 12 unless stated)

| Part | Spec |
|---|---|
| media card | art 40 r 8; title body 600 + footnote label_2 "artist · app", one line each; controls 32 circles, g 4, playing control on fill_2 |
| notification group | app icon 24 r 6; body "**App** · N notifications"; footnote label_2 "Unlock to read"; trailing time footnote label_2. Content shown only when `lockscreen.notification_content = shown` |
| chip | h 24, r 12, p 0 / 8, fill_1, footnote label_2; phone battery, notification count, charging time; g 8 |
| timer / alarm | w 196; ring 32 (line 2.5, accent_text; label_2 while paused) with the hourglass 12, value body 600 tabular, footnote label_2 name (its length while content is hidden); 32 above the account; ended: the call card's shape with a bell, "Stop" on accent and "+1 min" on fill_2, no password; while it rings a dark screen is on, and goes off again if nobody came. The two lines of text share the middle of the ring, measured from the capitals' top to the last baseline |
| call card | thick glass, w 400, r 24, p 16; avatar 48 on fill_2, g 12, title-3 "Incoming call", footnote label_2 device (caller only when content = shown); 16 below: two h 40 capsules, g 8, equal width: "Decline" on danger with a lock symbol (asks for auth), "Answer on phone" on success |
| small widget | 112 x 56, p 12; value title-3, label footnote label_2 |

**Editor** (`shell/editor`; one for the desktop and the lock screen, only while unlocked: Settings › Lock Screen › Customize, "Edit Widgets" and "Edit Lock Screen" in the desktop's menu. Full screen; what it changes is the real picture, clock and widgets behind the tools)

| Part | Spec |
|---|---|
| top capsule | thick glass, h 48, centred, top 8; Undo and Redo (32 round), "Desktop" / "Lock Screen" segments, "Done" small primary capsule |
| tray, folded | thick glass, h 56, r 28, bottom 16, centred, as wide as its tabs; tabs Pictures, Looks, Clock, Text (desktop), Widgets: h 36 capsules, symbol + body 600, the open one white with dark text |
| tray, open | up to 1240 wide, 16 from the edges; a strip of tiles 176 x 110, g 12, r 12, over the row of the tabs; at the row's end what belongs to the tab (filter, Blur, Dim; Layout, Same as the other side; Snap to zones) |
| looks | a look is a whole screen: the clock with its place and a few widgets; one the user keeps has its picture too. Its tile is the screen made 110 high, with what stands in front of the clock. In order: "Keep This Look" (a plus), "Before", the user's own with a round 24 cross, a line, the ready-made ones. A tap replaces the clock and all widgets of that screen in one step; "Before" is the screen as it was, and stays until the user changes the screen by hand and puts on another look. A ready-made look keeps the picture and brings no widget that shows something private |
| tile | the picture itself with the clock as it would be; the one in use has a 2 px white ring; names under Looks and Widgets, a chip on a picture for "Same as Desktop" and "Live" |
| clock card | thick glass, w 364, r 24, p 16, trailing edge, top 84: fonts 4 across, the shape pad (weight up, width across), sliders, switches as capsules, Glass / Tint / Solid, colours from the picture. On the lock screen's side the eighth font writes the time in Nepali digits, Depth lets the time stand behind things, and a font of plain digits can put the hours over the minutes |
| text card | the clock card for the user's own words: a field of two lines (fill 35 %) that takes the keys as the tab opens, "Another", then the fonts that write them, each showing their first word; Spacing (not for Devanagari) and Tilt beside Size; on both sides. A first text that finds the time in its place on the lock screen takes it: the time stands small (56) over the words, in one step with writing them |
| moving things | on the lock screen's side the clock and a text go where they are dragged and hold to the middle of the screen (a line shows it); the clock's corner and a text's corner size them, arrows move the picked one by 4 (Shift 32). While held they are whole; let go, they settle behind what stands in front. Nothing goes over the password's place |
| shape pad | 172 x 132, r 12, a dot grid; one knob 22 for two values; arrows move it by a twentieth |
| clock on the picture | 2 px white frame r 26, 18 around the digits: 50 % on hover, 92 % while its card is open, then with a round handle 18 at the bottom trailing corner that stretches it |
| place | dashed 1.5 px white 55 %, r 16; selected: 2 px accent_text + 4 px accent_text 25 % ring; an empty one "+" 112 x 56 |
| zones | inset 48 left and right, dashed 1.5 px white 40 %, r 20; the unlock area is solid and refuses drops |
| a widget added | the tools fold, and the widget is picked: arrows move it 4 px (Shift 32), Ctrl+arrows size it, Delete takes it away |
| keyboard | Tab walks the tools, Ctrl+Z / Ctrl+Shift+Z step back and on; Escape folds the tray, then leaves. On the lock screen Escape drops what Done has not saved; the desktop saves each step |

Logo motion (`shell/auth/logo_motion.h`), where the logo is on: after sleep the eye hops in from the left and lands on the A, the ring spins once and settles (4.7 s); the login
screen plays two peeks over the bottom and top left edges first (9.4 s); every other lock shows it still. The greeting
is written as the A draws itself. A typed key, click, touch or unlock ends it (200 ms). Reduce motion: a 300 ms fade.

Eye motion (`shell/auth/lock_eye.h`, `lock_eye_mind.h`), where the logo is off:

| When | The eye |
|---|---|
| waiting | peeks 1.2 s after the lock screen comes up or the computer wakes, then 18 s and 45 s later, each time at another edge: up on `morph`, a look each way, a blink, down on `close` (2.6 s). Then it stays away until the user does something, so a lock screen left alone draws nothing |
| the pointer moves | comes up at an edge the pointer is not at and looks at it; goes 2.5 s after the pointer rests, and not back within 4 s |
| typing, checking | comes up under the password field and shuts its eyes tight (two flat lines) after 240 ms. It knows only that something is typed: no key and no length changes it. While the password is shown it opens its eyes |
| wrong password | opens its eyes and shakes its head with the field, on the same `snap` |
| unlock | the logo's closed smile while it slips away; the unlock never waits for it |
| on-screen keyboard open | the top edge only |
| power saver | nothing on its own and nothing for the pointer; the rest stays |
| reduced motion | only while a password is typed: it fades in with its eyes shut, and out; no peeks, no shake |

Motion: lock and unlock P20; the auth sheet Grows on P5 springs; wrong password shake on snap; fail-delay
countdown ticks without motion. Reduce motion: the sheet and the shake become fades.

### 9.16 Control center

One thick-glass sheet that Grows out of the right island (P5). The layout of 9.3 stays; this section adds pages,
detail pages, editing and every state. Mockup: `.agent/mockups/cc-v2-final.html`.
No dim or blur layer over the desktop: it stays sharp, as on macOS; each piece keeps text >= 4.5:1 with its own
density layer. Wi-Fi and Bluetooth share one row. Round toggles get no status sentence: the fill shows on or off,
the name shows on hover. A detail page Grows from its tile at the tile radius; no circle-to-card morph (user,
2026-11-18).

| Part | Spec |
|---|---|
| order | control grid (pages) / page dots / brightness / volume + output button / media / phone / footer; a part whose device is absent hides, the sheet height follows (R2) |
| control grid | 3 rows of 2 halves per page, g 8; a half holds one pill (h 56, §9.3 tile text) or three round controls, whose size is (half - 2 g) / 3, at most 56, so both share the outer edges; a control keeps its place in the order and starts a new page when none fits; pages Slide (P12) with drag, touchpad swipe, Page Up / Page Down, Left / Right at a row end; dots (§9.3) only when there are 2 or more pages; no peek |
| tile | a control with a page behind it is a pill by default: its disc toggles, its body and the chevron (12) open the page; a round control toggles anywhere, and a hold of 500 ms, a right-click or the Menu key opens its page; a control with nothing to toggle runs its action and shows its current value or no second line |
| volume row | pill (flex) + 48 output button (r 16, fill_2, symbol 16 of the current output); the pill shows only the percentage |
| footer | h 32: battery symbol + "99% · Charging" footnote label_2; power profile small secondary button; edit and Settings icon buttons 32 |
| detail page | Slides in inside the sheet (P12); page inset 8; header h 48 (padding 0 4 4, gap 12): back icon button 40 r 20 on the island glass tint with the rim, title-3 (15/20 600), the module's toggle at the end; content = grouped rows (§9.7) on glass_card cards r 12 with a glass_card_edge hairline (rows r 8 at p 4); footer: plain small buttons, the last opens the Settings page; Escape or back returns |
| current item | the connected network, the current output or profile: leading symbol in a 24 accent circle (white symbol 12), no row fill and no lens; hover of any row = fill_1 (one step) |
| inline form | (Wi-Fi password) field h 32 r 8 fill_2 + small primary button h 32 r 8: one height, one radius; never a white field on glass |
| edit mode | from the footer pen: title-3 "Edit Controls" + small primary "Done"; every page stands under the one before it in its real shapes, round controls with their name below (caption, two lines); each tile shows a remove badge 16 (label_2 circle, minus in `view`: white, near-black where the ink is white) at -4 / -4 and a resize arc 3 (label_1) on the bottom-right rim, a tap or a pull of 24 makes it a pill or round; drag to reorder across pages; every change of place or size moves on spring_move; "Add controls" gallery below: round tiles with a 1 px separator outline, an accent add badge 20; the controls scroll under the header on a low output; Done or Escape saves |

Modules and their detail pages:

| Module | Tile (title / status) | Detail page |
|---|---|---|
| Wi-Fi | network name or "Off" | toggle; Connected group (accent signal circle, lock); Other networks (sorted by signal, 5 then "Show all"); "Other Network..." (hidden SSID join), "Wi-Fi Settings..." |
| Bluetooth | "2 devices" / device name / "Off" | toggle; Connected devices with battery; Paired; "Pair New Device..." (scans while open), "Bluetooth Settings..." |
| Focus | mode name or "Off" | modes as rows (Do Not Disturb, Work, Sleep + user modes) with "Until" choices (1 hour, until tomorrow, until I turn it off) |
| Dark Mode | "On" / "Off" | none (toggle only); right-click offers Auto / Light / Dark |
| Night Light | "Until 7:00" / "From 18:05" / "Always On" / "Off" | toggle; sunset to sunrise or always on; warmth slider (window slider §9.6); room light switch |
| Airplane | "On" / "Off" | none |
| VPN | the running VPN's name, "+1" with more, "Connecting..." / "Off", "Disconnected" once one drops | a switch per VPN, with "Connected", "Disconnected" or "Did not connect" under its name; the control shows once a VPN is set up and turns the last used one on |
| Caffeine | "Until 14:00" / "Off" | durations: 30 min, 1 hour, 2 hours, until turned off; the closed-lid switch |
| Cast Screen | "" / receiver name | receivers list; "Stop casting" when active |
| Phone (Link) | name / "Linked · 26%" | battery, ring, find, files, clipboard; actions as rows |
| Sound output | (volume row button) | outputs (lens = current) with the per-device volume; per-app volume rows (app icon 24, name, window slider); input device + level meter |
| Display | (brightness row, right-click) | per-display brightness; Night Light link; scale and resolution open Settings |
| Media | (media card tap) | players list (MPRIS) when 2 or more; seek bar with times |
| Power | (footer profile button) | profiles as rows (Power Saver, Balanced, Performance) with the lens; battery health line; "Battery Settings..." |

States:

| State | Look |
|---|---|
| off | round icon fill_2 label_1, status "Off" |
| connecting / loading | status text ("Connecting..."); a 16 spinner replaces the chevron; nothing else moves |
| unavailable (no adapter, no backlight, no player, no phone) | the tile or row hides; a hidden tile frees its slot (the grid reflows on move) |
| error | status in danger_text ("Wrong password", "Not reachable"); detail page shows the inline error (§9.13) |
| longest text | title and status one line each with ellipsis; full text in the detail header and a tooltip |
| many devices | detail lists show 5 rows and "Show all"; the sheet never grows past the output height minus 2 x 48 (bar and dock rows) - then the detail page scrolls (overlay scrollbar) |

Keyboard: Super+S opens (the right island is the source). Focus starts on the first tile. Arrows move tile to tile
(roving), Left / Right past a page edge changes page, Down from the grid goes to the sliders (Left / Right change the
value by 5 %, Shift by 1 %), then media and phone controls. Space toggles, Enter or Right-click-key opens detail,
Escape: detail -> sheet -> closed (focus returns to the island). `/` searches modules and Wi-Fi networks.

Motion: open P5 (tiles stagger, max 6); page change P12; detail page P12 deeper-level (the sheet's height morphs on
`move` at the same time; the tile's header text moves to the detail title: keep relative placement, §7.4); edit
mode: tiles get badges on `fade`, a dragged tile lifts to E3 at scale 1.04 on `snap` and others reflow on `move`.

Vertical bar (left or right bar): the sheet Grows from the status island sideways, 8 from the bar, top edge aligned
with the island's top, clamped to the output; same content.


### 9.18 On-screen keyboard

Two designs, picked in Settings; each in two looks. A new user starts on Deck in Soft.

- **Deck**: a full keyboard, 1016 x 296 in Soft and 872 x 332 in Dots on the lock and login screens, where it stays at
  the bottom. Over apps its top is a handle, so it is 1016 x 308 and 872 x 340. It starts 8 from the bottom edge, in the
  middle, and is dragged anywhere between the bars; within 28 of an edge or of the middle it goes there. It hides the
  dock only while it lies on the dock's place, and opens where it was left.
- **Pocket**: small and floating, 572 x 252 in Soft and 579 x 259 in Dots. It covers what is under it, is dragged by its
  handle and hidden by the x beside it. Its symbols page is a row taller, and grows upward.
- **Soft**: keys of radius 12 with 6 between them, one letter key 60 x 48 on Deck and 49 x 48 on Pocket. **Dots**: round
  letter keys, 52 across on Deck and 48 on Pocket, and pills for the wide ones; on Deck they stand in straight columns.

Handle: a line of 40 x 4, `ink` quiet, in a head of 28. Deck's whole head drags it, Pocket's the 120 around the line. Two
taps on it send the keyboard back to where it starts.

Windows and Deck: a tiled, maximized or snapped window gives up only what the case covers of it, with 8 between them, and
keeps the largest part of its place above, below, left or right of the case. It keeps half of its place at least, or 30 %
beside a keyboard at the edge; else it stays whole under the case, as in the middle of the screen. Windows move once,
on `move`, when the finger lifts or holds still for 300 ms. They never follow the finger: an app
that lays out on every frame stutters.

Keys: flat, on one sheet of glass, with no line, light or shadow of their own. Letters and digits have one fill, the
other keys a quieter one, Enter among them (user, 2026-12-30), and only a key that is on (Shift, Caps Lock, Ctrl, Fn)
takes the accent. One legend a key, centred: what the key types now. Only a key with two letters of a script without
capitals (Nepali) has the second one small in its corner. Legends come from the user's own keyboard layout, never from a
table of our own. While Ctrl is on, the letters show what they do (Copy, Paste). A held Nepali letter opens a ring of its
vowel signs, radius 108. The case scales with `ui_scale`, to the output's width less 8 on each side and to half its
height at most.

Deck has no row of function keys: Fn, for one key or locked by two taps, turns 1 to = into F1 to F12, Esc into the key
left of 1, Backspace into Del, and the left and right arrows into Home and End. No key moves when it is tapped. Pocket
has Esc, Tab, Ctrl, Alt and the arrows on its symbols page.

In apps a held Latin letter opens the same ring with its accents, at most eight, each alone in the ring; the letter is
typed when the finger lifts, and in the hub or off every accent it stays plain.

A number, phone or PIN field gets a pad of four by four in place of the letters, its digits 26: it is as high as the
letters it takes the place of, 522 wide in Soft and 332 in Dots on Deck, 358 and 249 on Pocket, where it keeps the
bottom edge. A window that floats, fills the screen or stayed whole under the case moves up while the case would cover the
line being typed in, or down where there is no place above, and back when the keyboard goes.

Motion: the case opens on `open` and closes on `close`, both from below its place. A key answers a finger in the same
frame and does not animate: typing is faster than any spring.

**Passwords.** A typing key never lights up, grows or shows its letter anywhere else while the field holds a password, on
the lock and login screens and in apps alike: somebody beside the user would read the password from the keys. Shift and
the other keys that type nothing still show their state.

Exception to another chapter: the login column moves up to stay above the keyboard (9.15 keeps it in place).
### 9.19 Photo edits

E or the pencil in Photos (the Files Gallery). The photo is what matters: it keeps the place it has, and the controls
stand where the Gallery's own capsules stood. The groups on top never move, the bar below shows only the open one, and
the bar is as high for each of them, so nothing jumps. No panel over the photo, nothing to apply step by step.

| Part | Anatomy |
|---|---|
| photo | contained in the stage: 80 from the top, 48 from the sides, 16 above the ruler; what the crop leaves out shows at 32 %. The stage's wash drops from 56 % to 16 %, so the crop stands out |
| crop | in every group but Draw and Hide, where the photo stands alone, cropped: a 1 px white line, corner arms 24 x 4 and side bars 24 x 4 outside it, each with a dark edge; a side is caught within 16. Thirds and a size chip (24 high, r 12) only while a drag runs |
| straighten | in the same groups, while the whole photo is chosen: a capsule 320 x 32, 12 above the bar, with its name, a ruler and the angle. The ruler slides under a fixed 3 px accent mark: a tick a degree, 9 px apart, taller at 5; stops at 0 |
| top left | capsule 40: X, the file name (body, semibold), where a save goes (caption): "The original is kept", "Saves as a new photo", "Saves to Pictures" |
| top middle | capsule 40, the groups: Crop, Light, Color, Looks, Remove, Draw, Hide, each a symbol and its name; the open one has the lens, a 6 px accent dot marks one that changed the photo. Light is open first |
| top right | capsule 40: undo, redo, hold to see it before; then an accent capsule 40: Save, a 1 x 16 line, a menu with Save a Copy and the way back to the original; "Save a Copy" alone where the photo cannot be written |
| bar | capsule r 20, inset 16, padding 12 / 16 / 16; each control 16 name row + 8 + 48 |
| strip | the photo itself, r 8, in every setting of the value from left to right, with the rest of its light as it is now; a 36 x 52 white ring on the one in use, a 4 px dot over the middle ("as taken"). 24 apart, at least 88 wide |
| tile | r 8, 64 wide (Auto and No color 72, a look 80, a drawing tool 56, a cover 96), 8 apart: a small photo, a shape's outline or a symbol. The chosen one has a 2 px accent ring, 2 outside it |
| ink | a 32 round in the middle of its tile, a hairline around it; the chosen one has a 2 px accent ring, 2 outside it. "Ink" stands over the first |
| size | a strip whose track is the line itself, thin to thick; for a text the track runs from a small A to a large one |
| parts | in Light, Color and Looks, a capsule 40, 12 above the bar, at the start: Whole photo, a 28 round picture of each part, and "+ Part". The one the sliders change has the lens |
| part in hand | in the ruler's place, a capsule 40: what a press does now, then Add, Take away, Everything else, Remove and Done, each a symbol with its name in the tip |
| remove | in the bar, 24 apart with lines between: what to do and where the filling comes from (240 to 336 wide), the brush as a strip thin to thick (at least 152), then two tiles, Try again and Bring back. What goes has the wash and the white line of a part until its place is filled |
| chosen mark | a 1 px white frame with a dark edge, 10 round handles on its corners (an arrow: on its two ends), and a 24 round X outside its upper right |

| Group | Controls |
|---|---|
| Crop | Free, Original, Square, 4:3, 3:2, 16:9, 4:5, 9:16 (4:3, 3:2 and 4:5 turn over when pressed again), Turn left, Turn right, Mirror |
| Light | Auto, Brightness, Contrast, Highlights, Shadows |
| Color | No color, Color, Warmth, Tint |
| Looks | None, Clear, Gold, Dusk, Film, Soft, Mono, Ink, then a line and Strength |
| Remove | Brush (4 to 80, 24), Try again, Bring back |
| Draw | Pen, Marker, Arrow, Text, Box, a line, seven inks (white, black, red, orange, green, blue, purple), a line, Thickness (1 to 20; for a text Size, 15 to 150) in thousandths of the photo's longer side |
| Hide | Blur (its tile shows the photo blurred), Solid, and beside them what it does: "Drag over what others shouldn't see", "It's gone for good in the saved photo. Your original keeps it." |

Rules:

- The light and the colours are worked out as the photo is drawn: a step of a control sends no pixels (`photo_shader.cpp`),
  and the saved file uses the same formula (`photo_edit::light`).
- Auto and No color pressed again bring the photo back as it was taken.
- A look lies under the values of Light and Color, so they keep working on top of it. It starts at full strength. A saved
  edit holds the look's name: a look that has shipped keeps its mix, and a better one gets a new name.
- A part is a thing in the photo or what was brushed, with a light of its own on top of the whole photo's. "+ Part" (P),
  then a press on the thing: the pointer shows beforehand what a press would take, as a wash with a white line around it.
  After that the same sliders, looks and Auto change only the part; the photo's other groups stay as they were. A second
  press adds, "Take away" takes out, a drag is a brush that stops at edges. Up to 8 parts, the later one on top.
- A part's edge follows the photo's own edges: hair, branches and wires stay on their side (`photo_parts::Edges`). Its mask
  belongs to the untouched photo, so it turns, tilts and crops with it, and the next edit can still change it.
- What finds things is a model that runs on this computer, in a process without files or network. It comes as a download,
  offered with its size where it is needed, and never by itself. Its makers must have had the right to all that it learned
  from. Without it, the brush does all of the above. Where a press finds nothing, or too little memory is free to look at the
  photo, the hint says so and leads to the brush.
- Remove takes out what is pressed or brushed as soon as the finger lifts, and fills the place from the rest of the photo
  (`photo_fill`): pieces of it are matched from coarse to fine, then the seams are evened out. No model draws anything, so
  nothing appears that the photo doesn't hold, and it works without a download. Thin things
  that hang from what goes before a plain sky, wall or water, like a wire, go with it, and so does the soft rim of something out
  of focus; a line that goes on and what stands beside it stay. Strokes line up while a place is being
  filled, and Save waits for them. Try again shows the next best filling, Bring back returns that place alone; a press on
  a place chooses it, otherwise both mean the last one. Light, looks, parts, marks and the crop all see the photo without
  the thing. Up to 100 places. Where hardly anything is left to fill from, the hint says so.
- The photo zooms while it is edited: the wheel and a pinch at the pointer, Ctrl + and Ctrl -, Ctrl 0 back to all of it, a
  double click between all of it and its own pixels. A drag or two fingers move it; while a part is being picked the drag is
  the brush, and two fingers or the middle button move it.
- Drawing starts with the first drag, with no button before it. Pen and Marker keep drawing; an arrow, a box and a cover
  are chosen as soon as they are drawn, a text once it is typed (a press on the photo starts one). A press on a mark
  chooses it, a drag moves it, a handle changes its size, and the inks and the strip then change that mark. Each drag is
  one step of Undo.
- Marks belong to the photo: they turn, tilt and crop with it, and the next edit can still move them. A text stays
  upright when the photo turns, and a mirror never turns its letters around.
- A blur is made from the photo just around the part, never from the part itself, another hidden part or what the crop
  leaves out: averages of a short code are enough to find it again by trying them all. Two photos that differ only in what
  is hidden give the same file. Previews, the camera's own note and unknown text inside the file go too
  (`photo_marks::blurred`, `photo_meta.cpp`), and a photo is not saved when one of its marks cannot be. A blur lies under every other mark, and Draw and Hide each choose only their own. Blur and Solid are for the next part: one that is
  covered stays covered the way it is.
- A camera's raw file opens like any photo, at once, on the picture the camera keeps inside it (`raw_preview`). While that is
  already being edited, a process without files or network makes the photo from the raw data (LibRaw, `andromeda-raw`) and
  matches it to the camera's picture, so nothing jumps when it takes its place, with every change made so far. From then on
  Highlights, Shadows, Brightness and Auto reach light and detail that the camera's picture has lost; at rest the photo looks
  as the camera showed it. A raw file is never written to: "Raw, stays as it is" stands under its name, and Save as Photo, which
  works without a change too, puts a JPEG beside it with its date, place and camera. A save made early waits for the raw data.
  The next edit goes on from the last one. Where the raw data can't be used, the camera's picture is what is edited.
- A save never loses anything. The untouched file is kept apart before the photo changes, the next edit starts from it,
  and the Info card shows it with the way back. A save, a way back and leaving with changes each offer Undo; nothing asks
  "are you sure".
- Date, place, camera and captions stay in the file, and the photo keeps its place among the others.
- Keys: Escape leaves, Enter or Ctrl+S saves, Ctrl+Shift+S saves a copy, Ctrl+Z / Ctrl+Shift+Z step,
  Ctrl+Backspace goes back to the original, 1 to 7 open the groups, P starts a part, R and Shift+R turn, M mirrors, A is Auto. Tab
  reaches each control: arrows move it one step, Page Up / Down ten, Delete brings it back to rest. On the crop, arrows
  move it and Shift + arrows change its size. On a chosen mark, arrows move it, Delete removes it and Escape lets go of it. In Remove, [ and ] change the brush and
  Delete brings back.
- A message stands 12 above the filmstrip or the ruler, never on them. The menu hangs from its button and slides when
  there is no room.
- Under 760 the groups take a row of their own below the title. A bar without the room first leaves out Turn left, or Remove's words, then
  makes its tiles 44 wide, then stands in two rows, broken where another kind of control begins. A group with fewer rows
  stands in the middle of the bar. The title keeps only its X when its words don't fit.

### 9.20 Photo library

- Photos opens on the library: every photo and video on this computer and the drives in it, by the day it was taken, the
  newest first. There is no folder to add and nothing to set up. The day is the file's own date, then the date in its
  name, then the file's time. A file that comes, goes or changes shows by itself, and the photo at the top of the view
  stays where it is.
- Everything in Pictures shows. From everywhere else come the photos and videos that a camera or a phone took, and a picture
  saved from a chat (`photo_rule.cpp`): the file names its camera or place, lies in a camera's folder (DCIM) or has a name
  that cameras give. Not there: screenshots, wallpapers, small pictures, picture shops' photos, all that a chat app
  received, films, and what belongs to a program, a game or a project. A copy of a photo shows once.
- Where they are comes from the file index that search uses, so nothing reads the disks twice. Hidden and private folders and
  network drives are not in it. A drive's photos go when it is pulled out and are back when it is. Without the index,
  Pictures shows.
- The header is one row: the title, the tabs All, Starred, Videos and Places in the middle of the window, and the search
  at the end, 212 wide and not under 120. The title gives way first. Under it there are only photos: no sidebar, no
  toolbar.
- Photos keep their own shapes, from 9:16 to 2.4:1, in rows about 144 high with 4 between them, 24 from the edge. A full
  row is as wide as the page; the last row of a day keeps the usual height and ends early.
- A day's heading is 32 high: the day in semibold, up to two places after it in label_2. Today and Yesterday have their
  word; a year shows only when it is not this one.
- The years stand in the last 72 of the page: the year, and a mark for each month with photos, the current one in accent.
  A press or a drag there goes to that month, and a chip beside the pointer names it.
- A click opens a photo; Escape or its back button comes back to it. A video plays where it is.
- The round mark in a photo's corner picks it, and a drag from there picks a run. Once one is picked every mark shows, a
  click picks more, and a bar 48 high stands 20 above the bottom: the count, Send, Star, Paste Edit, Delete, and X to let
  go. Its menu opens above it, and a message stands over it, never on it.
- Paste Edit is there once a photo was edited, with a small picture of that photo in the symbol's place, so it is plain
  what comes. It puts the light, the color and the look of the photo saved last, or of the one whose edit was copied
  (Ctrl+Shift+C, Ctrl+Shift+V), on every photo that is picked. Each keeps its own crop, parts, marks and what was removed;
  a raw file gets a photo beside it. One Undo takes all of it back, until files are changed in another way.
- Send works with the photos as they are. Two marks in its menu change that and stay as they were left: Smaller (at most
  2048 pixels on the longer side) and Without the Place. The menu stays open while they are set. They hold for mail, phones
  and Save Copies…, which puts copies in a folder. The photos themselves never change. Without the Place takes the
  position out of photos and films, with every text that could name it; where that can't be done for sure, nothing is sent
  and the message names the file.
- Work on many photos runs beside everything else. After 400 ms a message counts and offers Stop, which keeps what is done.
- Places shows the five newest photos of each place with their count; its heading opens the place. A place is the photo's
  own position looked up in the bundled list: nothing leaves the computer.
- The search looks for every word in the month, the year, the place, the camera, the folder and the name. Typing starts
  it, Escape clears it.
- Keys: arrows move, Shift extends, Space picks, Enter opens, Ctrl+A picks all, Delete moves to Trash.
- The menu of a photo holds what people do with photos. The rest of what Files has for a file is under More.
- An empty page names what is missing and how it gets there (9.13).
