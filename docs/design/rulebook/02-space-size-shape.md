## 2. Space, size and shape

### 2.1 Scales

| Scale | Values (px) |
|---|---|
| Space | 2 (inside controls only), 4, 8, 12, 16, 20, 24, 32, 40, 48, 64 |
| Control height | 24 small, 32 regular, 40 large, 48 extra large (touch) |
| Row height | 32 compact one-line, 40 one-line, 48 compact two-line, 56 two-line |
| Symbol size | 12 inline, 16 standard, 18 in the bar (`component.bar.icon`), 20 large; 32, 48 in empty states |
| App icon size | 16, 24, 32, 48, 64, 96, 128 |
| Radius | 4, 8, 12, 16, 20, 24, 28, capsule (height / 2), circle |
| Hairline | 0.5 (glass stroke), 1 (separator); device-pixel exact |

### 2.2 Derivation rules

**R1 Grid.** Every position, size, padding, gap and radius is a multiple of 4. A 2 px step is allowed only inside a
control of height 32 or less (segmented inset, toggle knob inset). Type sizes and hairlines are exempt; line heights
are not (§3).

**R2 Height from content.** A container's height is its content height plus two paddings. Only controls and rows
take a fixed height from §2.1; their vertical padding follows: (height - line height) / 2.
Example: row 40 with a 16 px line: padding 12. Two-line row 56: 16 + 16 lines, padding 12.

**R3 Proximity ladder.** Inside a group the gap is 4 or 8. Between groups the gap is at least one scale step
larger than inside them (8 -> 12 or 16, 4 -> 8); Fluent 2 uses the same 8 -> 12 step. A container's padding is at least its largest inside gap. Lines of one text block have gap 0 (the line
heights space them).

**R4 Symbol to label.** A 12 or 16 symbol has gap 8 to its label; a 20 or larger symbol, or a round icon, has gap 12.

**R5 End caps.** In a capsule, a symbol at the end sits concentric with the cap: inset = (height - symbol) / 2.
Text at the end of a capsule has inset = height x 3/8, rounded to 4 (24 -> 8, 32 -> 12, 40 -> 16, 56 -> 20).
In a rounded rectangle, text inset is 12 at height 32 or more and 8 below that. A leading symbol in a rounded
rectangle has inset = (height - symbol) / 2 rounded up to the 4 grid, at most 12 (28 -> 8, 32 -> 8, 40 -> 12). A key cap or chip at the end of a field
keeps one inset on its top, bottom and end: (height - cap) / 2 (32 field, 20 cap -> 6).

**R6 One edge.** Inside a container, text starts on one vertical line. A section header, a row label and a footnote
of the same group share that line. In a list, a row with a leading symbol, avatar or app icon
indents its text past it (the separator indents with it); every row without one stays on the edge.

**R7 Concentric radius.** A shape inside another shape, at padding p from it, has radius = outer radius - p.
Choose p so the result lands on the radius scale. Below 4 the result is 4. Capsules and circles stay capsules and
circles. App icons keep their own shape. The focus ring is concentric outward: ring radius = shape radius + ring offset.
Corners are continuous: corner smoothing 0.6 as Figma defines it (its match to iOS; built from Bezier curves,
not a true superellipse; our extent and exponent formula is our own fit), the same formula in the
shell, the compositor mask and the CSS. A corner too small to grow falls back toward a circular arc.

**R8 Chrome gap.** Floating chrome keeps 8 from the screen edge and from other chrome: bar islands, the dock, sheets
under their island, banners, tiled windows (window to window and window to screen or bar). One number: 8.

**R9 Optical corrections are listed, nowhere else.** Allowed: a play triangle moves 1 px toward its open side; a
battery symbol (wider than tall) centres on its body, not its tip; a glyph in a circle under 24 uses size 12.

### 2.3 Hit targets

Pointer: 24 x 24 minimum, invisible hit area extends a smaller visual to 24. Touch mode (tablet, touch input seen):
48 minimum (Material 48 dp, Apple 44 pt), rows grow to 56 / 72 and controls to 48 (§2.1). Targets never overlap; a gap of 4 or more splits them.

Sources for this chapter: `.agent/research-space.md` (Fluent 2, WinUI, libadwaita, Material 3, Apple HIG and WWDC25
layout talks, WCAG 2.5.8, Figma corner smoothing), checked 2026-11-02. Apple publishes no macOS row heights in text;
32 control and 40 / 56 rows match Fluent and WinUI exactly.

