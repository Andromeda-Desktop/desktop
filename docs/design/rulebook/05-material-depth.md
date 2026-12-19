## 5. Material and depth

### 5.1 Planes

| Plane | Material | Elevation | Members |
|---|---|---|---|
| wallpaper | the image | - | the only large colour field |
| float | shell glass | E2 | bar islands, dock, center island at rest |
| over | shell glass | E3 | sheets (launcher, notification center, dialogs), menus, popovers, banners, tooltips, OSD; the control center has no sheet: each tile is its own glass piece (user, 2026-11-18) |
| window | solid | E4 active, E3 inactive | app windows, Settings, dialogs (dialogs: E4 always) |
| in-window | solid | E0 (stroke only) | cards, fields, tables inside windows |

Glass never sits under text you read for longer than a glance. A window sidebar may use window glass (short labels).

### 5.2 Glass recipes

Shell glass (every shell surface and compositor chrome, both schemes; glass::material) is one clear material with no
colour fill. It darkens the blurred backdrop per pixel, `out = in * (a - b * luma(in))` in encoded sRGB
(glass::transmission). At default Tint the transmission ratio falls from 0.87 near black to 0.78 over white.
Over white the Tint slider spans 0.86 (Clearer) to 0.44 (Darker). The face retains this range between glyphs
and across empty space. At the default liquid_blur of 0.375, text behind the glass becomes soft bands and
larger shapes stay recognisable. The lens
(Lens slider) bends the backdrop across the bezel; one material family, the lens deepens with the piece: sheets 0.65,
islands and tiles 0.55, menus and tooltips 0.4 at the default.

Edges are light, not an outline: a hairline contour shade all round (rim_shade, half on the lit side), a specular line
one hairline inside it, lit by the key light on the curves and softly along straight edges, its colour 35 % the
refracted backdrop (sky edges bluish, sunset amber), and a faint darkening with the bezel's slope (bezel_shade 0.06,
never a dark band). Over white the thin contour carries the shape, over black the light line. The bezel is at most
lens.band (0.15) of the short side, so small round controls bend only their outer edge. Edge reflection off removes the specular line only.

Window glass (app windows that ask for glass, overview cards, server-side frames; glass::windowMaterial) keeps the
scheme: a light or dark tint over a frosted blur, scheme ink.

### 5.3 Readable glass

Shell glass keeps white ink in both schemes. Primary labels are opaque and secondary labels have at least
0.95 alpha before explicit fades. Letters and symbols have a faint, soft shadow confined to the cached
stroke mask. The exposed glass and rim stay independent of the content.

The compositor samples brightness and detail under the glass. The shell smooths this signal and estimates
the transmitted brightness at the selected Tint. The local shadow fades in over blur.ink_knee and reaches
8% opacity at blur.ink_ceiling. The glass has no brightness cap. This keeps bright surfaces light at the cost
of lower text contrast on white (see deviations.md).

Increase Contrast darkens the glass further (0.42x to 0.34x over white). Check both label roles at 4.5:1
against the glass face over white across the Tint range. Reduce Transparency replaces every material
with its solid scheme fallback (light #f2f2f6 / #f8f8fa, dark #222226 / #28282c) and scheme ink.

Bare text: a bar with no surface (macOS preset) puts its ink on the wallpaper over a top scrim, 56 px from the
screen edge: black 32 % -> 12 % at half -> 0 behind white ink, white 45 % -> 15 % -> 0 behind label_1 ink. The
compositor samples the backdrop under the bar; the ink flips at component.bar_scrim.ink_flip with glass::kAdaptDeadband
hysteresis, and the scrim follows the ink. No per-item shadow. Ink meets 4.5:1 over the scrimmed backdrop. Bare text
is the only shell ink that flips; ink on glass never does.

One material: every glass piece (bar islands, dock, control center capsules, round drops, footer buttons) uses the
same clear glass. Piece size and scheme preserve transmission and ink. The backdrop controls shadow strength
and the kind sets lens depth.

No glass on glass: a control inside a glass piece takes a translucent fill or highlight from its parent, never its own
blur or lens.

### 5.4 Elevation

Two shadows per level: a key shadow (y offset = 3/8 of blur) and a contact shadow. Shadow colour: light
rgb(20,20,40), dark black. On shell glass (islands, dock, sheets, menus, glass window frames) opacity follows the
shadow strength (5.3), not the scheme: the light value at strength 0, the dark value at 1, so the shadow deepens with
the halo over a bright or busy backdrop.

| Level | Key (y / blur / opacity light, dark) | Contact | Members |
|---|---|---|---|
| E0 | none | 0.5 px stroke | cards and fields in windows |
| E1 | 1 / 2 / 10 %, 30 % | 0.5 px ring 7 % | the lens, toggle knob, slider knob |
| E2 | 6 / 32 / 7 %, 15 % | 1 / 6 / 3 %, 10 % | float plane |
| E3 | 12 / 32 / 16 %, 40 % | 2 / 8 / 8 %, 24 % | over plane, inactive windows |
| E4 | 24 / 64 / 22 %, 50 % | 2 / 8 / 10 %, 30 % | active window, dialogs |

Elevation is an animatable property: a morph from E2 to E3 interpolates the shadow on the shape's spring (§7).

