## 7. Motion

### 7.1 Rules

1. **Springs only.** Every animation is a spring with a response d (s) and bounce b. No duration-and-easing
   animations, except continuous loops (spinners, indeterminate bars, shimmer), which are linear, and
   transitions whose length the user sets (wallpaper change, lock-screen shader).
2. **Spatial may bounce; effects never do.** Position, size, clip, radius, scale and elevation use spatial springs.
   Opacity, colour and blur use effect springs (bounce 0).
3. **Bounce where momentum arrives.** Opening, morphing, a release after a press and a lens arrival bounce.
   Closing, fading and page changes do not.
4. **Exits are faster than entries** (close 0.24 s against open 0.26 s) and never stagger.
5. **Retarget, never restart.** A new target keeps the current value and velocity. No animation queues behind
   another. Reversing mid-flight turns the same spring around.
6. **Gate on progress, not on time.** "Content fades in after 35 %" means 35 % of the shape's travel, so the
   choreography holds when a gesture drives the shape or a retarget changes its speed.
7. **One driver per shape.** The compositor owns a surface's bounds, clip, radius, elevation and opacity
   (dsk_surface_v1). The client owns the content inside and follows the compositor's clock (`started`).
8. **Input never waits.** A surface takes input on its first frame; a press during a close reopens it.
9. **Idle is zero frames.** A spring stops at |x - target| < threshold and |v| < 62.5 x threshold, sets the exact
   target and stops asking for frames. Thresholds: 0.5 px, scale 0.002, opacity 1/256.

### 7.2 Spring set

k = (2 pi / d)^2, damping ratio z = 1 - b, mass 1. Settle = time until the error stays under 0.5 %.

| Spring | d | b | k | z | Settle | Overshoot | Use |
|---|---|---|---|---|---|---|---|
| snap | 0.26 | 0.15 | 584 | 0.85 | 280 ms | 0.6 % | lens leading edge, toggle knob, checkbox, small control positions |
| trail | 0.34 | 0.20 | 342 | 0.80 | 390 ms | 1.5 % | lens trailing edge (makes the stretch) |
| move | 0.35 | 0.10 | 322 | 0.90 | 310 ms | 0.1 % | reflow: list insert/remove/reorder, banner stack, window tiling |
| open | 0.30 | 0.10 | 439 | 0.90 | 340 ms | 0.2 % | a surface grows from its source (user, 2026-11-07: 0.42 / 0.22 felt slow and late) |
| zoom | 0.34 | 0.20 | 342 | 0.80 | 390 ms | 1.5 % | the overview opens: the desktop zooms into its frame, overshoots, relaxes (user, 2026-11-20: open's 0.2 % felt stiff) |
| close | 0.24 | 0 | 685 | 1.00 | 280 ms | 0 | a surface returns to its source, dismissals |
| morph | 0.46 | 0.18 | 187 | 0.82 | 470 ms | 1.0 % | center island expands (media, OSD, live activity) |
| collapse | 0.42 | 0.20 | 224 | 0.80 | 470 ms | 1.5 % | center island returns to rest |
| page | 0.32 | 0.05 | 386 | 0.95 | 330 ms | 0 + velocity | pages, workspaces, gesture release (carries finger velocity) |
| press | 0.12 | 0 | 2742 | 1.00 | 140 ms | 0 | press down |
| release | 0.32 | 0.25 | 386 | 0.75 | 370 ms | 2.8 % | release after a press |
| fade | 0.16 | 0 | 1542 | 1.00 | 190 ms | 0 | opacity, colour, blur in |
| fade_out | 0.10 | 0 | 3948 | 1.00 | 120 ms | 0 | opacity, colour, blur out |
| follow | 0.12 | 0 | 2742 | 1.00 | 140 ms | 0 | motion a window open or close causes: the app's name and window title where the bar is one strip |

Overshoot is a fraction of the travel: a 360 px sheet that opens with 1.9 % passes its rest size by 7 px, enough to
feel alive, small enough not to read as a wobble.

### 7.3 The six motion verbs

Every transition is one of these. A transition that is not one of them is not allowed.

| Verb | What moves | Springs |
|---|---|---|
| Grow | a surface from its source rect to its own rect (shared element) | open; content fade |
| Return | the reverse of Grow, into the source | close; content fade_out |
| Morph | one shape changes size and content in place (center island) | morph / collapse; faces cross |
| Slide | peers replace each other on one axis (pages, workspaces, tabs' content) | page |
| Travel | the lens moves between items | snap (leading edge) + trail (trailing edge) |
| Press | an item gives under the pointer and springs back | press / release |

Fade alone is allowed only for: tooltips, hover washes, content swaps inside a frame that does not move, and
reduced motion.

### 7.4 Choreography

- **The shape leads, content follows.** Content opacity starts on `fade` when the shape passes 35 % of its travel. A
  panel does not wait: its content starts on the same frame as its glass (user, 2026-12-27).
  While the shape travels, the content covers its current bounds (uniform scale, at most 1:1, pinned to the edge that
  faces the bar); the compositor derives it from the clip of the same frame.
- **Exits overlap.** On Return, content `fade_out` and the shape's `close` start on the same frame. Nothing waits. A card
  of the center island fades and shrinks its content along the travel, until 85 % of it: no empty glass moves (user, 2026-12-27).
- **Cross the faces.** In a Morph the outgoing face fades out (fade_out), scales to 0.92 and blurs to 8 px; the
  incoming face fades in from 50 % of travel, from scale 0.92 and blur 8 px to 1 and 0. Both stay inside the clip. In
  the center island the two overlap by 15 % of the travel on either side of that point, so the pill is never empty.
- **Stagger entries only.** Children of a growing surface start 8 ms apart; the sixth starts at 40 ms and the rest
  start with it. This is the one time offset in the system. Exits never stagger.
- **Source hand-off.** A source that becomes the surface (the center island, a dock icon that opens a window, a banner
  that opens the notification center) hides its face on the frame Grow starts: the growing shape IS the source. On
  Return its face fades back in from 70 % of the close travel. A source that stays in place (a bar island, a button)
  keeps its face and shows its open state (tint regular -> thick on fade) while its surface is open.
- **Keep relative placement.** An element that exists in both states (an app icon in the island and in the banner)
  moves on the shape's spring from its old place to its new place; it does not fade out and in.
- **Depth recedes.** When an over-plane surface opens, nothing behind it scales or dims, except a modal dialog
  (scrim 20 % black light, 40 % dark on `fade`).

### 7.5 Origin and return

Every transient surface records its source rect when it opens: the island, the button, the dock icon, the pointer
point (context menu), the notification (for an opened app). It closes into the current rect of that source. If the
source is gone, it closes into the source's last rect with scale 0.92 and fade_out. Keyboard-opened surfaces use the
focused control as the source; global shortcuts use the island that owns the surface.

### 7.6 Patterns

| # | Pattern | Trigger | Path and springs |
|---|---|---|---|
| P1 | Lens travel | select another item | leading edge on snap, trailing edge on trail: the lens stretches toward the target (up to the gap it crosses) and settles; text weight and symbol colour cross on fade at 50 % |
| P2 | Press | pointer down / up | scale 0.96 (items up to 96 px), 0.98 (up to 240 px), none above (fill ladder step instead); press down, release up |
| P3 | Hover | pointer enters / leaves | fill one ladder step: in on fade_out (quick), out on fade (slower), so a quick pass does not flicker |
| P4 | Toggle | click / Space | knob travels on snap; while pressed the knob widens by 6 px toward the travel side; track colour on fade |
| P5 | Sheet from island | click island, drag, shortcut | Grow: clip x, y, w, h, radius (16 -> 28), elevation (E2 -> E3) on open; tint regular -> thick on fade; the island-facing edge stays fixed; tiles stagger in |
| P6 | Sheet follows the finger | drag down from the island | clip tracks the pointer 1:1 with 8 px slop; release projects the end point and settles on page with the finger's velocity (§7.7) |
| P7 | Center island morph | media, OSD, call | Morph on morph; back to rest on collapse; elevation E2 -> E3 -> E2 on the same spring; faces cross (§7.4) |
| P7a | Center island rest change | music starts or stops, a call or recording, a privacy dot | the width on morph when it grows, collapse when it shrinks; an element in both states (the time) moves on that spring from its old place to its new one; an element that leaves fades out in the first quarter of the travel and shrinks to 0.92 in place; one that arrives fades in from 50 % of the travel, from 0.92 (§7.4 Cross the faces), and moves with its nearest neighbour in both states (the next element, else the previous one), so the gaps are final throughout |
| P7b | App island change | another app comes to the front, the last one closes | the width on morph when it grows, collapse when it shrinks; the app's icon and name are one face, and the two faces overlap so the island is never empty: the last one fades out over the first half of the travel, the next one in from 15 % of it, both to and from 0.92 in place; a name the island has no room for yet ends softly before the arrow, which keeps its distance to the island's end. Without an app the island closes on close and is out of sight halfway: no empty circle is left to blink. It opens on open. A panel, the launcher or a menu that takes the keyboard is no change: the island and the dock in the panel (§9.4) keep the app the user was in (user, 2026-12-28: "its appearing and closing expand contract all feels cheap") |
| P8 | Banner stack | a banner arrives | the first Slides in over the screen's end to its corner (the bar's side) on page, at its full size and opacity; the next message of the same chat changes the text in place, the card does not move; other banners wait behind the shown one, 8 away from the bar and at 0.96, and take the card one after the other when it ends; three visible |
| P9 | Banner dismiss | swipe up / right, timeout | swipe: follows the finger, release on page with velocity; timeout: Slides out over the screen's end on close, the way it came; a banner that arrives while the card leaves turns it round; after a swipe the next one Slides in as the first did |
| P10 | Menu / popover | click a button, right-click | Grow from the anchor corner (button edge or pointer point): scale 0.92 -> 1 on open with opacity on fade; Return: opacity on fade_out with scale 1 -> 0.96 toward the anchor on close |
| P11 | Dialog | an app or the shell asks | from the triggering control if known, else the parent window centre: scale 0.96 -> 1 on open, opacity fade, scrim fade; Return on close |
| P12 | Page / workspace | swipe, keys, click | Slide: incoming and outgoing move together 1:1 with a 32 px gap (for workspaces the room the bar and the dock keep counts toward it, a fullscreen window needs all 32); deeper level: outgoing moves 30 % and dims 10 % (parallax); back reverses |
| P13 | List change | insert, remove, reorder | remaining items reflow on move; an inserted row grows its height from 0 on move with content fade from 35 %; a removed row closes its height on move from the first frame, its content fading out by 35 % height left (never a fade first: the rows below would wait) |
| P14 | Content swap | a value or a text changes | number: old digits move up 8 px and fade_out, new digits come from 8 px below on fade (per changed digit); symbol: crossfade with scale 0.8 -> 1 on snap |
| P15 | Window open | launch from dock / launcher | Grow from the launching icon rect (the app's theme icon, drawn at device pixels, until the first client commit), open; from a shortcut: scale 0.94 -> 1 from the window centre |
| P16 | Window close / minimize | close button, minimize | close: scale 1 -> 0.96 and fade_out; minimize: Return into the dock icon on close |
| P17 | Window tile / maximize | drag to edge, key | the frame moves on move; content shows the scaled snapshot until the client commits the new size, then cross on fade |
| P18 | Overview | gesture, key | each window moves from its place to its overview slot on page (gesture-driven); the wallpaper dims 20 % on fade |
| P19 | Launcher | click dock launcher / Super | Grow out of the dock launcher button (or the left island when the dock is off) |
| P20 | Lock / unlock | lock, auth success | lock: the screen dims and blurs on fade, the clock Grows from the center island; unlock: the clock Returns into the center island, blur fades out |
| P21 | Loading | content not ready after 200 ms | skeleton blocks shimmer (1.4 s linear loop); spinner only for an unknown-size action; once shown, it stays 400 ms or more |

### 7.7 Gestures

- **Slop:** 8 px before a drag claims an axis. Touchpad swipes: 3 fingers workspaces, 4 fingers overview.
- **Tracking:** 1:1 with the finger. The shape is the finger: no smoothing, no spring while the finger is down.
- **Limits:** past a limit, rubber band: offset = (1 - 1 / (x x 0.55 / D + 1)) x D, D = the dimension on that axis.
- **Velocity:** from the last 100 ms of samples (least squares), not the last delta.
- **Projection:** end = position + v x 0.998 / (1 - 0.998) / 1000 (v in px/s). Snap to the nearest target to the
  projected end. Then settle on `page` with the finger's velocity as the start velocity.
- **Stepped pagers:** Stepped pagers (workspaces, the overview filmstrip) project with 0.997, so a moderate swipe advances one step; a hard flick still crosses several.
- **Thresholds:** a sheet opens if the projected end passes 50 % of its travel or v > 300 px/s toward open.
- **Cancel:** a leave or cancel event settles to the snap target nearest the current position.

### 7.8 Reduced motion

Spatial motion becomes a crossfade on `fade` (in) and `fade_out` (out). The lens jumps and its new place fades in.
No bounce, no scale, no slide, no stagger. Gestures still track the finger 1:1; release settles on `close`
(no velocity carry, no overshoot). With animations off, every change is instant.

### 7.9 Implementation

- Step springs on the frame clock (wl_surface.frame / presentation time), with the analytic solution re-seeded at each
  retarget. Never a wall-clock timer. Advance by the real frame interval: a slow frame drops frames and the motion still
  ends on time. A gap over 250 ms is a stall (a hidden, frozen or newly mapped surface) and advances 50 ms.
- Lay out once at the final size; animate transform, clip and radius in the renderer; relayout and resize the buffer
  once at the end.
- Budget: per-frame work of an animating shell surface under 2 ms at 1.5 scale; no animation drops below the output
  refresh rate in a 60 fps or 120 fps recording.

### 7.10 Sources

Every value above was checked against these primary sources (2026-11-02). Where none of them settles a value, the
row says so.

| Rule | Source | What it says | Here |
|---|---|---|---|
| spring form | Apple, [Animate with springs (WWDC23)](https://developer.apple.com/videos/play/wwdc2023/10158/) | duration = perceptual duration; stiffness = (2 pi / duration)^2; damping from bounce; mass 1 | k = (2 pi / d)^2, z = 1 - b (7.2) |
| how much bounce | same | bounce 0 is the default; ~0.15 "doesn't feel very bouncy"; ~0.30 noticeable; be cautious above ~0.4 | every bounce <= 0.25; frequent controls (snap) 0.15 |
| bounce where momentum arrives | Apple, [Designing Fluid Interfaces (WWDC18)](https://developer.apple.com/videos/play/wwdc2018/803/) | start tuning at 100 % damping; reward momentum with a little overshoot (Music dismiss: 80 % damping) | rule 7.1.3; open 0.78, morph 0.75 |
| retarget keeps velocity | WWDC23 springs; WWDC18 | a retargeted spring uses its current velocity; fully redirectable interface | rule 7.1.5 |
| gesture velocity, projection | WWDC18 | 1:1 tracking; project the end point with the deceleration rate; rubber-band at limits | 7.7 (rate 0.998 = UIScrollView normal) |
| do not wait for settling | WWDC23 springs | settling duration is unpredictable; follow-ups use perceptual completion | gates on progress (7.1.6), never on settle |
| effects never overshoot | Material 3, androidx [ExpressiveMotionTokens](https://github.com/androidx/androidx/blob/androidx-main/compose/material3/material3/src/commonMain/kotlin/androidx/compose/material3/tokens/ExpressiveMotionTokens.kt) / StandardMotionTokens | effects springs damping 1.0, stiffness 1600 (default) / 3800 (fast) | fade 1542, fade_out 3948 (7.2) |
| spatial spring range | same | expressive spatial: 380 / 0.8 (default), 800 / 0.6 (fast), 200 / 0.8 (slow); standard: 700 / 0.9, 1400 / 0.9, 300 / 0.9 | open 224 / 0.78 = expressive slow; move 322 / 0.9 and collapse 386 / 0.9 = standard band |
| frequent interactions stay quiet | Apple HIG [Motion](https://developer.apple.com/design/human-interface-guidelines/motion) | avoid adding motion to frequent interactions; brief and precise feedback; let people cancel motion | snap and release lowered to 0.15 / 0.25; input never waits (7.1.8) |
| morph timing | Measured: side-by-side slow-motion screen recording of iOS 16.2 / 18.4 ([xezrunner](https://x.com/xezrunner/status/1898159152590918120)), width per frame at 60 fps, damped-spring fit (rms <= 0.024) | expand bounce 0.18 (iOS 16) / 0.12 (iOS 18); collapse bounce 0.24 (iOS 18); collapse response = 0.93 x expand. Video time scale unknown: response 0.46 kept from recreations | morph 0.46 / 0.18, collapse 0.42 / 0.20; faces 0.92 + blur 8 our choice |
| content fade inside a moving shape | Material [MaterialContainerTransform.ProgressThresholds](https://developer.android.com/reference/com/google/android/material/transition/MaterialContainerTransform.ProgressThresholds) | content fades over a sub-range of the shape's progress | 35 % gate (7.4) |

