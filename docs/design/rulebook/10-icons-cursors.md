## 10. Icons and cursors

- **Symbols:** Andromeda Symbols, our own drawings (`andromeda-ui/data/symbols.toml`; user, 2026-12-22), on a 16 grid for
  16 px. Sizes per §2.1. Colour: label_1 in controls, label_2 when secondary, accent_text only in the lens or an
  on-state.
  - An object is a solid shape; an action (arrow, chevron, plus, check, close) is a stroke of 1.7 to 2. Every corner,
    cap and join is round. Detail is cut out of the solid, 1.3 to 1.7 wide.
  - Two layers at most: the front solid, the back or secondary part at 40 %. An unlit part of a level (Wi-Fi arc,
    volume wave, battery body) is at 32 %.
  - Off is the same symbol with one slash and a clear gap beside it. A toggle that marks an item (star, pin) is a
    stroke when off and solid when on.
  - A new icon is drawn into symbols.toml under its Tabler name. Tabler (`noctalia-tabler.ttf`) only covers names with
    no drawing: the glyph picker, plugins and brand marks.
- **App icons:** from the icon theme, never masked or re-shaped; sizes per §2.1; a contact shadow E1 under icons of
  48 or more on glass.
- **Cursors:** one theme at a time, size 24 x ui_scale. The system theme is the default; six of our own (Nib, Ink, Pearl,
  Outline, Glass, Orbit; `shell/cursors`) are choices in Settings, never on by themselves. Orbit wears the accent at
  rest, against §4.1, because the user picks it (user, 2026-12-22). Arrow on every control; the hand only on text
  links. I-beam in text, resize cursors on window edges, grab / grabbing on drag handles. Busy (arrow + spinner) from
  an app launch until its window maps or 5 s pass.

