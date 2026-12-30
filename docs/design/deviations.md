# Design deviations

Each entry: a surface that differs from `docs/design/rulebook.md`, and why. Literal and duration debt lives in
`design_lint_baseline.txt` (the M5 lint). The 11-02 migration audit: .agent/archive/deviations-audit-2026-11-02.md.

- Shelf count uses the accent rather than dock danger red: it counts parked files, not unread alerts.
- Quick capture (§9.17): the key hints stand inside the panel, in the row the found time takes, not under the panel as the mockup draws them: there they would stand on any window.
- Compact Shelf (9.7 thumbnail grid): `shell.shelf.design` picks the look (user, 2026-12-28). In glass, the default, files stand as covers on glass boards, one board for the held things and one per place (user, 2026-12-27). The focus ring marks the cover the arrow keys stand on, without a check badge; a click opens the file, so nothing stays selected. In classic the newest file is one large card (component.shelf.lead_*).
- Cover cloth (rule 1.3, a screen at rest is nearly colourless): the band under a cover has a muted colour by file type, as the file icons' badges do, so a row can be sorted by eye. Saturation stays low and white text on each reads at 6.3:1 or better. The text on a drawn first page is a picture of the page, so the 11 px floor does not apply to it.

## Files v2 (2026-11-07)

- File names truncate in the middle so the extension stays visible (rulebook: end ellipsis). Finder and Explorer do the same.
- Content-view selection is an accent tint per selected item, not the lens: many items can be selected; the lens marks only the focused/current item in tracks.

## Bar islands (2026-11-10)

- Left island order is workspace track first, then app icon and title (rulebook §9.1 lists app first). The track leads at the text inset 12; its pill ink sits on the box edge.
- Track to app icon: flex gap 8, not §9.1 "g 12". The icon's 16 box carries about 2 of clear margin, so the ink gap is 10, equal to icon -> title (11). A 12 box gap read as a hole (user, 2026-11-10).
- Vertical left island ends at the app icon with box inset 10, not the symbol end 8 (R5): the icon's clear margin puts its ink 12 in, equal to the track's lead. Rule: equal optical (ink) end padding.

## Clear glass tone (2026-11-18)

- Shell glass follows the scheme (concept C, user 2026-11-18; replaces the 2026-11-11 dark-glass rule). Clear glass is dark with white content in both schemes: it is almost transparent, so its ink follows the wallpaper, not the scheme (Apple's Clear does the same). Over a bright backdrop it dims only by its overlay (kDenseOverlay 0.25), like Apple's Clear: the wallpaper keeps its colour and white text may fall below 4.5:1 there (user 2026-11-28). Its content draws no shadow.
- Ink on shell glass (2026-11-28, user refs): label_1 draws opaque and label_2 at least 75 % alpha (glass::kGlassInk1/2, palette owner), not the token alpha: Apple's vibrant labels do not let the backdrop through. Off glass the tokens hold.

## Lock screen own image blur (2026-11-11)

- design-system.md rule 4 (blur only in the compositor): the lock screen's desktop wallpaper uses the compositor's cached blur (ext-background-effect-v1, `lock_surface.cpp:1440`). A lock image of its own is not behind the surface, so the compositor cannot blur it: the shell blurs it once at decode (`SharedTextureRequest.blur`, `lock_surface.cpp:2531`). No per-frame blur. Without compositor blur the desktop wallpaper shows sharp.

## Theme transition clock (2026-11-12)

- Rulebook 7.9 (step on the frame clock, never a wall-clock timer): theme transitions step on a 16 ms wall timer (`shell/src/theme/theme_service.cpp:303`), because ThemeService owns no surface. The timer runs only during a transition, so idle wakeups stay at zero. All other shell animations step on `wl_callback` time (b2f463c8b).

## Share picker (2026-11-15)

- Thumbnails fit inside the tile (contain), not the mockup's cover crop from the top left: real windows have any aspect
  ratio, and a crop hides part of what the user is about to share.
- Tile padding 4 and caption gap 8, not the mockup's 6 and 6: 6 is off the 4 grid. The 4 px band around a thumbnail
  holds the selection ring (2 px gap, 2 px accent), as the mockup's double shadow does.

## Terminal split cards (2026-11-17)

- Every split card has the E2 key shadow, not E0: the user asked for depth between panes. An unfocused card shows it
  at `component.split.rest_shadow`, the focused card at full strength. The shadow is cut out under the card, so a
  glass or scene card shows no dark tint.
- Over a theme scene the sidebar selection is a label_1 wash at the accent tint's strength (24 % dark, 32 % light), not
  the accent tint: an accent tint over the scene's hues turns muddy (Tidepool pink over teal).

## User-styled boxes outside the glass material (2026-11-17)

- Desktop widget backgrounds (`background_color` × `background_opacity`, default 0.8) and the lock login box
  (default 0.88) are per-widget user styles from the widget editor, not glass: the compositor blurs nothing under
  them, so the Tint slider does not scale them. They follow the slider only if they become glass surfaces.

## Terminal workspace foot bar: lens name (2026-11-18)

- Mockup concept-c2 shows the current workspace's full name in the foot-bar lens, but at 1x its 4 items + "+" need
  247 px of the 224 px track (its "+" sits outside the track). Built: the lens is capped to the space the other items
  leave and its name ellipsizes; under 32 px of name it shows the symbol only. The search placeholder carries the full
  name, as the design states.

## Control Center without a sheet; dialog size (2026-11-18)

- CC: concept C has no thick glass sheet; each tile is its own glass piece over the backdrop (macOS style, no dim layer).
  Rulebook §5.1 "over" row updated (user approved).
- Dialogs: rulebook 9.10 had one size (w 480, r 24). Dialogs keep their own widths and use the sheet radius 28; 9.10
  updated (user approved). The code still has no parent scrim (9.10 requires one) and a 10 px menu separator (token 8).

## Bar cell lens colour (2026-11-19)

- Concept C paints the open-panel lens on a bar cell white .26 (dark) / black .10 (light). No token has these values;
  the Control Center button uses fill_3 (white .16 / black .12) until a token for the island lens exists.
- Overview Spaces frame shadow: the mockup's 0 8 24 .28 has no elevation token; the frame uses e2 (0 6 16 .30).
- Overview arrangement chip: the mockup has no chip. Spaces and Task View drop it (the window menu's Arrangement row
  stays); a Strip row name keeps its "· Free ▾" chip so a pointer can still change a workspace's arrangement.

- 2026-11-19 notification center (proto overlays.css .o-group:not(.open) .o-stack padding-bottom 16): a collapsed stack reserves 8 px per back card it shows (8 for a group of 2, 16 for 3+), not a fixed 16, so a group of two has no empty 8 px under its peek.
| Notification center card | N | the app's first named action (Reply, Open) shows as a pill under the body (head-capsule pill style, p 4 above and below); the proto cards carry no actions, but without it a dismissed banner's action could not run from the history |
- 2026-11-19 notification center (user): it hangs under the bell, its trailing edge on the status island's end (as the tray drawer), not centred under the clock island as in proto flow.html #surface=nc.
- 2026-11-19 bar (concept-c.html:147-150): the default lanes now follow the mockup: date and time in the centre island, status island tray, Wi-Fi, Bluetooth, battery, bell | Control Center; no volume, clock or app name in the side islands.
- 2026-11-19 window switcher (proto surfaces.js setSurf('switcher'), .s-switch): the product carousel switcher stays (TASK-shell-build "Keep: product carousel window switcher (no change)", user plan 11-18); the proto strip of window shots is not built.
- 2026-11-19 launcher tab row (user): Emoji and Clipboard modes keep the Clipboard | Emoji | GIFs | Stickers | Symbols tab row under the search field; the proto has none. The user keeps it.
- 2026-11-19 stepper (rulebook 9.6 "two icon buttons small (24) in one capsule track, divider 1 x 12"): Settings steppers keep an editable value field between the two buttons, because their values (ms, px, %) need typed input; both dividers are 1 x 12 (component.stepper.divider).
- 2026-11-19 overview current-workspace ring (handoff.yaml:13 says 3 px accent; overview.css .ov-ws.cur renders 2 px ink, .hot 3 px accent): the render wins; the shown workspace's card has a 2 px text-primary ring, the accent ring is for a drag target.
- 2026-11-19 overview current thumb (overview.js:140 draws each window as a solid app-colour block with a shadow, a stand-in for content): the shown workspace's windows live in the main area, so its thumb draws see-through ink blocks (fill .14, rim .30); a solid block per window would hide the wallpaper under a maximized window and duplicate content the main area already shows.
- 2026-11-19 overview Spaces with a Scrolling workspace (the mockup has no scrolling case): the frame keeps the output's shape and its wallpaper fills it; the strip of windows fits inside the frame at its own smaller scale. Before, the wallpaper took the strip's scale and ended short of the frame.
- 2026-11-19 overview empty workspace (overview.css .ov-ws .empty: bare ink-2 text on the wallpaper): "No windows" sits on an island-glass capsule (Kind::Shape, whole-scene blur so it shows the thumb under it), so label_2 keeps 4.5:1 over a bright wallpaper (rulebook 4.2).
- 2026-11-19 launcher grid current cell (proto surfaces.css:92-96 draws a grey well rgba(0,0,0,.06) r20): rulebook §6 wins: the lens (white 92 % light, E1 shadow) at r16, hover one fill step (fill_1).
- 2026-11-19 launcher web row (proto surfaces.js:107-109 adds a right hint "Search the web" and an accent glyph tile): the hint repeats the title, so the row shows the title only.
- 2026-11-19 launcher and control center key focus ring (rulebook 11: 2 px ring 2 px outside the item): the launcher grid and list and the CC tile pager clip their items at the viewport, so an outside ring loses its edge on the first and last rows; the 2 px accent ring sits on the lens edge instead. Shown after arrow keys, gone after a pointer press.
- 2026-11-19 island and CC media play button (proto overlays.css:7 white .88 with a dark glyph): rulebook 9.12 (rulebook.md:676) wins: fill_2 with label_1 glyph, the same control family as the other round buttons.

- 2026-11-19 panel pour (proto openCC pour_y_share 0.5, openNC 0.4): pieces start at face_scale 0.92 with their spacing cut by the share, so rows and cards overlap in the first frames (laptop recording, CC rows ~60 apart and ~48 tall). Shares are 0.2 (CC, motion.pour_y_share) and 0.15 (NC, calendar): the rows keep their gaps the whole way. The pour moves pieces by Node::setTranslation, so a layout pass during the pour no longer snaps rows to rest for a frame.
- 2026-11-19 launcher clipboard preview (proto surfaces.js: Paste, Paste as Text, Pin, Delete): no Paste as Text. The history stores text only as text/plain (clipboard_service.cpp kTextMimeTypes), so Paste already pastes plain text; a second button would do the same.
- 2026-11-19 notification center (proto overlays.css .o-nc: header capsule and cards as separate glass pieces): one glass sheet (rulebook 9.11, user: separate pills looked worse). Cards are fill_2 with a 1 px separator edge, not fill_1: on the sheet glass fill_1 cards and their stack blended into one area (user). A back card shows only its strip under the card in front (clipped), so translucent fills never stack. The group toggle carries a chevron (down: "N More", up: "Show Less"; user asked for a "v" expand control).
- 2026-11-19 island media hover: with no album art the tile stays the neutral Label3 tile with a music glyph; the mockup gradient (overlays.css .o-art) stands in for real art and is not built as a fallback.
- 2026-11-19 island incoming call: Silence (bell-off) and Decline, not Accept and Decline: link cannot answer a call on the desktop (call audio stays on the phone). Since 2026-12-24 a phone that says it can take the call (link call_answer) gets Silence, Decline and Answer; the audio still stays on the phone. During a call: no mute, link has none for a running call.
- 2026-11-19 settings Bar page More clusters (concept A data.js): Circular avatar, Avatar border and Show file names sit in Panel look, not Where panels open: they change how a panel looks, not where it opens. Where panels open keeps one Placement, Position and Open near clicked widget row per panel, each named after its panel ("Launcher Placement"), not one combined row per panel: the three keys are separate settings with their own visibility rules.
- 2026-11-19 settings More options, wide placement (concept-a-wide.html: crumb, title and search fixed above index and content): the index runs the full window height beside the sidebar and the header scrolls with the options, as the header does on every settings page (settings_window_scene.cpp rebuildSettingsContent builds it inside the content scroll). One header pattern for all pages; the index stays fully visible.
- 2026-11-19 CC detail header (proto flow.css .dh .back class glass, .sw 44 x 26): the back button is the island glass tint and rim drawn by the shell over the sheet glass (a glass piece cannot sit on a sheet that is not pieces), without its own shadow; the switch is the one toggle, 40 x 24 (component.toggle).
- 2026-11-19 settings More index width 184, not 176 (concept-a-wide.html .body 176px): shell text renders about 4 % wider than the browser mockup (Clicks on empty bar: 126 px against 121 px), so at 176 the current row "Position and spacing" (Medium) ellipsized. Longer labels in other languages still ellipsize, as the mockup does.
- 2026-11-20 bar islands (rulebook P2 press, §9 pressed lens, bar hover pill): an island does not scale on press, and its items show no hover pill and no open-state lens (user: remove the island shrink and the circle inside the island). The opening sheet is the tap feedback.
- 2026-11-20 glass pointer light (glass_material.h kPointerLightReach, was 64): reach 128 logical px; the light adds to the rim by distance only (Gaussian, rim_pointer_boost 0.9) and bleeds softly into the band; the hairline keeps its width and the lit side never flips at the edge (user: a thicker line near the pointer read as an unrefined dash).
- 2026-11-20 CC glass tile hover: fill_1, not fill_2 (rulebook P3 one step; a glass tile rests clear, and fill_2 read as a milky wash, user).
- Link Android home (2026-11-20): a third Controls switch row "Ring" (on while the desktop rings). The approved concept-c.html has no Ring, but Ring is a shipped feature and the desktop reports it as a state, so it is a switch row like Do not disturb.
- Link Android Remote (2026-11-20): the Keys sheet's arrow, Esc, Tab and Enter keys are r16, not the mockup's 14 (R7 nested radius: sheet r28 - padding 12). The presenter has no Start key: the mockup has none; the user starts the show on the desktop. The how-to line is on_accent at full alpha, not 85 %.
- Link Android Device (2026-11-20): the identity glyph symbol is 24, not 28 (no 28 symbol token); the Notifications sub-row shows no "All except N" value (the desktop sends no per-app count).
- Link Android Settings (2026-11-20): the code-only rows (low-importance apps, full content while locked, log access method, log access, screenshots, clear synced clips, export log) live on an Advanced sub-page in the same card vocabulary; it has no mockup of its own. The keep-open live-notification preview is gone.
- Link Android Pairing (2026-11-20): the scan page has a back key, not the gear (Pairing is always opened from Home or Settings); the corner marks are r12, not 14 (no 14 radius token); the orb inner disc is hero_glyph (80) wide, not the gradient's 68; the failure card title is one fixed "Pairing did not work" over the failure text (failures carry one sentence).
- Link Android Setup (2026-11-20): titles have no desktop name (setup also runs with no desktop paired); the hero symbol is 40, not 36; "Not now" moves to the next page (Done on the last); a granted page shows Next or Done in place of Allow access; some pages have 0 or 1 check points where the facts are fewer.
- Link Android Home and Viewer (2026-11-22): a tap on the Volume slider's speaker mutes or unmutes the desktop (crossed speaker while muted); concept-c has no mute, but mute is a shipped feature with no other path. The viewer's More sheet has a Touchpad / Direct touch segmented control (user); in Touchpad mode the picture works as the pad. The picked viewer mockup has neither.
- 2026-11-20 dock Trash: a full-colour glass mesh bin asset (shell/assets/dock/trash*.svg), not §9.4's 38 px ink glyph (user picked it over the glyph; the theme's user-trash read as cheap).
- Link desktop Pair (2026-11-21): no "Pair over Bluetooth" button. Every pairing window also advertises over Bluetooth LE, and a typed code finds it, so the button would do nothing; the help text says Bluetooth is enough without a shared network.
- Link desktop Messages (2026-11-21): the label under the last sent text is "Delivered", not "Read". SMS has no read receipt and an app other than the default SMS app cannot read RCS state; the SMS delivery report is the only true signal.
- Link desktop window v2 (2026-11-27, user): running things and progress take the galaxy core gold (component.link.core), not the accent; primary buttons fill with neutral label_1. The window is a sky (galaxy) over a solid sheet plane, not a glass window; window buttons sit on the sky with no header bar. The 48 px phone name is the one off-scale type size (component.link.name).
- Link desktop Mirror v2 (2026-11-28): no "Keep the phone awake" switch, no "Open in its own window" row and no Rotate key. Link1 has no phone stay-awake or rotate input (its KeepAwake keeps this desktop awake), and the window has no second mirror window. The status line shows the stat and the keys hint ("Click the screen to type"), not the codec and latency, which Link1 does not report.
- Link desktop Pair v2 (2026-11-28): no "Pair over Bluetooth" button (see Pair 2026-11-21), no "Get Link for Android" button on Pair or the unpaired Home (no download page yet), no steps footnote (Link1 pairing has no digit-check step: the typed or scanned code finishes it). The card holds a Cancel pill when the window can go back (a paired phone, or Home). Type snaps: the title and code digits use title_1 (mockup 24 for digits), the text paragraph 13/20 (mockup 14/21), card padding and gap p24 (mockup 28).
- Link desktop window v2 Home (2026-11-28): no "Link" send tile; the Clipboard tile sends a copied link as a link, which opens on the phone. No Speaker or Touchpad live rows: Link1 reports no running speaker stream or touchpad session to the window (link-session owns both). The via line has no latency: Link1 reports none.
- Desktop widget cards (2026-12-24, approved widgets mockup): the large temperature is 48/48 light with -2 px tracking and the medium music title is 17/20 medium, neither in the type tokens. Card ink is white at 1, 0.88, 0.86 and 0.82, the current hour and the weather dot are amber #ffb84d, and skies, record and cover are painted colours of the mockup, not tokens. The curve, rules, controls and day icons use the mockup's shapes. Text grows with the text size setting only up to L: the grid box does not grow with it.
- Desktop weather and music cards (2026-12-25, contrast): painted grounds hold white text at 4.5:1 over glass on any wallpaper. A clear or partly sunny day is one blue, only lightness lowered, so its horizon is deeper than in the mockup and has no warm band; the sun is a soft disc in a halo that ends 1.6 disc radii out. Overcast and fog days are cool grey. A light cover or album ground is darker under the lines, and the large music card's next row uses 0.82 ink (mockup 0.78 and 0.72). Clouds and the sun move or narrow so they lie under no line. Rain, snow, storm, fog and overcast skies are not in the mockup and follow its style. The curve has a point every two hours to its end (the mockup's last step is three). A large music card whose player gives no next track has no next row: its cover and record grow and the text stands above the bottom padding.
- Desktop day and battery cards (2026-12-25, approved widgets mockup): the leading line of the medium day card is 20/24 medium with -0.3 px tracking, not in the type tokens. Where the wallpaper under a card is too bright for text on the module glass (these two cards, and the notices of Weather and Music), a black layer lies over the glass, only as dark as the card's weakest ink needs for 4.5:1 on the brightest tenth under it (0.48 while the picture is unknown); past days of the month rise from 0.62 ink where 0.62 does not hold there. The device, calendar and no-battery symbols of these cards, and the symbols of the Weather and Music notices, are outlines (andromeda-outline-* in symbols.toml, as the mockup draws them), not our solid drawings of those objects (rulebook 10). A calendar's colour is raised to OKLCH lightness 0.78 so it shows on glass. The timeline spans 08 to 20 when the day's events fit, else 8 to 24, 6 to 22, 4 to 20 or the whole day. A month of six weeks lists two events instead of three. A large battery card starts its device bars after the longest device name (mockup: a fixed place).
- Desktop Focus card (2026-12-25, approved widgets mockup): the time is 32/36 light with -1 px tracking, and 24/28 as "1:05:00" from an hour on; neither is in the type tokens. A circle of 80 radius that follows the corner setting as a pill does. The amber glow is the mockup's, not a token, and the black layer counts it, so a running card is darker over a bright picture than an idle one. A paused card is not in the mockup: ticks and glow stay, the symbol is play and "Reset" stands where "Focus" stood.
- Desktop quick button (2026-12-25, approved widgets mockup): it draws on and off only. A button that cannot act now (no adapter, airplane mode) keeps the off glass with its symbol at the disabled ink.
- Desktop Photo card (2026-12-25, approved widgets mockup): empty state centres the dashed frame contents on M and L; missing/unreadable/huge files and empty folders use the standard notice card on Module glass ("This photo is gone" / "No photos here" with "Choose Another"). Shapes draw their picture, mask and `kind:'art'` bevel/rim in the worker with no compositor GlassCard behind a picture; Pill uses the mockup shape picker's 5:8 aspect on square cards and full width on M, Circle centres inside M, Arch fits M height, and there is no tall 1x2 size.
- 2026-12-09 floating app sidebar (Terminal opt-in, PR #19): the rulebook has no recipe for a sidebar that floats in a wide window. It overlays the content as an opaque solid_regular card (component.window.card_radius, stroke hairline, E3 shadow) below the caption, shows after the pointer rests floating_sidebar_show_ms inside the left floating_sidebar_edge, hides floating_sidebar_hide_ms after it leaves, and fades in with a floating_sidebar_slide slide (tokens in component.window). The sidebar toggle flips what is shown; showing by toggle pins it, and the pin is saved (user 2026-12-09).
- Notes time panel (2026-12-24): the quick-day segments keep 4, not 12 (§9.6 text inset), beside their names. The approved mockup is 248 wide, where "Tomorrow" has about 5 at each side; the panel grows only when a name would have less than 4.
- 2026-12-25 read aloud island card (accessibility-2.html screen 6, 400 wide): the card keeps the island's one activity width (360), so it does not change width against every other activity.
- 2026-12-25 live captions source (screen 9): the header button switches between Computer and Microphone instead of opening a menu. A menu grabs the keyboard, which the panel never does.
- 2026-12-25 Settings speech rows (screens 5 and 11): the Read Aloud row shows the voice's name only after a speech page asked for the list, so opening Accessibility starts no speech service. The Languages footnote says nothing about which computers a language needs: the service's list carries no such fact.
- 2026-12-26 desktop widget gallery fold button and pill: the mockup has no fold control; the gallery head carries a 32 x 32 round icon button (`chevron-down`, `component.desktop_edit.button_height`, `size.symbol`, `fill_1` / `fill_2` hover) at its trailing end, and folding turns the gallery into a 48 px tall `Notice` glass pill at bottom middle (`component.desktop_edit.panel_height`, min width `component.desktop_edit.button`, `space.p16` padding, `chevron-up`, `space.p8` gap, "Widgets" in `type.body` SemiBold, `fill_1` hover).
- 2026-12-28 desktop widget settings panel: the approved widgets mockup has no panel for a widget's settings. It is a popover (§9 popover: r 20, p 12, menu glass) of `component.desktop_edit.style_width` beside the widget, on the side with room and never over it unless the screen is too small, with rows of `component.desktop_edit.style_row` that are those of the widget inspector. It opens from a gear after the S, M and L of the size popover and takes that popover's place.
- 2026-12-30 desktop To-do, Nepali calendar, Countdown, Phone and Recent files cards: the approved widgets mockup has none of them. They use the cards' own type, inks and grid. The field of a To-do card is a pill of white at 0.14 on the card's glass, not `Input`'s frame, which has no form on module glass. Saturdays of a Nepali month are a light red (255, 168, 158) that holds 4.5:1 on the darkened glass, as the days off of a printed Nepali calendar are red.
- 2026-12-28 desktop Notes card: no mockup; it follows the "Your day" card (title 16 from the top, body lines, `white` inks). Checks are 16 white rings, filled when ticked, with a 24 target on M and L; the S card is one button, so nothing on it is ticked. Amber marks only a line whose day or time has come.
- 2026-12-29 full-width bar with a thin body: the rulebook gives it no edge and no least contrast against the wallpaper. Its body and capsules are a tint of 10 to 16 % in the tone of the text, so over a dark or a bright wallpaper only the text and symbols show, as before in dark mode. It keeps this look: no border, no fill step.
- 2026-12-29 desktop widgets in place: the approved widgets mockup changes widgets only in the editor. A widget now also moves by a drag on the desktop (threshold and dashed place frame of the editor, `component.desktop_edit`), and a right-click on it opens a context menu (§9 menu) with its sizes, "Settings…", "Edit Widgets" and "Remove Widget".
- 2026-12-29 desktop widget editor and the chrome: the editor covers the bar, the dock and windows until it closes; the mockup draws it under both. Its gallery is lower than in the mockup (`gallery_height` 228) with previews of `preview_height`, and a category lists sizes and looks as tiles of their own.
- 2026-12-29 System, Month, World clock, Volume, Button and Text cards: no mockup. They follow the approved cards: Module glass, 16 inset, card inks, amber only for what needs a look (a meter from 90 %, today).
