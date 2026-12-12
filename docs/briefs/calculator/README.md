# Brief: Andromeda Calculator (build)

For an agent working in this repo. Written 2026-12-12. Read `docs/briefs/rules.txt` first (the repo rules;
CLAUDE.md and docs/*.md are not on GitHub); they win. The user approved the design on 2026-12-12 ("yup nice can be
improved") and asked for it to be built. Clock and Calendar come later with their own briefs.

## Goal
A first-party Calculator (app id `dev.andromeda.Calculator`) on libdesk-app for quick sums, scientific, programmer
and conversion (units and currency) work, with **no modes**, a history you can reuse, and typing as fast as
clicking. It opens as a small floating window for quick tasks and grows into the full calculator when widened.

## The design (picked by the user)
- Mockup: `page.html` (open it from this folder; it loads `../../design/tokens.css`), renders
  `shots/page-light.png` and `shots/page-dark.png`. Earlier wireframes, for context: `wireframes.html`
  (`shots/wireframes-e-f.png`): the user picked F (layer key) over E (slide-in panel).
- User's words, 2026-12-12, in order: "the mode switcher feels bad", "calculator should spawn compact right for
  quick floating tasks ?? expand can be done though", "F but depends on the size right", "On enough size they can
  expand".
- **Opens compact and floating** (320 x 556 logical px). Built-in compositor rule like the PiP one:
  `compositor/src/config/resolve.cpp` (search `dev.andromeda.Player.PiP`) sets `defaultFloating` for
  `dev.andromeda.Calculator`. The expand button in the caption and an edge drag both widen it; the size is remembered
  (AppWindow StateStore); collapse goes back to compact.
- **No mode switcher.** What you type decides what shows:
  - a currency or unit result shows conversion chips (other common targets) and, for currency, "Rates of <date>";
  - a programmer value (0x / 0b / 0o literal, bit ops) shows the HEX / OCT / BIN readout under the result; the row of
    the base you type in is marked; each BIN bit flips on click (the "bit grid"); the word size 8/16/32/64 and
    Signed sit in the display's top row;
  - trig shows the DEG / RAD switch in the display's top-left.
- **Keypad layers by width** (width decides, never a mode; thresholds in logical px at the current `ui_scale`):
  - compact: one layer (basic, functions, programmer); the outlined bottom-left layer key names the next layer
    ("f(x) ›", "Prog ›", "123 ›") and its dots show the current one;
  - medium (about 600): the digits always stay, one second layer beside them; the layer key flips only that one
    (functions <-> programmer);
  - wide (about 1180): all three layers side by side plus the 240 history sidebar (search, Pinned, Today, Yesterday);
    no layer key.
- **Display:** the tape (last lines) above the result; while typing, the expression is the large line and the
  preview is small under it; after Enter the result is large. A tape or sidebar row inserts its result (click) or its
  expression (Alt+click) at the caret.
- **Key tiers:** digits strongest (card fill), functions quiet (fill_1), AC / ( ) / % / backspace in between
  (fill_2), operators accent tint, `=` solid accent. Keys are 48 high capsules (large buttons, rulebook 9.5).

### Improve while building ("can be improved")
Keep the structure above; polish inside it, and show the user before/after renders for each change:
1. The empty top half of the display in compact windows with a short tape: decide whether the tape grows to fill it
   (more history lines) or the display shrinks and the keypad keys grow.
2. Wide window: the sidebar repeats the tape; the mockup drops the tape there. Check that this still reads.
3. Layer key: try a press-and-hold that shows all three layers as a small popover to jump directly.
4. Compact width at `ui_scale` 2 and `corner_radius_scale` 0 and 2: every label fits, no key below 40 high.
5. Light theme over a bright wallpaper: operator tint and glass contrast (the critic flagged both as weak before
   the last round).

## Scope (all of it; cut nothing)
- Basic: digits, + - x /, %, sign, clear and backspace, parentheses, full expression line (not one operand at a time).
- Functions: trig (deg/rad), 2nd (inverse and hyperbolic), powers and roots, log/ln, factorial, 1/x, |x|, EE,
  Rand, constants (pi, e), memory (MR, M+, MC).
- Programmer: hex/dec/oct/bin together, word size 8/16/32/64, signed/unsigned, AND OR XOR NOT NAND NOR, shifts and
  rotates, mod, the clickable BIN bits.
- Convert: units (length, mass, temperature, area, volume, speed, time, data, energy, pressure, angle) by typing
  ("5 km to mi", "100 °F to °C") and via the `unit` key (a popover picker that inserts "to <unit>"); currency from
  the launcher's free libqalculate sources (ECB, floatrates, fawazahmed0 currency-api, Coinbase, mycurrency,
  nbrb: user 2026-12-12 "Keep the free sources"), with the rates' date shown.
- History: each result kept with its expression; reuse either; copy; pin; search; clear; 1000 entries max; kept
  across restarts.
- Keyboard: typing works without focusing a key; Enter evaluates, Esc clears, Ctrl+C copies the result, Ctrl+V
  pastes an expression, Up/Down walk history, Tab or Ctrl+L cycles the layer (compact/medium), Ctrl+H toggles
  history; every command in the app's command table (menu, shortcuts, launcher actions, a11y).

## Edge cases (each handled)
- Huge or slow input (10000!, 2^2^30, factor of a 60-digit number): evaluation runs on a worker with a timeout; the
  window keeps responding and shows "Takes too long" with the input kept.
- Division by zero and domain errors (sqrt(-1) in real mode, log 0): a plain message under the line, never "NaN".
- Very long results: scroll the result line; copy gives full precision; scientific notation past 15 digits.
- Locale: decimal-comma locales type "," as the decimal point; separators follow the system locale.
- Programmer overflow wraps at the word size and says so; a smaller word size truncates visibly.
- Currency offline or never fetched: show the date of the rates used, or "No rates yet"; a rate older than 7 days
  says so. Unknown code: "Unknown currency". Unit mismatch (m to kg): "Can't convert length to mass".
- History: oldest dropped past 1000; a corrupt history file starts empty and keeps a `.bad` copy.
- Paste of non-math text: kept as typed, the error shown, nothing lost.
- Engine module missing or of another version: one engine, no fallback evaluator; the window says "Calculator
  engine missing" with the package name.
- Second launch focuses the open window (DeskApp single instance).
- A stale result (slow evaluation finishing after newer input) never replaces a newer one.

## Engine and owners (read before code)
- Evaluation today: libqalculate behind `CalcEngine` (`shell/src/launcher/calc_engine.h`), built as the module
  `noctalia-calc.so` (`shell/meson.build`, search `noctalia-calc`) and loaded with dlopen by the launcher's
  `MathProvider` (`shell/src/launcher/math_provider.cpp`). libqalculate is GPL-2.0-or-later (its source header).
- Apps cannot link shell code, so the engine moves to one shared place both the shell and the app link or load
  (a small library or subproject, installed once). One evaluator for the launcher and the Calculator; no copy.
- libqalculate keeps one global `Calculator`: one worker thread owns it. The main thread posts the latest
  expression (latest wins, one pending) with a sequence number and gets a result event; older sequence numbers
  are dropped. The engine API gains settings (angle unit, base, word size, signedness) and a rates-date query; bump
  the module's version suffix.
- This also fixes a launcher bug: the launcher evaluates on the shell main thread with a 200 ms timeout
  (`math_provider.cpp` evaluate path, `calc_engine.cpp` timeout). After the move, the launcher posts to the same
  worker.
- Exchange rates: one fetcher. The shell already downloads them (`MathProvider::refreshExchangeRates`, shell
  HttpClient) into libqalculate's rate directory. Add a method on the shell's `org.andromeda.Shell1` interface
  (`shell/src/dbus/andromeda/shell_service.cpp`) to ask for a refresh; the Calculator calls it when rates are older
  than a day, then reloads the files. The app never downloads on its own.
- App frame: `DeskApp` (`libdesk-app/src/app/desk_app.h`: single instance, state, command table) and `AppWindow`
  (`libdesk-app/src/app/app_window.h`: StateStore size, `contentFollowsSize`, size requests). Start through the
  `andromeda-appd` zygote with a normal start as fallback, like Files, Viewer, Terminal and Player.
- History persistence: the app's StateStore or one file under `$XDG_STATE_HOME/andromeda/calculator/`, written
  atomically (temp file + rename), off the main thread.

## Perf (rulebook §16; worst-case data)
- Cold start to first frame <= 150 ms on the HD 520; the engine and its definitions load on the worker after the
  first frame (keys typed before it is ready queue, the line shows them).
- Key to updated line: the next frame. Result: the next frame for evaluations under 1 ms; otherwise the old result
  stays until the new one lands; never a frozen window. Main-thread work per frame p99 <= 4 ms with 1000 history
  rows (the sidebar list is virtualized).
- 10000! or a pathological input: D-Bus ping to the app answers < 20 ms throughout; timeout at 2 s.
- Idle: 0 frames and 0 wakeups over 10 s (no caret blink timer while unfocused; the caret blinks in the frame loop
  only while focused, or does not blink).
- Memory: measure PSS once after libqalculate loads its definitions and set the budget in the spec from that
  number; the launcher and the app share the same definition files on disk.

## Acceptance checks (write them before code)
- A1 typed "2+3*4" Enter shows 14; history gains "2+3*4 = 14".
- A2 "10000!" keeps the window answering (D-Bus ping < 20 ms during evaluation) and ends in a result or "Takes too
  long" within 2 s.
- A3 "1/0" shows the error text, no crash; the next input works.
- A4 "0xFF AND 0x0F" shows 15 with HEX F and BIN 1111; word size 8 with 255+1 shows the wrap.
- A5 "5 km to mi" = 3.10686 mi; "100 °F to °C" = 37.7778 °C.
- A6 with rate files present, "100 EUR to USD" gives a number and the rates' date; with them removed and offline,
  "No rates yet".
- A7 history survives a restart; the 1001st entry drops the oldest; a corrupt file starts empty.
- A8 de_DE locale: "1,5+1" = 2,5.
- A9 cold start to first frame <= 150 ms on the HD 520.
- A10 idle window: 0 frames and 0 wakeups over 10 s.
- A11 a new launch opens compact and floating; widening to medium and wide shows 2 and 3 layers; the size is
  remembered across restarts; at `ui_scale` 1, 1.5 and 2 the layer count follows the logical width.
- A12 the launcher's math gives the same results as before the engine move, and no longer evaluates on the shell
  main thread.

## Rules that apply
- UI work order: mockup (done), spec, build, then a 1:1 screenshot compare with the mockup crop before commit,
  headless or in `just dev-nested` with the mockup's wallpaper (`assets/`).
- Every mockup change passes `just design-check`.
- UI values come only from `protocol/glass_material.h` and `protocol/design-tokens.toml`; it must work at any
  `ui_scale` and `corner_radius_scale`.
- Apps use only libdesk-app, preview and D-Bus API; core never depends on apps.
- Linux-only calls stay in the platform layer (libdesk-ui cross-compiles for macOS: `just macos-check`).
- Lean dependencies: libqalculate is already a dependency (the launcher); add no GTK or Qt.

## Steps
1. Spec: `apps/calculator/` layout, the engine move, the D-Bus refresh method, the states (engine Loading -> Ready |
   Missing; expression Idle -> Evaluating -> Result | Error | Timeout; rates None | Fresh(date) | Stale(date)), and
   the Perf block with the measured PSS. Show the user.
2. Engine move to the shared place, worker thread with sequence numbers; launcher switched to it (A2, A12).
3. The app: window, display, keypad layers by width, history, keyboard, the floating rule (A1, A3-A5, A7, A8, A11).
4. Rates refresh over D-Bus and the rates date (A6).
5. Polish round from "Improve while building", screenshot compare against `page.html`, perf checks (A9, A10).
6. Packaging: desktop file, icon, launcher entry, appd registration; release with the libdesk apps (rules.txt,
   release versions).
