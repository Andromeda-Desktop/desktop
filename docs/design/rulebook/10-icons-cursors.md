## 10. Icons and cursors

- **Symbols:** Tabler outline (shipped, `noctalia-tabler.ttf`), 24 grid, stroke 2, round caps and joins. Sizes per §2.1.
  The filled variant shows only an on-state. Colour: label_1 in controls, label_2 when secondary, accent_text only
  in the lens or an on-state.
- **App icons:** from the icon theme, never masked or re-shaped; sizes per §2.1; a contact shadow E1 under icons of
  48 or more on glass.
- **Cursors:** one theme at a time, size 24 x ui_scale. The system theme is the default; six of our own (Nib, Ink, Pearl,
  Outline, Glass, Orbit; `shell/cursors`) are choices in Settings, never on by themselves. Orbit wears the accent at
  rest, against §4.1, because the user picks it (user, 2026-12-22). Arrow on every control; the hand only on text
  links. I-beam in text, resize cursors on window edges, grab / grabbing on drag handles. Busy (arrow + spinner) from
  an app launch until its window maps or 5 s pass.

