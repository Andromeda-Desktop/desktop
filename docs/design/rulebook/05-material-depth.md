## 5. Material and depth

### 5.1 Planes

| Plane | Material | Elevation | Members |
|---|---|---|---|
| wallpaper | the image | - | the only large colour field |
| float | regular glass | E2 | bar islands, dock, center island at rest |
| over | thick glass | E3 | sheets (launcher, notification center, dialogs), menus, popovers, banners, tooltips, OSD; the control center has no sheet: each tile is its own glass piece (user, 2026-11-18) |
| window | solid | E4 active, E3 inactive | app windows, Settings, dialogs (dialogs: E4 always) |
| in-window | solid | E0 (stroke only) | cards, fields, tables inside windows |

Glass never sits under text you read for longer than a glance. A window sidebar may use thick glass (short labels).

### 5.2 Glass recipes

| Material | Light tint | Dark tint | Blur |
|---|---|---|---|
| regular | white 34 % (Tinted; slider Clear 20 % to Frosted 84 %, protocol/glass_material.h) | #38383f 70 % | dual Kawase 3 passes, radius 6, noise 0.02 |
| thick | white 88 % | #202024 92 % | same |
| light recipe | saturation 1.8, brightness 1.05, contrast 1.0 | - | |
| dark recipe | - | saturation 1.25, brightness 1.04 (concept C), contrast 0.95 | |

Every glass shape draws: tint, 0.5 px `stroke` outline (no top edge highlight), then its
shadow. The compositor draws blur and shadow; the client draws tint and content.

### 5.3 Readable glass

As the backdrop nears the glass's own tone, the surface's density rises (0..1). It follows the sample that most
threatens the ink, not the mean: light glass answers its darkest spot, dark glass its brightest. Density raises the tint
until label_1 reaches 4.5:1 over a white (dark glass) or black (light glass) backdrop (glass::kLegibleAlpha), and
raises label_2 to 4.5:1 and label_3 to 3:1 ink (glass::kLegibleInk2/3) on that surface. Glass alone cannot carry the
secondary labels: dark label_2 needs tint .94 over white, and dark label_3 never reaches 3:1. Over a calm wallpaper
nothing changes. Reduce transparency replaces every
material with its solid fallback (light #f2f2f6 / #f8f8fa, dark #222226 / #28282c).

Bare text: a bar with no surface (macOS preset) puts its ink on the wallpaper over a top scrim, 56 px from the
screen edge: black 32 % -> 12 % at half -> 0 behind white ink, white 45 % -> 15 % -> 0 behind label_1 ink. The
compositor samples the backdrop under the bar; the ink flips at glass::kAdaptLuminance with glass::kAdaptDeadband
hysteresis, and the scrim follows the ink. No per-item shadow. Ink meets 4.5:1 over the scrimmed backdrop.

One material: every glass piece (bar islands, dock, control center capsules, round drops, footer buttons) uses the
same milky tint plus one density layer. Only the backdrop luminance under a piece sets its density; piece size or
type never changes tint or tone (user, 2026-11-18).

### 5.4 Elevation

Two shadows per level: a key shadow (y offset = 3/8 of blur) and a contact shadow. Shadow colour: light
rgb(20,20,40), dark black. On layer shapes (islands, dock, sheets) opacity follows the backdrop, not the glass scheme: the dark value over
black, the light value over white, interpolated by the measured mean luminance.

| Level | Key (y / blur / opacity light, dark) | Contact | Members |
|---|---|---|---|
| E0 | none | 0.5 px stroke | cards and fields in windows |
| E1 | 1 / 2 / 10 %, 30 % | 0.5 px ring 7 % | the lens, toggle knob, slider knob |
| E2 | 6 / 32 / 7 %, 15 % | 1 / 6 / 3 %, 10 % | float plane |
| E3 | 12 / 32 / 16 %, 40 % | 2 / 8 / 8 %, 24 % | over plane, inactive windows |
| E4 | 24 / 64 / 22 %, 50 % | 2 / 8 / 10 %, 30 % | active window, dialogs |

Elevation is an animatable property: a morph from E2 to E3 interpolates the shadow on the shape's spring (§7).

