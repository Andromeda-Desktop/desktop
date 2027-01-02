## 5. Material and depth

### 5.1 Planes

| Plane | Material | Elevation | Members |
|---|---|---|---|
| wallpaper | the image | - | the only large colour field |
| float | role glass: bar, dock, module | E2 | bar islands, dock, center island at rest; control center tiles, calendar cards |
| over | role glass: menu, panel, notice, tip | E3 | menus, popovers, tray; launcher, clipboard, switcher, sheets; banners, toasts; tooltips. The volume and brightness OSD is the center island and keeps its glass |
| window | solid | E4 active, E3 inactive | app windows, Settings, dialogs (dialogs: E4 always) |
| in-window | solid | E0 (stroke only) | cards, fields, tables inside windows |

The control center has no sheet: each tile is its own module (user, 2026-11-18).

Glass never sits under text you read for longer than a glance. A window sidebar may use thick glass (short labels).

### 5.2 Glass recipes

A role is a brightness range. The compositor maps the blurred backdrop into the range of the surface's role, so the glass is
readable on its first frame and on both halves of a split backdrop. The values live in one table, `protocol/glass_role.cpp`.

| Role | Surfaces | Ink | Range, white ink | Range, dark ink | Blur |
|---|---|---|---|---|---|
| bar | bar islands, center island with its OSD | one ink for the whole bar, from the backdrop | .08 to .50 | .42 to .96 | 4.5 |
| dock | dock, shelf edge | as the bar, decided for itself | .05 to .60 | .36 to .97 | 4.8 |
| module | control center tiles, calendar, desktop widgets | white in both schemes | .08 to .56 | - | 3 |
| menu | menus, popovers, tray | chosen as it opens | .07 to .50; .37 on white | .50 to .98 | 3.6 |
| panel | launcher, clipboard, Shelf, switcher, sheets, plugin panels | chosen as it opens | .07 to .49; .36 on white | .52 to .98 | 4.4 |
| notice | notifications, banners, toasts | chosen as it opens | .09 to .42; .34 on white | .60 to .98 | 5.7 |
| tip | tooltips | the scheme | .15 to .20 | .93 to .97 | 16 |
| clock | the digits of a glass clock (desktop, lock, greeter) | none: the glass itself is read | dark glass .02 to .48 | light glass .35 to 1 | 1.4 |

A glass clock is made of the wallpaper it stands on (user, 2026-12-23): the digits are cut out of the role's glass, with
its bent edge and edge light, and keep the hue behind them. No ink, shadow or tint of their own lies under them. It is
clear, not milky (user, 2026-12-30): the picture shows through nearly sharp and in full colour, and the face is no lighter
or darker than reading needs. It is light over a backdrop darker than about .48 and dark over a brighter one, whichever
stands out more. The face alone stands out by 2.2:1 or more from an even backdrop; its bright rim and the dark line round
it bring every edge to 3:1. Each clock has its own Frost, 0 (clear, the default) to 100 (frosted, only the picture's
colours); Increase Contrast and Reduce Transparency still win over clear. Light glass has a body: its bevel is lit from
above and shaded below. Clear glass is fullest at the top and along its edges and lets more of the picture through toward
the foot and in the middle of a stroke, so that it reads as glass over an even sky as well. A faint hue behind the letters grows until it can be named, and a picture without colour gives
none. What stands in front of a clock keeps its own soft edge, down to single hairs, and casts a soft shadow on the glass
and on nothing else. A sticker or a photo with its depth effect on stands behind the same front, cut out with the same
soft edge and without a shadow; a new sticker starts with it on, a new photo with it off. The date beside the clock takes the glass's tone: white by light glass, the light scheme's label_1 without a
shadow by dark glass.

The ink of bar and dock turns black when four fifths of the surface is over something brighter than .74, and white again below .62.

Menus, panels and notices choose once, as they open, and keep it until they close (user, 2026-12-23). They are dark glass with
white ink. In the light scheme they are light glass with dark ink only when four fifths of what lies behind is brighter than .74.
A submenu follows its menu. Frosted glass and Reduce transparency follow the scheme. Where nearly everything behind is bright,
their dark glass ends at the lower "on white" value of the table. A module keeps its one range.

Edge light sits on the top and bottom edge (user, 2026-12-22). On dark glass it shines nearly white over any backdrop, and the
glass gets clearer toward its edge. Nothing blurs or dims the desktop behind the control center (user, 2026-12-23).
The compositor draws glass, edge light, blur and shadow; the client draws content only. Cards inside a panel are `fill_1`, never glass on glass.

Windows, Settings and glass inside app windows keep the window recipe (solid, or thick glass for a sidebar).

### 5.3 Readable glass

The range of a role is its legibility, whatever moves behind it. The look at opening never delays a surface: an answer later
than 50 ms is dropped. Secondary text on glass is white at 88 % or ink at
84 %. Measured worst case for label_1 over nine backdrops in both schemes: tip 12.8:1, notice 5.3:1, panel 4.1:1, menu 4.0:1,
bar 3.6:1, module 3.2:1, dock 2.9:1 (dots and badges only).

Settings: Tint moves every range toward a frosted end, so it never makes text harder to read; Blur, Lens and Edge light follow
their sliders; Edge light rests at half of its brightest. Reduce transparency makes every role one flat tone.

Full-width bar: a body dense enough to carry its text keeps the scheme, as the Windows taskbar does. That is a tint of .62 or
more, where label_1 holds 4.5:1 over a black and a white wallpaper in both schemes, and Reduce transparency. The ink of a bar
the wallpaper shows through follows that wallpaper, white over dark and dark over bright, in both schemes (user,
2026-12-29). The compositor samples the backdrop under the bar, and its brightness alone picks the ink: dark past
`bar_scrim.ink_flip`, white below, on every workspace alike (user, 2026-12-28). A change waits until it lasts 0.15 s, within
0.04 of the flip 1 s, and never comes in a workspace slide. Its body takes the tone of the ink: dark glass under white ink,
light glass under dark ink.

Bare text: a bar with no surface (macOS preset) puts that ink on the wallpaper itself. White ink has a scrim, 56 px from the
screen edge: black 32 % -> 12 % at half -> 0; label_1 ink, on a bright wallpaper, has none. No per-item shadow.
Ink meets 4.5:1 over an even backdrop, and there the bar is clear. Over a mixed one, bright in one place and dark in
another, one ink is lost somewhere: only there the bar gets frost, its backdrop blurred under a veil in the ink's opposite,
just dense enough for 4.5:1 over the worst place (user, 2027-01-02). The compositor looks at 32 places along the bar, so a
part as wide as a menu title counts wherever it lies. The frost grows from nothing with the wallpaper's range and comes and
goes on fade.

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

