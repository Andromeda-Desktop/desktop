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
(glass::transmission). The curve follows the ink on the glass. Under white ink it falls from 0.72 near black to
0.38 over white at default Tint, and over white the Tint slider spans 0.44 (Clearer) to 0.30 (Darker). Under dark ink
(5.3) it falls from 0.87 to 0.78 over white (0.86 to 0.71 across the slider). The face retains this range between
glyphs and across empty space. At the default liquid_blur of 0.375, text behind the glass becomes soft bands and
larger shapes stay recognisable. The lens
(Lens slider) is a convex dome: it pulls the backdrop in from the centre, so the face magnifies and the rim shows
what lies further inside (a warm ring at a pill's end over a dark edge), never what lies outside the shape. One
material family, the lens deepens with the piece: sheets 0.65, islands and tiles 0.55, menus and tooltips 0.4 at the
default.

Edges are light, not an outline: a specular line at the silhouette, lit by the key light on the curves that face it
and barely along straight edges, its colour 35 % the refracted backdrop (sky edges bluish, sunset amber), and a
hairline shade (rim_shade) only where no light falls. The light sits on the curves; nothing runs round the shape as a
border. The dome spans at most lens.band (0.5) of the short side, so a capsule or circle is one dome edge to edge; a
tall panel keeps lens.band_max and a flat face. Edge reflection off removes the specular line only.

Window glass (app windows that ask for glass, overview cards, server-side frames; glass::windowMaterial) keeps the
scheme: a light or dark tint over a frosted blur, scheme ink.

### 5.3 Readable glass

Shell glass takes white ink in both schemes. Primary labels are opaque and secondary labels have at least
0.95 alpha before explicit fades. Letters and symbols have a faint, soft shadow confined to the cached
stroke mask. The exposed glass and rim stay independent of the content. Under white ink the glass darkens a white
backdrop enough for label_1 and label_2 at 4.5:1 at every Tint.

Small glass that is always on screen flips its ink: the bar islands and the centre island's resting pill. The
compositor measures the median luminance of the backdrop under each piece (glass::inkOver): the first measurement
splits at glass::kInkSplit, after that the ink turns dark at the top of glass::kInkBand and white below its bottom, and
a flip reaches the shell only after the backdrop has held it for glass::kInkFlipHoldMs. Dark ink is the light
palette's ink with no shadow, on a light tint just thick enough for label_1 at 5:1 over the darkest part of the
backdrop as the glass passes it. Ink and tint cross together on spring.adapt.
A card or banner opens in the pill's ink and, measured under the card, may turn to white ink but never back while it
is open. Every other piece (dock, panels, menus, tooltips) keeps white ink. Large glass (sheets and Control Center
pieces) never flips: its dark tint thickens with the backdrop instead (glass::densityOver, up to glass::kPanelDense of
the way to opaque over a bright backdrop), gliding on glass::kAdaptFadeMs.

The compositor samples brightness and detail under the glass. The shell smooths this signal and estimates
the transmitted brightness at the selected Tint. The local shadow fades in over blur.ink_knee and reaches
8% opacity at blur.ink_ceiling.

Increase Contrast darkens the glass further (0.38x to 0.26x over white under white ink). Check both label roles at
4.5:1 against the glass face over white across the Tint range. Reduce Transparency replaces every material
with its solid scheme fallback (light #f2f2f6 / #f8f8fa, dark #222226 / #28282c) and scheme ink.

Bare text: a bar with no surface (macOS preset) puts its ink on the wallpaper over a top scrim, 56 px from the
screen edge: black 32 % -> 12 % at half -> 0 behind white ink, white 45 % -> 15 % -> 0 behind label_1 ink. The
compositor samples the backdrop under the bar; the ink flips at component.bar_scrim.ink_flip with glass::kAdaptDeadband
hysteresis, and the scrim follows the ink. No per-item shadow. Ink meets 4.5:1 over the scrimmed backdrop. 

One material: every glass piece (bar islands, dock, control center capsules, round drops, footer buttons) uses the
same clear glass. Piece size and scheme preserve transmission; only the ink (above) picks the curve. The backdrop controls shadow strength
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

