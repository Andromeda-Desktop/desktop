# Overview rendering

This note records rendering and interaction details that are too specific for the main configuration guide but remain part of Andromeda's observable behavior.

## Live content

Overview cards display live window content. The real workspace windows are hidden while the overview is open. Wheel steps move one workspace at a time, while touchpad navigation drags the previews and selects on release. Configured focus actions retain their layout-specific behavior.

Wheel steps along a scrolling strip record the selected column's activation direction before snapping it into view. `on_overflow` judges the neighbor that focus came from; fullscreen and maximize transitions retain that direction.

Transparent windows keep their window-rule blur throughout the zoom transition.

Top- and overlay-layer panels and their popups remain interactive in overview. After the last pointer button is released, pointer focus follows the surface under the cursor using the same panel passthrough policy as pointer motion. Releasing over a panel retains its pointer position through the pointer frame, so menus opened from that release stay anchored to the click. Releasing over the inert desktop clears client focus, and a dragged overview card continues to own the pointer.

## Touchpad navigation

Two-finger scrolling and three-finger swipes reach the same `OverviewNavigation` state: deltas in content direction, one locked axis after 16 units of travel, and a release that projects the travel under the deceleration in `SwipeTracker` and rounds it onto the nearest row. Neither stream commits a workspace before its release. The physics they share with the workspace switch and the overview open and close is in [Touchpad gestures](touchpad-gestures.md).

The two streams carry different travel distances because libinput reports swipes as pointer-accelerated motion and finger scrolling as raw scroll units. One workspace is 300 units of swipe, matching the workspace switch outside the overview, and 500 units of finger scrolling; one viewport of strip panning is 1200 and 500 respectively. Distances scale with the workspace's settled scale in the placement (`Overview::workspaceScale`) rather than the scale in flight, so a gesture that starts during the opening animation travels the same distance as one that starts after it.

The chosen workspace is one `AnimatedValue` per output, in workspace rows: the Strip scrolls by it, and Spaces and Task View blend between the neighbouring placements (`ov::placeAt`). Every source moves it the same way through `Overview::animateRow`, which uses `[animation.overview] workspace_curve`: a spring curve settles from the current position through `AnimatedValue::settleSpring`, carrying the release velocity scaled by the rubber-band derivative at the release point; any other curve runs over `duration_ms` from rest. A gesture in flight snaps the value each frame, which also stops a settle still running on that output. Settled card and window frames round to whole logical pixels (`overview/style.cpp`). The analytic spring remains in control while its position and velocity energy could still cross a pixel boundary. Once that complete envelope is strictly below half a logical pixel, the solver stops at its target. The projected preview already rounds to that same target pixel, so stopping is invisible and cannot introduce a faster terminal step. Larger release motion and configured bounce remain intact.

## Animation ownership

Cards use separate scene buffers because the overview scales and clips each window into a workspace preview. They do not own a second window animation state. Every `View` remains the authority for its currently presented position, size, and opacity, including for a hidden workspace while the overview is open. The overview places that presented box with the pure placement core (`overview/arrange.h`, `overview/style.h`): `Overview::layoutOutput` caches each output's `ov::Placement` until its input, style or row changes, and moves every card from its desktop rect to its placed rect with the open progress. Card borders consume the same presented opacity as their window content, so map fades and window-rule opacity cannot reveal a ring ahead of its surface.

A structural change to an output's placement reflows it: a window opening, closing or minimizing, a workspace added or removed, or a style reload. Rows scrolling and windows moving under their own layout springs are not structural. `Overview::beginReflow` restarts one shared value from 0 to 1 on the `[animation.overview]` workspace curve, and `Overview::reflowRect` moves each card or workspace card whose placed rect jumped from where it was last drawn to its new place. A card following its window's own spring is left alone, so no motion is smoothed twice. Drawn rects are keyed by View and Workspace in layout coordinates, so a card rebuilt after a drop, even on another output, glides from where the pointer let it go. A reflow over one still running rebases on the drawn rects instead of snapping back.

The labels and targets drawn around the cards are `ov::Chrome` (`overview/chrome.{h,cpp}`), one per output, in a scene tree above that output's cards. It draws what the placement asks for (workspace names, the title row with the layout chip, the filter field, the hint, the + target, the On screen frame) and a title capsule under each window card. `Overview::layoutChrome` hands it the drawn card and window boxes every layout. Text is rendered by `renderTextBuffer` only when its text or the output scale changes, so a frame only moves and fades existing nodes. Capsules are solid fills, not blur, so their cost does not grow with the window count. They stack in card order, centre on a card's visible part, stay inside a workspace card, and never sink below the hint. Thumbs carry no capsules. The window under the pointer (`Overview::m_hoverView`, updated on motion only when it changes, and then only the chrome relayouts) shows its close button: two cached circle labels, plain and red, of which one is shown, so hovering never renders text. `Chrome::closeAt` hit-tests the button the last update drew; a left press on it is held until release and closes only if the release lands on the same button.

Overview drop hints use `HintRect`'s looks (`scene/hint_rect.h`): `Ring` (a 3 px inset ring over an 18% fill) for a slot, `Glow` (a solid bar over a blurred `wlr_scene_shadow` halo) for a new-workspace gap. Both draw `colors.insert_hint` at full strength; normal drags keep the plain `Fill`. The ring geometry is rebuilt only while the hint changes size, not on fade steps.

Only overview-specific motion lives in `Overview`: opening and closing zoom, filmstrip scrolling, card dragging, and drop hints. Layout movement, resize, and fade transitions continue to advance in `View`, so the overview and the normal workspace cannot settle through different paths.

Selecting a card focuses it before the closing zoom starts. The overview still withholds keyboard input until teardown, while a scrolling layout can begin revealing the selected column on the same frame and animation timeline as the zoom. The close therefore lands directly on the selected column instead of starting a second movement afterwards.

Configured keybinds continue to dispatch during the closing zoom. A later focus or workspace selection replaces the card that initiated the close as the landing target. Workspace retargets use a separate animation value, so repeated navigation cannot extend the zoom deadline. A row scroll still travelling when the zoom lands carries on as a real workspace slide instead of stopping at teardown.

A spring `curve` runs the opening and closing zoom through `AnimatedValue::settleSpring`, and `Overview::tickAnimations` ends it with `finishSpringTail` once its remaining motion is under half a logical pixel. `Overview::motionPixelsPerUnit` supplies that scale: the farthest a window can travel, one output extent per workspace, for the open and close, and one output extent per row step.

Window shadows and pinned windows fade with `Overview::desktopChromeAlpha`, from 1 on the desktop to 0 at the first 10% of overview progress. Each card draws a copy of its view's shadow node scaled by the zoom, kept in the output's `tileShadows` tree when the workspace pools that shadow below its tiles and under the card otherwise. Pinned windows, which have no card, stay live over the filmstrip through `View::setOverviewOpacity`. A close therefore restores both while the zoom is still settling, and the teardown swap changes no pixel.

Unmap is the one transition that cannot remain live because the client buffer may disappear immediately. Before removing an unmapped card, the overview freezes its already-scaled buffers and borders into a scene snapshot. That tree uses the same `Server::CloseSnapshot` animation owner, `windows_out` timing and effect, and starting buffer opacity as a close on the normal workspace. It keeps the captured card geometry while the remaining cards reflow independently. Overview owns only the projection into card coordinates, not a separate close timeline. The `overview` event controls entering and leaving overview, not the close of an individual card.

## Decoration and clipping

Cards carry the same inner border, outer border, and corner radius as their windows. These values scale with the card. Every surface of a card rounds against the card's content box, the rule live windows use, so a client that draws its corners from a subsurface keeps them rounded in the thumbnail.

Persistent border and window shaders, including inner border overlays, receive dimensions and corner radii before overview zoom. Their pixel-sized details and border light spread therefore shrink with the card. `andromeda_scale` includes both output scale and overview zoom, keeping rounded masks one buffer pixel soft. Close snapshots retain the card's effect scale.

Each output's overview tree carries a `wlr_scene_tree_set_clip` of that output's logical bounds, the same primitive windows use. It is the only clip a card is subject to: previews step along the output's workspace axis and a strip pushes its cards past the preview across that axis on purpose, so cards, border rings, and workspace backgrounds are contained by that one output clip and none of them trims its own geometry. The dragged card is reparented out to the unclipped overview root so it can span outputs, exactly as a dragged window does.

Each workspace has a rounded background behind its cards. The configured alpha controls whether this is a light tint, a translucent panel, or an opaque fill.

With `overview.workspace_wallpaper`, one passive scene buffer per preview and per mirrored surface draws over that fill. The source is the output's background- and bottom-layer trees, walked in place so the copies keep their render order, and each surface's output-local box maps through the same preview origin and zoom the cards use. Every preview clips its own mirrors, so a partially anchored surface cannot reach into the gap between previews.

The real bottom layer is disabled for as long as the overview is open, exactly as the window trees are: a bottom-layer surface appears once per workspace instead of twice at two scales, and at zoom 1 the previews reproduce the output pixel for pixel, so neither the opening nor the teardown swap is visible. Those copies are then the only place their surfaces are sampled, so each one carries the presentation feedback, release points, and frame callbacks that pace its client. The background layer stays enabled: it is the blur source and what shows around the filmstrip. An output where no client maps either layer shows the flat fill.

Each copy carries its surface's opaque region scaled to the preview and rounded inward, because a scene buffer's region is in destination coordinates. Behind an opaque wallpaper copy the scene then skips the background layer, the tint, and the wallpaper blur, which during the zoom would otherwise be drawn under every row.

A dedicated scene root between the layer-shell background and bottom layers carries each output's wallpaper blur node. This placement blurs the background layer while bottom-layer surfaces render afterward and remain sharp. The node's alpha and strength fade with zoom progress. When `[appearance.blur] optimized` is enabled, it samples the optimized background buffer. The node is absent when appearance blur or `overview.background_blur` is disabled.

No window holds the seat while the overview is open, so exactly one card can wear `colors.border.focused`: the live target, meaning the focused view of the active workspace on the output under the cursor. That is the window a focus or close action resolves to through `preferredOutput()`, so the strong border also identifies the current output. Every other workspace marks its own focused view with a blend of `colors.border.focused` into `colors.border.unfocused`, showing where that workspace would land without claiming focus. An empty current workspace leaves no strong border, which is also when those actions have no target.

The live target is resolved per layout pass. `Overview::handleMotion` repaints when the pointer changes output, which covers both hand motion and the cursor warp an output-changing keybind performs, and `onFocusChanged` covers the rest.

Closing the focused window reassigns focus to its nearest predecessor while the overview stays open, or to the next neighbor when there is no predecessor. The markers move with it.

## Deck

The Deck style draws each visible desktop (`|d| <= 2.5`) as one perspective node. The desktop's background and window cards are laid out at output size in a slot tree placed in a bake plane that no real output covers, and `andromedafx_card_bake` renders that tree into a texture through an offscreen scene output of its own. The node (`wlr_scene_buffer_set_perspective`) maps the texture through the card's homography and draws the rounded edge, hairline, current-card ring and the two E3 shadows in one pass, so a spring tick only moves the node: no re-layout of the windows and no re-render of the texture.

A commit in one desktop damages the baker of that desktop only, which renders again and damages the AABB of that card's node. A settled Deck holds no pending frame. A slot belongs to its desktop (the `Workspace`), not to a card index, and follows it when a desktop is added or removed. Slots of desktops that scroll out of view become spares (at most two); a spare is frozen (`andromedafx_card_bake_set_frozen`), so no spare bakes while idle.

The bake is always at `restScale` times the output scale; no full-size bake exists. While the deck unfolds or folds (unfold < 1), the chosen card (distance 0, an unrotated, affine pose) is drawn live through the mirrored card path, so the desktop zooming in and out is never a soft texture. Its slot's face holds a 1x1 transparent buffer and draws only the card's shadows, ring and hairline, so the frame is the same shader as the baked face. The slot's bake is frozen while the card is live, and the card moves into its rest-scale bake (and back to live) in one layout pass once the deck settles (and when the close starts). A window of the live card that reaches a corner of the desktop's rect rounds that corner with the card's radius (`Card::deckArea`, applied by `roundToCardBox`, the same rule every card uses), so open and close show the corners of the baked face. Deck cards never carry window title capsules.

A removed desktop and the `+` card, when it hides, keep their slot as a ghost: frozen, drawn by its last shown pose and faded out on the overview fade spring, then released. A card that scrolls out of the visible band keeps its live pose and fades by its distance, as the placement says, until its slot goes spare; a spare handed to a desktop is unfrozen so the desktop draws. Every card is drawn by its shown position, not its target. Glass windows in a card show an unblurred backdrop. The client's presentation feedback skips the baker's output, which is not an output it can be presented on. Windows in a card are drawn by the card texture; the affine `WindowPlace` rectangles are for picking only.

## Dragging

A dragged card renders at 0.75 opacity (`View::kDragOpacity`). This multiplier combines with the client's own surface alpha rather than replacing it, which keeps the insertion preview visible through the card.

The scrolling layout previews insertion beside the actual column edges. For an overflowing strip, prepend and append previews remain visible at the output edges. The dwindle layout previews the direction of the split before the card is dropped.

## Verification

The relevant checks are:

- [`tests/harness/checks/overview/wheel.sh`](../../tests/harness/checks/overview/wheel.sh) for overview interaction and workspace navigation.
- [`tests/harness/checks/overview/deck_idle.sh`](../../tests/harness/checks/overview/deck_idle.sh) for a settled Deck committing nothing and a commit in a neighbouring desktop damaging only its own card.
- [`tests/harness/checks/overview/panel_popup_anchor.sh`](../../tests/harness/checks/overview/panel_popup_anchor.sh) for release-driven panel menu anchors, rendered popup positions, and an implicit grab releasing over the inert desktop.
- [`tests/unit/animation.cpp`](../../tests/unit/animation.cpp) for terminal spring motion following the analytic solution without accelerating in either direction at the same refresh rate.
- [`tests/harness/checks/overview/shift_wheel.sh`](../../tests/harness/checks/overview/shift_wheel.sh) for physical-axis wheel navigation, notch factors, binding precedence, and rendered `on_overflow` rests using the incoming neighbor in both directions.
- [`tests/harness/checks/overview/keybind_actions.sh`](../../tests/harness/checks/overview/keybind_actions.sh) for configured directional actions and fallback arrow navigation.
- [`tests/harness/checks/drag/external_drag.sh`](../../tests/harness/checks/drag/external_drag.sh) for client drag ownership during overview activation.
- [`tests/harness/checks/drag/opacity.sh`](../../tests/harness/checks/drag/opacity.sh) for composed drag opacity.
- [`tests/harness/checks/drag/left_hint.sh`](../../tests/harness/checks/drag/left_hint.sh) for the visible prepend target on an overflowing scrolling strip.
- [`tests/harness/checks/overview/refocus.sh`](../../tests/harness/checks/overview/refocus.sh) for adjacent focus reassignment when the focused window closes in the overview.
- [`tests/harness/checks/overview/card_lifecycle.sh`](../../tests/harness/checks/overview/card_lifecycle.sh) for a card dropping its live movement effect, running the configured `windows_out` shader after unmap, and disappearing when the close snapshot settles.
- [`tests/harness/checks/overview/close_workspace_switch.sh`](../../tests/harness/checks/overview/close_workspace_switch.sh) for a workspace switch during the closing zoom sliding on after it lands.
- [`tests/harness/checks/overview/focus_motion.sh`](../../tests/harness/checks/overview/focus_motion.sh) for selected-column focus and reveal beginning during the closing zoom.
- [`tests/harness/checks/overview/focus_marker.sh`](../../tests/harness/checks/overview/focus_marker.sh) for one live marker across two outputs, following both an output-changing keybind and plain pointer motion.
- [`tests/harness/checks/overview/chrome.sh`](../../tests/harness/checks/overview/chrome.sh) for title capsules following `overview.titles` and leaving with the overview.
- [`tests/harness/checks/overview/close_button.sh`](../../tests/harness/checks/overview/close_button.sh) for the hover close button: hidden until hovered, red under the pointer, closes on click, cancels when released off it.
- [`tests/harness/checks/overview/effect_scale.sh`](../../tests/harness/checks/overview/effect_scale.sh) for border details and inner overlays shrinking with the zoom, including animated zoom, rotated fractional output scale, and close snapshots.
- [`tests/harness/checks/overview/horizontal_overflow.sh`](../../tests/harness/checks/overview/horizontal_overflow.sh) for cards extending past the scaled workspace preview on either axis while staying inside the output.
- [`tests/harness/checks/workspace/slide_viewport_clips.sh`](../../tests/harness/checks/workspace/slide_viewport_clips.sh) for a sliding workspace clipping its overhanging content to the viewport it travels with.
- [`tests/harness/checks/output/two_output_containment.sh`](../../tests/harness/checks/output/two_output_containment.sh) for cards staying off a neighbouring output, overview included.
- [`tests/unit/presented_crop.cpp`](../../tests/unit/presented_crop.cpp) for the presented-crop math shared with window presentation.
