## 4. Colour

### 4.1 Roles

Labels and fills are black (light) or white (dark) at an opacity, so they work on any plane and on glass.

| Role | Light | Dark | Use |
|---|---|---|---|
| label_1 | #141418 92 % | #f4f4f6 92 % | primary text and symbols |
| label_2 | #141418 72 % | #f4f4f6 62 % | secondary text (>= 4.5:1 on every plane) |
| label_3 | #141418 48 % | #f4f4f6 38 % | placeholders, disabled-looking hints, inactive dots; never essential text |
| fill_1 | black 4 % | white 6 % | rest fill of tiles and tracks on glass, hover of a bare row |
| fill_2 | black 8 % | white 10 % | hover of a fill_1 item, control tracks, round icon off |
| fill_3 | black 12 % | white 16 % | hover of a fill_2 item, pressed of a fill_1 item |
| separator | black 8 % | white 8 % | 1 px lines in lists and menus |
| stroke | black 12 % | white 8 % | 0.5 px outline of glass and cards; light glass keeps it on liquid shapes too (the white rim shows nothing over white) |
| glass_card | white 28 % | white 12 % | cards and slider tracks on glass sheets (control center tiles, detail groups, notification cards) |
| glass_card_edge | black 8 % | white 8 % | 0.5 px hairline of a glass_card |
| edge | white 75 % | white 12 % | 0.5 px inner top highlight of glass |
| accent | #5147e5 | #6159f5 | on-state fills, focus ring; white glyphs and text on it (6.2:1 / 4.9:1) |
| accent_text | #5147e5 | #8c85ff | accent symbols and text on planes (6.2:1 / 5.8:1) |
| danger | #d93025 | #d93025 | destructive fills and the dock badge; white text on it (4.8:1) |
| danger_text | #c5221f | #ff6b5e | error symbols and text, destructive menu items (4.75:1 or more on every light solid / 6.3:1) |
| warning | #b45309 | #f5a524 | low battery, risky settings |
| success | #1a7f37 | #3fb950 | done, connected-and-verified |

**Ink on shell glass is white in both schemes** (§5.3): the label rows above apply to solid planes and window glass;
on shell glass label_1 is white, label_2 white at 0.95 alpha or more, each with a faint shadow. The bar islands and
the centre pill take the light rows (no shadow) over bright backdrops (§5.3).

**Light is not inverted dark.** Light mode does not reuse the dark alpha steps. Light window glass over a mid-tone
wallpaper reads mid-grey, so light labels sit one step darker (label_2 72 %, label_3 48 %). Nothing on a light
sheet is pure white except a toggle knob: a white slider level or white row glares.

**Fill ladder.** Hover moves an item one step up the ladder (none -> fill_1 -> fill_2 -> fill_3); pressed moves two.
There is no other hover colour.

**Accent rule.** Accent fills: a toggle that is on, a slider fill in a window, an active round icon, a primary
button, a checked box or radio, the focus ring, the selected icon inside the lens. Accent never fills a selection (except the sidebar row tint, §9.7),
a hovered item, a header, a badge count or a decoration.

### 4.2 Contrast (computed, WCAG 2)

label_1 18.4:1 light card, 13.7:1 dark card. label_2 7.3:1 light card, 6.6:1 light plane, 6.2:1 dark card.
label_3 3.3:1 light / 3.2:1 dark (decorative only). accent text 6.2:1 / 5.8:1. Over glass the tint rule in §5.3 keeps
label_2 at 4.5:1 or more.


### 4.3 Pure black

Setting "Pure black in dark mode" (`theme.pure_black_dark`), for OLED screens. Dark only; light never changes.
Each opaque plane (window, view, sidebar, header, card, popover, solid_*) and each glass tint keeps its CIE L*
distance from `view`; `view` sits on L* 0 (#000000). A plane darker than `view` clamps to black. Hue and chroma
ratio stay; alpha stays. Labels, fills, strokes, accent and status colours do not change, so §4.2 contrast only
rises. The rule runs on the active theme's values (a theme that changes `view` moves the whole ramp). Default
dark gives: view #000000, sidebar and solid_thin #070709, window #0b0b0d, header and solid_regular #111113,
card, popover and solid_thick #17171a, tint_thick #0e0e10. Mockup: .agent/mockups/pure-black.html.
Increase contrast (§11) applies after this rule.
