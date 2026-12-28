# Window Rules

Window rules apply settings to matching applications. Every matching rule contributes its values; when two set the same field, the later rule wins.

Built-in rules apply before yours, so your rule wins. Notes' "On top" window (app id `dev.andromeda.Notes`, tag `on-top`) opens pinned; `default_pinned = false` turns that off.

```toml
[[window_rule]]
match.app_id = "^firefox$"
default_workspace = 2
```

## Rules from Settings

Settings and a window's own menu write rules for one app at a time, so its windows open on a workspace or a display, at a size and place, floating, maximized, full screen, on top, or see-through. These rules go in `settings.toml`, which loads after `config.toml` and its includes, so where both set the same thing for an app, Settings wins. Settings lists them under Windows, along with the rules in your own files and where those stand. It never changes yours.

## Matching

| Selector                      | Description                                                                     |
| ----------------------------- | ------------------------------------------------------------------------------- |
| `match.app_id`                | Match the application ID with a regular expression.                             |
| `match.title`                 | Match the window title.                                                         |
| `match.xdg_tag`               | Match a client-defined XDG toplevel tag.                                        |
| `match.content_type`          | Match `"none"`, `"photo"`, `"video"`, or `"game"`.                              |
| `match.is_focused`            | Match current focus state.                                                      |
| `match.is_floating`           | Match current floating state.                                                   |
| `match.is_maximized_to_edges` | Match current maximized-to-edges state.                                         |
| `match.is_pinned`             | Match current pinned state.                                                     |
| `match.is_scratchpad`         | Match current scratchpad state.                                                 |
| `match.is_alone`              | Match whether this is alone in its workspace's tiled layout.                    |
| `match.is_only_window`        | Match whether this is the only window on its workspace, floating ones included. |
| `match.is_dialog`             | Match whether the application named a parent window for it.                     |
| `match.is_cast_target`        | Match while a screencast or screenshot is capturing this window.                |
| `match.at_startup`            | Match during or after the first 60 seconds.                                     |

Selectors are optional. A rule with none matches every window. Regular expressions match any part of a value, so use `^` and `$` for an exact match.

The `app_id`, `title`, and `xdg_tag` selectors take either one pattern or an array of them. Any one of them matching is enough, and an empty array places no constraint:

```toml
[[window_rule]]
match.app_id = ["^mpv$", "^celluloid$"]
window_effect = "scanlines"
```

Run `andromeda windows` to inspect current application IDs, titles, tags, and content types, or `andromeda focused-window` for the focused window only. Prefer `app_id` for placement because titles often change.

State selectors update while the window is open. Opening settings are resolved before a rule's own state changes take effect, so a rule cannot select on the floating or pinned state that it creates.

## Settings applied when a window opens

| Key                              | Description                                                                                                     |
| -------------------------------- | --------------------------------------------------------------------------------------------------------------- |
| `default_output`                 | Open on a connector or monitor name.                                                                            |
| `default_workspace`              | Open on a one-based position or exact workspace name.                                                           |
| `default_scratchpad`             | Store in the implicit or a configured scratchpad.                                                               |
| `default_fullscreen`             | Open fullscreen.                                                                                                |
| `default_floating`               | Force floating or tiling.                                                                                       |
| `default_maximize`               | Open maximized within normal layout bounds.                                                                     |
| `default_maximize_to_edges`      | Open maximized without gaps, struts, or borders.                                                                |
| `default_focused`                | Override whether the new window takes focus. Use `true` to focus and reveal a floating window above fullscreen. |
| `default_pinned`                 | Open pinned above normal windows.                                                                               |
| `default_scrolling_column`       | Join matching windows into one named scrolling column.                                                          |
| `default_scrolling_column_order` | Set order inside a named scrolling column.                                                                      |
| `default_column_display`         | Show the column the window opens in as `"tabbed"` or `"normal"`.                                                |

These values apply once when a window opens. Andromeda checks opening rules again when the first post-map title arrives and when the effective content type first changes from `none` to a non-`none` type. This covers applications that publish their initial identity late, including Wine and Proton rendering children. Each selected opening value applies at most once across those checks, so one identity signal cannot replay it over a later compositor action. Later identity changes refresh only the settings that update while a window is open.

Named `default_workspace` targets remain valid when their output is unavailable and their workspace has been evacuated. Combining a name with `default_output` can select that original output's evacuated workspace, including when another workspace on the receiving output has the same name. Missing or ambiguous targets keep the normal placement fallback.

A `default_maximize` rule opens the window at the full column width. [`client_maximize`](layout.md#maximize-and-fullscreen) governs the client's own or restored maximize request instead, deciding whether that request lands in the edges. A rule that never sees a client request stays on the column unless `default_maximize_to_edges` is set.

Dialogs float by default. Use `default_floating = false` in a matching rule to force one into the layout.

X11 windows marked as popup menus, dropdowns, tooltips, or other client-placed popups bypass window rules, including broad application rules that force tiling or maximize. Persistent torn-off menus marked `_NET_WM_WINDOW_TYPE_MENU` remain managed and follow window rules unless they request override-redirect. If an application publishes its popup type or override-redirect flag after opening, Andromeda switches it to popup handling immediately, restores its client-requested position and size, and clears maximize and fullscreen state. These popups do not appear in `andromeda windows`.

Some Wine and Proton native Wayland builds expose context menus as untitled, unparented `xdg_toplevel` windows. These receive normal window rules and have no popup anchor, so they can open centered or maximized. Hover focus can also return to the application while the pointer travels toward the menu. Such a client needs to supply a popup role and placement information. For affected applications, use the runtime's X11 driver. With Proton builds supporting both Wayland environment options, use this per-application Steam launch option:

```sh
PROTON_ENABLE_WAYLAND=0 PROTON_USE_WAYLAND=0 %command%
```

Restart the application after changing its driver. Its main window should then report `xwayland: true` in `andromeda windows --json`. The plain-text listing uses `-` as a placeholder for an empty title; matching the literal `-` does not select an untitled window. `match.title = "^$"` matches a client-supplied empty title, including these native Wayland menus, but rules cannot supply their missing popup anchor.

A modal dialog [attaches to its parent](layout.md#dialogs) and ignores the settings above, since it goes wherever its parent goes. `attach_to_parent = false` keeps it an ordinary window that these settings place. It is checked again whenever the rules change, so a reload detaches or attaches open dialogs.

A rule that matches the parent window also covers its dialogs. This is how to opt out an application whose file pickers come from the desktop portal: those dialogs carry the portal's app id, such as `xdg-desktop-portal-gtk`, not the application's. A rule that matches the dialog itself takes precedence over its parent's.

```toml
[[window_rule]]
match.app_id = "^org\\.mozilla\\.firefox$"
attach_to_parent = false
```

## Size and Position Rules

| Key                           | Applies to | Description                                                      |
| ----------------------------- | ---------- | ---------------------------------------------------------------- |
| `default_floating_size_px`    | Floating   | Logical-pixel size, such as `{ width = 800, height = 600 }`.     |
| `default_floating_size`       | Floating   | Fraction of the output usable area.                              |
| `default_scrolling_extent_px` | Scrolling  | Initial logical-pixel extent along the strip, up to 4 viewports. |
| `default_scrolling_extent`    | Scrolling  | Initial fractional extent along the strip, 0.1 to 4.0.           |
| `default_position`            | Floating   | Position from a named anchor.                                    |

Pixel values take precedence over fractions. Each axis is optional. A tiled window remembers floating size and position rules until it first floats, and a floating window remembers its scrolling extent until it first tiles.

```toml
[[window_rule]]
match.app_id = "^org[.]example[.]Utility$"
default_floating = true
default_floating_size_px = { width = 800, height = 600 }
```

### Floating position

Coordinates are logical pixels within the output's usable area:

```toml
default_position = { x = 32, y = 24, anchor = "bottom_left" }
```

Accepted anchors are `center`, `top_left`, `top_right`, `bottom_left`, `bottom_right`, `top`, `bottom`, `left`, and `right`. Right and bottom anchors measure inward from those edges.

## Scratchpad placement

Store matching windows directly in a scratchpad:

```toml
[[scratchpad]]
name = "terminal"

[[window_rule]]
match.app_id = "^scratchpad-terminal$"
default_scratchpad = "terminal"
```

With no named definitions, use `"default"`. A hidden scratchpad keeps the new window hidden unless `default_focused = true` is also set. Output, workspace, and floating rules determine where and how it returns when restored.

The window opens with the size and position that `default_floating_size`, `default_floating_size_px`, and `default_position` give it, centered when no position is set, or opens fullscreen or maximized to the edges with `default_fullscreen` or `default_maximize_to_edges`. A window moved into a scratchpad later keeps its current size and position.

```toml
[[window_rule]]
match.app_id = "^scratchpad-terminal$"
default_scratchpad = "terminal"
default_floating_size = { width = 0.7, height = 0.7 }
```

## Workspace placement

`default_workspace` uses TOML type to distinguish positions and names:

```toml
default_workspace = 2
# default_workspace = "2"
# default_workspace = "CHAT"
```

An integer selects a one-based position. A string selects an exact, case-sensitive name. `default_output` restricts either form to one output. Names must already exist through a static inventory or a named workspace rule.

## Named scrolling columns

Give related applications the same column name:

```toml
[[window_rule]]
match.app_id = "^firefox$"
default_scrolling_column = "browsers"
default_scrolling_column_order = 10

[[window_rule]]
match.app_id = "^chromium$"
default_scrolling_column = "browsers"
default_scrolling_column_order = 20
```

The name is local to a workspace. The first matching window creates the column and sets its extent.

Add `default_column_display = "tabbed"` to keep such a column as [tabs](layout.md#tab-groups): each matching window that opens tabs itself with the windows stacked beside it in the column it joins or creates.

## Settings updated while a window is open

| Key                       | Description                                                                                                                                                                                                                                                            |
| ------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `opacity`                 | Surface opacity from 0.0 to 1.0.                                                                                                                                                                                                                                       |
| `touchpad_scroll_factor`  | Touchpad scroll multiplier from 0.1 to 10.0. It takes the place of the automatic one for Chrome and Electron apps, see [Touchpad](input.md#touchpad).                                                                                                                  |
| `blur`                    | Enable or disable window blur, including translucent Andromeda title bars.                                                                                                                                                                                               |
| `blur_popups`             | Apply blur to descendant XDG popups.                                                                                                                                                                                                                                   |
| `blur_ignore_alpha`       | Skip blur below an alpha threshold.                                                                                                                                                                                                                                    |
| `blur_optimized`          | Override the global optimized-blur choice.                                                                                                                                                                                                                             |
| `confine_pointer`         | Keep the pointer inside this window while it has keyboard focus (default `false`).                                                                                                                                                                                     |
| `allow_shortcuts_inhibit` | Allow client-requested keyboard shortcut inhibition (default `true`). Set `false` to keep compositor shortcuts available. See [Keyboard shortcuts inhibition](#keyboard-shortcuts-inhibition).                                                                         |
| `background_render`       | Keep this window drawing while hidden (default `false`). See [Background rendering](#background-rendering).                                                                                                                                                            |
| `focus_on_activate`       | Override activation focus for this window.                                                                                                                                                                                                                             |
| `vrr`                     | Override the focused output's VRR policy.                                                                                                                                                                                                                              |
| `tearing`                 | `true` tears on any output, `false` never tears. Left out, the output and the client decide.                                                                                                                                                                           |
| `game`                    | Say whether this window is a game. Left out, Andromeda decides. See [Games](#games).                                                                                                                                                                                   |
| `show_fps`                | Draw the window's own frame rate in its corner.                                                                                                                                                                                                                        |
| `frame_limit`             | Frames a second this window may draw at most, from 10 to 1000. 0: no limit. See [Frame limit](#frame-limit).                                                                                                                                                           |
| `hdr`                     | Override the focused output's HDR policy.                                                                                                                                                                                                                              |
| `border_color_focused`    | Override `colors.border.focused`.                                                                                                                                                                                                                                      |
| `border_color_unfocused`  | Override `colors.border.unfocused`.                                                                                                                                                                                                                                    |
| `border_color_outer`      | Override `colors.border.outer`.                                                                                                                                                                                                                                        |
| `border_width`            | Override `appearance.border_width`, 0 to 100.                                                                                                                                                                                                                          |
| `outer_border_width`      | Override `appearance.outer_border_width`, 0 to 100.                                                                                                                                                                                                                    |
| `title_bar`               | `"on"` follows client decoration preferences, `"negotiated"` requires Wayland decoration negotiation selecting server-side decorations, `"forced"` forces a title bar, and `"off"` hides it. Overrides `appearance.title_bar.mode`; omission inherits the global mode. |
| `title_bar_buttons`       | Title bar buttons for this window, from the title outward: any of `"minimize"`, `"maximize"`, and `"close"`, or `[]` for none. Overrides `appearance.title_bar.buttons`; omission inherits it.                                                                         |
| `corner_radius`           | Override `appearance.corner_radius`, 0 to 100.                                                                                                                                                                                                                         |
| `shadow`                  | Override `appearance.shadow.enabled`.                                                                                                                                                                                                                                  |
| `border_effect`           | Replace `effects.border` with a border preset or pool, or `"off"` to disable it.                                                                                                                                                                                       |
| `window_effect`           | Replace `effects.window` with a window preset or pool, or `"off"` to disable it.                                                                                                                                                                                       |

These values refresh when matching identity or state changes. Fullscreen bypasses rule opacity unless [`appearance.opaque_fullscreen`](appearance.md#window-appearance) is `false`.

### Games

While a game fills a screen, apps you can't see make room for it on any power profile: after 5 seconds hidden they get
less processor time and, on processors that have them, only the efficiency cores. Apps that play sound, are in a call,
copy files or hold the screen awake are left alone, and nothing is stopped. It ends when you leave the game. To leave an
app out, give it a rule with `qos = "never_throttle"`.

A window counts as a game when it says so itself (the `game` content type), when Steam, Lutris, Heroic or umu started
it, when its window class is `steam_app_…` or `gamescope`, or when its app is in the Game category. Stores and
launchers do not count. A rule has the last word, and **Add a game** in Settings → Games writes one for you:

```toml
[[window_rule]]
match.app_id = "^my-game$"
game = true
```

### Frame limit

A limit keeps a game cooler and quieter, and a steady 60 looks better than a rate that swings between 70 and 110:

```toml
[[window_rule]]
match.app_id = "^my-game$"
frame_limit = 60
```

It needs no help from the game. Andromeda answers the game's frame callback and gives its buffers back only when the
next frame may start, and shows each frame as soon as it is drawn. On a display with a fixed refresh rate choose the
whole rate or a half or third of it (60, 30 or 20 on a 60 Hz display): every frame then stays on the display equally
long. With variable refresh any limit is smooth; a little under the display's highest rate keeps a game inside its range.

`andromeda msg window-frame-limit:60` limits the focused window until it closes, `off` lifts the limit and `rule` goes
back to the rule. `andromeda frame-rates` shows how fast every game draws, and the rate of its slowest frames. An X11 game that copies its frames instead of handing them over may not follow a
limit while its V-Sync is off.

### Border colors

Each `border_color_*` key is independent: an unset key keeps the [`[colors.border]`](appearance.md#border-colors) color. Combined with the state selectors, they tell floating, pinned, or scratchpad windows apart:

```toml
[[window_rule]]
match.is_scratchpad = true
border_color_focused = "#E5C07BFF"
border_color_unfocused = "#5C4A2AFF"
```

### Decoration

An omitted `title_bar` inherits `[appearance.title_bar] mode`. An explicit `title_bar = "on"` follows the client's decoration preference, or shows Andromeda's bar if no preference is known. Use `"negotiated"` to show it only when Wayland decoration negotiation selects server-side decorations, `"forced"` to force a bar, or `"off"` to hide it. Both `"on"` and `"negotiated"` follow managed Xwayland windows' decoration hints. Rules override every global mode: `"forced"` can enable a bar with global `"off"`, and `"on"` can honor CSD requests with global `"forced"`. A later matching `"on"` or `"negotiated"` rule replaces an earlier override with its corresponding decoration policy. Changes apply to existing windows, including state-based rules and config reloads. Fullscreen and tiled tab groups still suppress the bar.

```toml
[[window_rule]]
match.app_id = "^my-editor$"
title_bar = "forced"

[[window_rule]]
match.app_id = "^my-editor$"
match.title = "^Preferences$"
title_bar = "on"
```

Forcing a title bar does not remove client-drawn headerbars or controls.

Keep enabled title bars available for mouse-only restore by default, or hide them only while maximized to edges:

```toml
[[window_rule]]
match.is_maximized_to_edges = true
title_bar = "off"
```

The matcher also accepts `false` and updates when an existing window enters or leaves this state, whether through a keybind, application request, or title bar.

Changing title bar presence adjusts tiled content space and maximized floating content sizes. Border-only overrides below keep layout spacing unchanged.

`border_width`, `outer_border_width`, `corner_radius`, and `shadow` change what Andromeda draws around the windows a rule matches. Layout spacing keeps using the global border widths, so a rule never moves other windows: a thinner border leaves its gap empty, and a thicker one draws into the gap. The shadow's softness, offsets, and color stay global.

An application that draws its own rounded corners and shadow looks best without Andromeda's:

```toml
[[window_rule]]
match.app_id = "^org[.]gnome[.]TextEditor$"
border_width = 0
corner_radius = 0
shadow = false
```

### Effects

```toml
[[window_rule]]
match.app_id = "^mpv$"
border_effect = "off"
window_effect = "scanlines"
```

Names refer to `[effects.preset.<name>]` or `[effects.pool.<name>]` tables of the matching kind. See [Effects](effects.md#turn-a-default-off-for-one-window-or-output).

## The only tiled column

`match.is_alone` reacts while a window is alone in its workspace's tiled layout:

```toml
[[window_rule]]
match.is_alone = true
default_maximize = true
```

In scrolling layouts, a column can hold several windows, stacked or shown as tabs, and they are all in the alone state together. `default_maximize` and `default_scrolling_extent` act on the column, so they stay applied while its windows share it. Master and dwindle layouts have no scrolling columns, so there `match.is_alone` still means the window is the only tiled window. Fullscreen and maximize-to-edges cover the whole output instead, so they only apply while the window is also the only tiled window; any other tiled window removes them.

The effect is removed when another column appears or when its window leaves the column, and restored when the window returns to the only column. A window that opens with `default_pinned = true` opens floating, so it never opens in the alone state.

Combine it with other selectors when only one application should receive the behavior:

```toml
[[window_rule]]
match.is_alone = true
match.app_id = "^firefox$"
default_scrolling_extent = 0.8
```

## The only window on the workspace

`match.is_alone` asks about the tiled layout, so a float beside a window does not take the match away: fullscreen, maximize, and scrolling extents keep following the tiled layout. `match.is_only_window` is the stricter question, and the one the [settings updated while a window is open](#settings-updated-while-a-window-is-open) ask. Nothing else may occupy the workspace, a float as much as a tile, so a tiled window and a float next to it both stop matching it:

```toml
[[window_rule]]
match.is_only_window = true
border_width = 0
outer_border_width = 0
```

A pinned window floats above the workspace rather than on it, and a scratchpad window has left it, so neither one takes the match away. The rule follows the window as company comes and goes. It does not drive the fullscreen, maximize, and extent effects above; those keep following `match.is_alone`, with fullscreen and maximize-to-edges also requiring the window to be the only tile.

## The window being shared

`match.is_cast_target` holds while a client captures the window itself, as a portal window share does, and lets go when the capture ends. Sharing a whole output does not match it. A frame that shows what is on air:

```toml
[[window_rule]]
match.is_cast_target = true
border_width = 5
border_color_focused = "#40C057FF"
border_color_unfocused = "#40C057FF"
```

The frame is not part of the captured image, so viewers never see it. A window screenshot captures the window too, so the rule also flashes on for one.

## Examples

```toml
# Blur every window
[[window_rule]]
blur = true

# Float a utility
[[window_rule]]
match.app_id = "^org[.]pulseaudio[.]pavucontrol$"
default_floating = true
default_floating_size = { width = 0.5, height = 0.6 }

# Place a game on workspace 4
[[window_rule]]
match.app_id = "^steam_app_[0-9]+$"
default_workspace = 4
default_fullscreen = true

# Enable VRR for game content
[[window_rule]]
match.content_type = "game"
vrr = "always"

# Dim unfocused windows
[[window_rule]]
match.is_focused = false
opacity = 0.85

[[window_rule]]
match.is_focused = true
opacity = 1.0
```

Effect pool choices stay with the mapped window across focus/title rule changes. Returning to a previously used pool restores its valid remembered member. Runtime effect overrides take precedence over rules; suppression preserves the underlying selection. See [Effects](effects.md#pools).

### Pointer confinement

Use `confine_pointer` for games that release their pointer lock in menus:

```toml
[[window_rule]]
match.app_id = "^steam_app_.*$"
confine_pointer = true
```

The rule applies to floating, tiled and fullscreen windows. It takes effect when that window has keyboard focus and the pointer is inside its visible content. Client-requested pointer locks still work; confinement resumes when the client releases its lock. Reloading the configuration updates existing windows, and a later matching rule can disable confinement with `confine_pointer = false`.

Use a focus or workspace keybind to escape. With focus-follows-mouse enabled, small movements over the window you just left do not refocus it; leaving and re-entering it, clicking it, or explicitly focusing it allows confinement again. Compositor cursor warps remain available. Confinement is suspended during session lock, overview, compositor move/resize and client drag operations.

### Keyboard shortcuts inhibition

Keep compositor shortcuts available in a virtual machine or remote desktop window:

```toml
[[window_rule]]
match.app_id = "^virt-manager$"
allow_shortcuts_inhibit = false
```

Use the application's ID reported by `andromeda windows --json`. The default is `true`, and a later matching rule can allow requests again with `allow_shortcuts_inhibit = true`.

This setting controls client-requested inhibition. Reloading the configuration or changing which rules match also updates existing client inhibitors. The [manual passthrough toggle](keybinds.md#keyboard-shortcuts-inhibition) remains available as an explicit override, even when the rule denies client requests. If you use the toggle to deactivate an inhibitor, rule changes preserve that choice until you toggle it again or the client creates a new inhibitor.

### Background rendering

A window that no output shows, because it sits on another workspace, in a hidden tab or in a hidden scratchpad, is told it is suspended and receives no frame callbacks, so it can stop drawing. Applications that tie other work to their drawing loop can stall or degrade in that state. Use `background_render` for them:

```toml
[[window_rule]]
match.app_id = "^obs$"
background_render = true
```

A matching window is not suspended while hidden and receives frame callbacks at its output's refresh rate, so it keeps running as if it were shown. Andromeda still does not draw it. This costs the CPU and GPU time the application spends drawing in the background. Reloading the configuration updates open windows.
