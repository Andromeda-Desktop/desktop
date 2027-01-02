## 8. Layout and composition

- **Bar:** islands 32 high at the chrome gap (8) from the screen edge. Windows start at 8 + 32 + 8 = 48 from that edge.
- **Islands:** left two (launcher + workspaces, then the app), center (rest pill, morphs), right two (tools, then status).
  Each island is its own glass capsule; no full-width bar. The app's island alone changes with the app and ends at 200; a longer
  name is cut and its tooltip gives it whole (user, 2026-12-23).
- **Tools (every layout):** what the user reaches for sits apart from the state of the system: tray apps, Shelf,
  clipboard, capture (user, 2026-12-23). The tray is first, so an app coming or going moves none of the others. The
  Shelf says how many files it holds and takes files dropped on it; the clipboard shows a check for 1.5 s after a copy,
  and its tooltip gives the last text, not while the screen is shared. A bar whose user rearranged any lane gets no
  tools: it stays as it is (user, 2026-12-24).
- **Taskbar (Windows layout):** nothing on it moves or resizes because of what is open or running (user, 2026-12-23).
  Start keeps one place, set by the bar's width alone; apps are added after it. Left of Start are fixed places of
  160, 8 apart, 12 from the edge and 16 from Start: none below 1112, one from there, two from 1280, three from 1448,
  four from 1616.
  Search is a pill from 1800 up, a cell below that. Live content appears only inside those places.
  A bar whose user put something else left of Start keeps its icons centred, as before (user, 2026-12-24).
- **Show Desktop:** the eye of the logo, 28 x 14 beside symbols of 16, in the logo's own colours in light and dark (user,
  2026-12-27; replaces an 8 px strip behind a hairline). At rest it is closed in the logo's smile, under the pointer it
  opens on `fade`, and a press makes it blink; under reduced motion it changes at once. It is its own hover state, so no
  fill lights behind it. Its target reaches the end of the bar, at either end. Only the Windows row comes with it; Settings adds it to
  any other bar (user, 2026-12-28).
  "Moves on Its Own" (on; `bar_eye_mind.h`) gives it moods (user, 2026-12-31). The smile stays its rest, so an eye at rest
  or asleep draws nothing and holds no timer:

  | When | The eye |
  |---|---|
  | every 5 to 8 minutes, on the minute the bar draws anyway | opens, looks to each side, blinks (2.9 s); in the outer 15 % of the bar it looks into the screen twice instead, never off it |
  | the same from 11 PM to 5 AM | nods off, starts up, nods off again (7.3 s) |
  | the pointer moves on the bar | looks at it, in seven steps from side to side; back to rest 4 s after it stops |
  | a notification comes | looks at its corner, blinks; several at once are one look |
  | 2 minutes without a touch | gets sleepy and sleeps; when the user is back it wakes with wide eyes and two blinks |
  | a password box is open | shuts its eyes |
  | a Focus timer ends, the battery is full | turned-up eyes for 2.2 s |

  Looks run on `snap`, wide eyes on `release`, lids on `morph`, faces cross on `fade`. The pointer on the eye and a press end every
  mood in the same frame. It keeps still under a fullscreen window, in power saver, in Do Not Disturb or a Focus, while the
  screen is shared or recorded, and with reduced motion.
- **Live places:** at rest they say, in this order, what the user left (as beside the clock), the weather with its next
  change, the next event, and a Focus one press away; with fewer places the Focus stays out first, then a distant event,
  then the weather, while an event at hand or a running Focus goes before all (`live_rest_plan.h`). Each is a soft plate
  (fill_1, r 12), so a button belongs to its words. A running thing (call, recording, timer, paused job, file job, transfer,
  planned shutdown) takes an empty place, then the last one that rests, and keeps it until it ends; the next one waits as
  "+1". A call, a recording or a timer never waits: the least important job that shows makes room. Faces cross in place on fade / fade_out,
  the ring is accent, and the place under the pointer never changes. A bar with places shows no activity card, except
  for a ringing call.
  While the screen is shared or recorded a place names nothing: "Phone call", "Paused job", "Event", and no tooltip
  (user, 2026-12-24).
- **Stats (every layout, off at first in the macOS one):** the computer's numbers, in the bar all the time: up to three plain values without names, in the
  user's order, by default processor load, memory in use and processor temperature ("12%", "24G", "54°"). Before each stands
  its symbol from the symbol set, 16 square: a chip, a stack for memory, a graphics card, a thermometer, a pair of arrows for
  the network. A symbol says what the number is and never fills up (user, 2026-12-27). The sign
  behind the digits is small, in label_2. A temperature turns to the warning colour from 95° and back under 90°; nothing
  else changes colour. Their names are in the tooltip. The first symbol stands 9 from the start and the last value 9 from
  the end, whatever they say, 8 apart at their usual width; that width comes from the widest usual value of each, so the pill never moves while they change. A value
  this computer cannot read is left out; one that stops for a while (a graphics card asleep) says "–". A press opens the
  card: the processor's temperature large with a word for it (Cool under 60°, Warm under 80°, Hot from there) and the power
  drawn on battery, how busy the last minute was as one line, the processor, the graphics and the memory as three small
  pieces with a level each, the power mode, the three apps that use the most, and the way to Activity (user, 2026-12-27);
  a right-click picks the values, three at most, and a fourth waits until one is off (user, 2026-12-25). While a
  game is open the pill shows a set of its own, by default the frame rate after a gamepad and the graphics temperature
  (the processor's where the graphics have no sensor); the values fade out and the others in, and back when it closes. They
  are read every 4 s, every 10 s on battery, and not at all under a fullscreen window. They stand before the clock in
  the islands bar, in the first place left of Start on the taskbar from two places up, and before the live capsules of
  the macOS bar, which have one capsule less beside them below 1920. A new macOS bar has them turned off, because a menu
  bar has no pills (user, 2026-12-28); Settings › System Bar turns them on.
- **A game in the stats card:** while a game is open its card starts with the game: how fast it draws, its 1% low and the
  slowest frame of each tenth of a second as a line, where an orange dot is a stutter. Then a frame limit (whole parts
  of the display's rate, kept for each game), the volume of the game and of the voice chat when they play something,
  a screenshot, a recording, the microphone, and Close Game, which asks for a second press. Nothing in it moves when a
  value changes. It reads the frame rate once a second, and only while it is open.
- **Around the game:** Super+G over a fullscreen game makes its picture 65.5% of the display in both directions, 13.2% from
  the top, and puts the same tools around it: its name, Back to Game and Close Game above, what it does and the
  computer's readings on the left, the volumes on the right with this game's own picture (Usual, Smooth, Fast) and Show
  FPS under them, the frame limit, the screenshot, the recording and the microphone below. Everywhere else the desktop is blurred under `card` at 60%. The game keeps its size, is told nothing
  and draws on; Escape, Super+G or a press on it goes back, and a crashed shell gives it the display back too. With a
  game in a window, or none, Super+G opens the stats card (user, 2026-12-25).
- **Beside the clock (islands bar):** the stats before it, a live pill as wide as its words (up to 160) after it, 8 from it. The clock
  is at least 160 wide with the time in it and as wide as its content with a song; it grows for its date, its song and its
  cards, and the pills glide aside (user, 2027-01-02); the clock stays in the middle of the screen. A live pill springs to
  the width of new words, grows from a round as it comes and fades with its glass as it goes. The playing song is in the
  clock, so no live pill repeats it; a paused one is theirs. With one of the two turned off, the clock and the other stand in the middle as
  a pair (user, 2026-12-27). The live pill says the most urgent of everything (user, 2026-12-25): what the
  user started (a timer, a copy, a transfer, an install, a paused job), a login code (2 min), an event from 60 min before
  to 10 min in or a Focus with an end, a finished download (5 min), the song, rain within two hours, a meeting that goes
  on, the last file. Only without a file it says how long it stays free or dry, or offers a Focus. While something runs, a
  code or a download waits as "+1" and is in the card. A user can put a second live pill (`live_left`) before the clock:
  then that one holds what they left, and the one after the clock what is ahead: what
  the user started, an event from 60 min before to 10 min in, rain within two hours,
  a running Focus, how long a meeting lasts, then how long it stays free or dry, with a Focus of 25 min one press away
  (user, 2026-12-23). The offer never replaces a Focus or Do Not Disturb that is on: the pill names that one. A pill
  is never empty for show: with nothing true to say it is not drawn, and its room stays, so the clock never moves. The
  words change under the pointer to what a press does; only a running thing has a button. Names are left out while the
  screen is shared or recorded, and a login code is not shown at all; it leaves the pill as soon as it is copied, wherever
  that was (user, 2026-12-24). The clock keeps a call and a recording,
  and its cards open under it (§9.2).
  A bar whose user rearranged any lane gets neither the pills nor the tools: it stays as it is (user, 2026-12-24).
- **Timers (every layout):** all timers share one pill, place or capsule, which says the next to end and, from two on,
  how many in its ring: "Tea 6:12", "1h 04" from an hour on, without a name the time alone; in a place "Tea" over
  "6:12 left". Its button pauses; paused, the ring and the name are label_2,
  and it stays 4 s before the next to end takes over, so a second press goes on with the same one. Ended, it says "Done" beside a bell on an
  accent round, and its button (a check) stops it. In Andromeda it keeps the pill after the clock until the last timer is
  stopped, before an event and before other running things, which wait as "+1" (user, 2026-12-23). It never shows in the
  clock's island while it counts; when it ends, its notice opens in the corner (§9.11). A press opens the timer card at it (§9.2).
- **Live capsules (macOS layout):** what runs, in capsules 24 high before the tray, as wide as their words up to 160, 8 apart: two from 1600
  up, one from 1280, by the bar's width alone. A capsule springs open as it comes, to the width of new words, and shut as
  it goes, and the one beside it glides along (user, 2027-01-02). One line, ends 12, everything round 20 with an inset of 2. The first thing that
  runs takes the capsule beside the tray, and one that ends takes its capsule with it: with nothing running the bar has
  none, and no room for one either (user, 2026-12-28). "When Nothing Runs" in their settings keeps them all the time: then
  the first says what the user left, the second what is ahead; one alone says what is about to happen, else what the
  user left.
- **Narrow bars:** a pill, place or capsule without room for its words becomes its symbol alone, as wide as high, with the
  ring while something counts. A press opens the card of everything live. Pills from 968 to 1224, places from 992 to 1112,
  the capsule below 1280. Nothing live floats over windows in its stead, except a ringing call, and that not while the
  card is open. A side bar has no pills: its clock shows what runs. The clock always keeps 104 for the time: the date
  goes first, and while music plays the title, then the cover, then the waveform. The app's name is cut, then left out.
  Where a side pill takes the middle of the screen, the clock steps aside into the free room.
- **Sheets under islands:** 8 below the island, aligned to the island's outer edge (right sheet: right edges equal).
- **Dock:** 8 from the bottom edge, centred, or a pill of the panel (§9.4). Windows end 8 above it when it is not set to hide.
- **Tiling:** 8 between windows and between a window and the screen, bar or dock. Maximize keeps the 8 gaps and the
  radius; fullscreen removes both.
- **File jobs in a bar:** a copy or move shows from whichever app started it. When it waits for an answer, its place names
  the file and says "Asks you": the shell never answers for that app. While the screen is shared or recorded no file is
  named (user, 2026-12-24).
- **Window content:** page padding 24; content column max 640 for forms (a Settings page is not one); beside a sidebar it starts one page padding right of the sidebar and spare width stays at the far end (user, 2026-11-19: a centred column left an empty band at the sidebar); without a sidebar it is centred; group gap 24.
- **Settings** (user, 2026-12-27): one sheet of window glass, sidebar and page alike, with no card behind the page; a
  0.5 stroke line stands between them. It opens as its own floating window, 1160 x 922 or what the screen has room for, in
  every window layout; a window rule of the user wins. The first screen shows every page at once in five columns under a
  picture each, every name with its symbol; a taller window gives its rows and gaps more air, never an empty foot.
  - Sidebar w 320, p 16: the search field (h 40, capsule), the user's picture and name (h 56, opens Users and password),
    then every page (rows h 34, r 10, symbol 16, 14 apart; groups 8 apart). A short window makes the rows lower before
    it scrolls. The sidebar never moves.
  - A page is one column, at most 840 wide, centred in the room beside the sidebar; never two columns of settings, however
    wide the window is. Its title is title-1. Rows (h 52, name first, control at the end, hairlines between) stand in
    groups on fill_1, r 14, 24 apart, with a quiet name over each group and its rare settings behind "More" at the end
    of that line. A choice of looks is a row of pictures, at most four side by side; a fifth starts a new
    row in the same columns.
  - What belongs together is one page: Desktop layout holds the four layouts, then the bar and the dock with their
    common settings; each one's More opens the rest. Windows are a page of their own in the sidebar (user, 2026-12-28);
    Desktop layout says how they stand and leads there. Battery starts with the level, the time left, the power modes
    and five figures, then the level over time, then the apps that used it.
- **App windows** follow §9.17: flush columns for places, items and page.
- **Document apps** (Viewer, Terminal, Files), until their redesign to §9.17, share one chrome: glass window, sidebar (w 240) on the glass, content
  in a card r 16 inset 8 under one 44 caption. The chrome above the content is one band; no title bar repeats the
  document name (user, 2026-11-16). Files keeps a second fixed band below it: the tab strip,
  which shows with one tab too, so opening a second never moves the files. A tab is as wide as its
  name, at most 240, with the room of its close button kept while it is alone; with too little room the widest give
  way first (user, 2026-12-28).
  In the Viewer the caption keeps what every document needs in one place, whatever tool is in hand: Undo and Redo before
  the name, and at the end Print, Share and Save last. Save is a split capsule, accent while there are changes and
  fill_2 without; the button beside it saves a copy, and Share only shares (user, 2027-01-02).
  Its tools stand on one bar over the lower edge of the pages, in the same places whatever is in hand, with page, zoom and
  view on a second capsule beside it (user, 2027-01-02). What the tool in hand can be set to is on a strip 8 above the bar.
  Words that are chosen get a bar of their own beside them. What a task finds or offers as a list (Hide) is a panel 264 wide
  at the right; the sidebar stays as it is.
  A Word file has the same two capsules; the first says how the words at the caret look: font, size, bold, italic, underline,
  color, alignment. Font and size are wells of a fixed width, so that nothing moves while the caret goes through the text.
  The caret and what is chosen move in the same frame as the letters.
  **Office mode** (a Word file, the button Office or Ctrl+F1; user, 2027-01-02) has a frame of its own. A band in the color
  of the card spans the window, over the sidebar too: the caption at the place it has in the card, the sections by name
  (28), and the tools in two rows of 32 with 4 between, in groups with a hairline between them. Clipboard, letters and
  paragraph are always there, and only the group at the end changes with the section. The open files are tabs in the
  caption, for a PDF in the same window too, so the sidebar under the band holds the pages alone. The page, reading aloud,
  the view and the zoom stand in a line of 32 at the window's lower edge, so nothing lies over the text. The line in view,
  Undo, Office, Share, Save and the window buttons stay where they are on the screen when the mode changes.
  The styles of the file stand as cards in both rows, each with letters in its own look on white paper and the one at the
  caret marked; what the other tools leave is theirs, so their number hangs on the width alone, and the place is taken
  before the file is read. Names of tools go before the fourth card; the last card shows the style at the caret. In one
  row the spare width takes more tools, always in the same order. Replace is a small panel that stays while the places
  show on the page one after the other. The format painter goes to the word that is pressed or to what is selected next.
  What is on is tinted (the accent at 16 %), since several are at once. One width always has one form, whichever section is
  open: first the names go, then the second row, where the rest is in the menus beside what stays.
  One field finds words in the text and tools, by what people call them, in English and Nepali: the places in the text show
  in the sidebar, the tools under the field (Alt+Q puts the best one in hand, Ctrl+F the next place). A panel over the
  page (colors, fonts) is solid: nothing of the page shows between its choices. Colors stand in eight columns under their
  name, with a ring on the one in use, and More colors mixes any other.
  **Office** in the launcher is the same app with that frame from the start: a page with new documents and the last files. A
  new document has no place until its first save, which asks for one.
- **Sidebars never collapse for good:** each has a toggle in the caption (F9) and a key that reopens it into its main
  task (Ctrl+F opens the Viewer sidebar with focus in search).
- **Narrow windows keep a strip of the sidebar** (user, 2026-11-08 and 2026-12-28), in every app, from the shared window:
  under 760 the sidebar is a strip 56 wide with its symbols, and the content keeps the rest. When the pointer rests on
  the strip for 200 ms, the whole sidebar opens from it over the content, which does not move, on spring.open; 250 ms
  after the pointer leaves, it folds back on spring.close. A sidebar of places (Files, Terminal, App Store, Time, Player,
  Notes) unfolds in place: every symbol stands where it stood, so a click aimed at it still lands. One of sections (Text
  Editor, Viewer) opens beside the strip at the section whose symbol the pointer is on. A click on a symbol acts at once.
  F9, the caption's button and the search key open it to stay until something in it is chosen, Escape, or a press beside
  it; a menu, a drag, a name being changed and typing in its search hold it open. Its card is solid_regular, r 16, with
  the stroke hairline and the E3 shadow. With reduced motion it fades.
- **Content that appears on input** (search results, filters) takes an existing slot and never pushes siblings: in a
  sidebar it becomes one more choice of the list switch; everything above the switch keeps its position.
- **Pane commands:** a command surface that acts on one pane (Terminal palette, Ctrl+Shift+P) docks to the bottom of
  that pane: a 40 line (r 8, inset 8), results card above it (r 12, p 4, rows 32 r 8, lens on the current row), list
  read upward; only that pane dims. A pane narrower than 400 docks the line to the window bottom at full width. Where one table holds
  a window's commands (Files), the palette covers the content and lists all of them; one that cannot run now is dimmed and says so.
- **The More menu ("…") is short:** up to six commands people open it for, then one submenu per group with something
  to run now. A menu past ten rows is a list to search: the palette, and the shortcut sheet on F1, hold the rest.
- **Settings, System bar:** what the bar shows stands in one group, a row for each part with its name first and its
  items after it in columns of one width (at least 192), on fill_1 and never over the wallpaper. An item is its symbol
  and its name. Under the pointer or the keyboard it alone gets a plate (fill_2, r 8) and its ×; adding is a + at the end
  of each row. A group goes by what it holds ("Network, Volume, Battery"), and what is turned off says "Off" at half strength.
  A dragged item leaves the card (E3) and the others make room for it; the hint under the group becomes "Removed …" with
  Undo, so nothing jumps (user, 2027-01-02).
- **Settings, Games:** three pictures say how games feel on every display: Smooth (whole pictures), Fast (each frame at
  once, which can tear) and Cool (60 frames a second at most). Under them the key of the game tools, the games that were
  played with a frame limit each, and what the stats pill shows while a game is open, in the rows of the Bar page. The
  page says only what is so: a game shows once it was played, because its limit goes by the id its window has.
- **Settings More options:** rare rows sit in named clusters with an in-page index (Changed filter, changed dot,
  scroll tracking). Opening More shows only that view. At window width >= 1400: main sidebar + More; below it the
  main sidebar hides and the More index takes its place, with a back link on top.

