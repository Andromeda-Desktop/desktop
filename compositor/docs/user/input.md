# Input

Configure keyboard, pointer, touchpad, tablet, cursor, and focus behavior under `[input]`.

## Settings

```toml
[input]
middle_click_paste = false
client_window_drag = true
window_snapping = true
window_drag_toggle = "none"
mod_right_double_click = "none"
```

`middle_click_paste = false` disables primary-selection paste, including Shift+Insert. The regular Ctrl+C and Ctrl+V clipboard is unaffected. Applications started while primary selection is disabled must be restarted after it is re-enabled.

`window_snapping = true` (the default) enables edge and corner drop zones for floating windows in any layout, using title bar, client move, or Mod+drag. Set it to `false` to drop windows exactly where released. A preview shows the placement before release. Left, right, top, and bottom edges snap to the corresponding half of the screen. All four corners snap to quarters. Maximize remains available through the title bar button, double-click, or an action. The targets respect panels, layout struts, gaps, borders, title bars, and client size limits, all in logical coordinates.

Dragging a snapped or maximized window away restores its normal size under the pointer, keeping the title bar and content aligned while the application redraws. Snapping on another monitor maps the normal restore position to that monitor. Shared monitor edges require a 150 ms dwell before offering a zone, so dragging straight across monitors remains possible. Tiled, pinned, scratchpad, overview, data-device, and toplevel-transfer drags do not use these zones. Keyboard actions `window-snap:<region>` and `window-unsnap` work independently of the pointer setting. See [Actions](actions.md).

`client_window_drag = false` ignores move requests from applications, such as dragging a client-side title bar or the empty tab strip of Chromium, Firefox, or Electron apps. Ordinary window moves then use Mod+drag, keybinds, or an enabled [Andromeda title bar](appearance.md#title-bar). Resizing from client-side borders and tab tear-off operations using `xdg-toplevel-drag-v1` are unaffected.

When the title bar is shown by `[appearance.title_bar] mode` or a window rule, dragging empty server-side title bar space moves a window without a modifier. Double-click it to maximize or restore. Floating windows resize by dragging the frame's edges or corners with the left button without a modifier, whether or not the Andromeda title bar is shown. This also works for individually floated windows in tiling layouts. Tiled windows use Mod+right-drag for compositor resizing. Application content and client-side resize controls keep their normal pointer behavior. These compositor-owned interactions work with `client_window_drag = false`.

Title bar presses keep the normal cursor until the pointer crosses a threshold of 10 logical pixels from its position at the original button press. Andromeda then starts dragging and switches to the grabbing cursor. Movement before an application's move request counts toward that threshold. If the pointer has already crossed it, dragging starts immediately without requiring another motion event or another threshold.

In tiled layouts, pressing a client-side or Andromeda title bar focuses and reveals the window while keeping it in the layout. It detaches only after the pointer crosses the drag threshold. Holding or releasing a stationary press preserves the spacing between windows, including while applications repaint.

Dropping a floating window settles it into the usable area with the move animation: however far out of frame it was dragged, at release it glides back until at least a quarter of the window (10 to 75 logical pixels) is visible. Nothing else moves a floating window that is already inside that margin, including focus changes.

Mod+right-click drags a window's resize edge. `mod_right_double_click` gives a second Mod+right-click on the same window a job beyond resizing:

| Value        | Behavior                                                                                                                                                                                                                                                                                   |
| ------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `"none"`     | (default) Mod+right-click only drags a resize edge.                                                                                                                                                                                                                                        |
| `"maximize"` | A second Mod+right-click on the same window within 300 ms and 8 px of the first toggles maximize, with the same target a client's titlebar double-click picks: `client_maximize` decides between the column and the edges for a tiled window, and a floating window fills the usable area. |

With `"maximize"`, the first click starts resizing only once the pointer moves more than 8 px from the press, and then resizes the edge under the press. A `Mod+MouseRight` keybind overrides the built-in button entirely.

`window_drag_toggle` controls what pressing the other main mouse button does during a window drag:

| Value        | Behavior                                                |
| ------------ | ------------------------------------------------------- |
| `"none"`     | Leave the drag unchanged.                               |
| `"floating"` | Toggle whether the dropped window is tiled or floating. |
| `"pinned"`   | Toggle whether the dropped window is pinned.            |

The state changes when the window is dropped. Unsupported transitions, such as pinning a fullscreen window, leave the window unchanged.

### Detached tabs and panels

Andromeda supports `xdg-toplevel-drag-v1` for native Wayland applications that implement it, including Chromium-based browsers. During a pointer drag, a detached window follows the pointer above ordinary windows and stays outside the tiling layout. Windows underneath it can receive the drop, allowing the application to merge a tab or dock a panel. If the application keeps the detached window after the drop, Andromeda places it using normal tiled or floating window-drag behavior. No additional configuration is needed.

### Input capture

**Not available yet:** `xdg-desktop-portal-andromeda` does not offer the InputCapture portal, so applications cannot share the keyboard and pointer this way. Once it does, the portal provides screen-edge activation, keyboard events and modifiers, pointer motion, buttons, and scrolling. Press **Ctrl+Alt+Escape** to restore local control. Applications can request optional remembered approval through restore tokens. Clipboard sharing, touch, tablet, and gesture capture are not supported. See [Input capture](security.md#input-capture) for the complete support table and permission behavior.

### Keyboard

```toml
[input.keyboard]
layout = ""           # empty uses the system keymap
variant = ""
options = ""
model = ""
repeat_rate = 25
repeat_delay = 600
numlock_toggle = true
track_layout = "global"
```

| Key              | Range or values          | Description                                        |
| ---------------- | ------------------------ | -------------------------------------------------- |
| `repeat_rate`    | 0 to 1000 Hz             | Key repeats per second; `0` disables repeat.       |
| `repeat_delay`   | 0 to 10000 ms            | Delay before a held key repeats.                   |
| `numlock_toggle` | bool                     | Enable NumLock for the first physical keyboard.    |
| `track_layout`   | `"global"` or `"window"` | Choose session-wide or per-window layout tracking. |

Use a comma-separated layout list to configure several layouts:

```toml
[input.keyboard]
layout = "us,de"
options = "grp:alt_shift_toggle"
```

`options` accepts XKB options such as `caps:escape` or `compose:ralt`. Invalid layouts, variants, and models are reported in the log and fall back to the system default. Run `xkbcli list` to inspect available values.

Caps Lock lets go when it is pressed, not when the key comes up, so fast typing gives "Hello" and not "HEllo". Options that turn the key into something else keep their own behavior.

When `[input.keyboard]` sets none of `layout`, `variant`, `options`, and `model`, Andromeda uses the X11 keymap configured with `localectl set-x11-keymap`, read from systemd-localed at startup and on every config reload. Run `andromeda msg config-reload` to apply a keymap changed with `localectl`. Without systemd-localed, the `XKB_DEFAULT_*` environment variables apply, then `us`. A `[[input.device]]` rule that sets any of these keys uses only its own and `[input.keyboard]`'s values.

Run `andromeda keyboard-layouts` to list the configured layouts. The active one is prefixed with `*`.

#### Layout switching

The packaged configuration binds Super+Space to `keyboard-layout-next-or-launcher`. It cycles the configured physical keyboard layouts, also on the lock screen. With one layout it opens the desktop shell's launcher.

Bind `keyboard-layout-next` to cycle on another chord without the launcher:

```toml
[keybinds]
"Mod+Shift+K" = "keyboard-layout-next"
```

`andromeda msg keyboard-layout-next` provides the same action for scripts, and `andromeda msg "keyboard-layout-set:Nepali"` switches to one layout by the name `andromeda keyboard-layouts` prints. Physical keyboards that provide the selected layout stay synchronized. Virtual keyboards retain their application-provided keymap.

The lock screen starts with a layout that types Latin letters when the active one, such as Nepali, types none and another configured layout does. Unlocking goes back to the layout from before. The layout can be changed on the lock screen too.

When an input method removes its virtual keyboard, Andromeda restores the keyboard that supplied the input. Held shortcut modifiers stay active until they are released, even when another connected keyboard is idle.

Physical keyboards share lock state, including uinput keyboards without LED feedback, such as a screen recorder's global-hotkey helper or a mouse's auxiliary keyboard interface. Toggling a lock on one device updates the others before they process further input. Ordinary keys from another device leave NumLock, CapsLock, and ScrollLock unchanged, and their LEDs reflect the shared state.

Configuration reloads preserve locks. An unchanged keymap also retains held-key and latch state; a changed keymap restores locks and latched modifiers by name. Newly connected keyboards inherit the current locks, even after all previous keyboards have disconnected. `numlock_toggle` supplies the initial NumLock state rather than overriding later user choices during hotplug or reload.

Wayland virtual keyboards retain their client-provided keymap and modifier state. Their lock changes update the shared state without replacing unrelated locks with a stale snapshot. Input-method echoes do not change shared locks.

#### Tracking the layout per window

`track_layout` accepts:

| Value      | Behavior                                             |
| ---------- | ---------------------------------------------------- |
| `"global"` | Use one active layout for the session.               |
| `"window"` | Remember the active layout for each focused surface. |

In window mode, a surface that has not been focused before starts with the first configured layout, or on the lock screen with the first that types Latin letters. Reloading keyboard configuration clears remembered surface layouts.

### Touchpad

```toml
[input.touchpad]
# enabled = true
tap = true
# tap_and_drag = false
# drag_lock = "sticky"
natural_scroll = true
left_handed = false
# accel_profile = "adaptive"
# sensitivity = 0.5
# scroll_factor = 1.5
# disable_while_typing = true
# disable_on_external_mouse = true
# scroll_method = "edge"
# click_method = "clickfinger"
# tap_button_map = "left_middle_right"
```

Omitted values preserve the device's libinput defaults. Explicit unsupported settings are reported in the log.

| Key                         | Description                                                                                                                                                                              |
| --------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `enabled`                   | Enable or disable touchpad input.                                                                                                                                                        |
| `tap`                       | Enable tap-to-click.                                                                                                                                                                     |
| `tap_and_drag`              | Keep dragging after a tap when the finger stays down and moves.                                                                                                                          |
| `drag_lock`                 | Keep dragging after the finger lifts during a tap-and-drag: `"off"` disables it, `"timeout"` ends the drag shortly after the finger lifts, `"sticky"` holds the drag until the next tap. |
| `natural_scroll` | Reverse scrolling, and three-finger gesture direction unless `natural_swipe` is set. |
| `natural_swipe` | Three-finger gesture direction on its own. Unset follows `natural_scroll`. |
| `left_handed`               | Swap the primary and secondary buttons.                                                                                                                                                  |
| `accel_profile`             | Use `"flat"`, `"adaptive"`, or a custom acceleration curve.                                                                                                                              |
| `sensitivity`               | Pointer speed from -1.0 to 1.0.                                                                                                                                                          |
| `scroll_factor`             | Application scroll multiplier from 0.1 to 10.0.                                                                                                                                          |
| `disable_while_typing`      | Disable the touchpad during keyboard input.                                                                                                                                              |
| `disable_on_external_mouse` | Disable the touchpad while an external mouse is connected.                                                                                                                               |
| `scroll_method`             | Scroll gesture for application content: `"two_finger"`, `"edge"`, or `"none"` to disable.                                                                                                |
| `click_method`              | Use `"button_areas"` or `"clickfinger"`.                                                                                                                                                 |
| `tap_button_map`            | Buttons for one-, two-, and three-finger taps: `"left_right_middle"` or `"left_middle_right"`.                                                                                           |

`scroll_method` selects the gesture a touchpad-style device uses to scroll applications. Devices support a subset (`libinput list-devices` reports them); an unsupported value is logged and ignored. An `input.device` rule that sets `scroll_method` replaces that device's `scroll_button` scrolling, including its lock, and a rule that sets `scroll_button` takes the device's scrolling away from the `[input.touchpad]` gesture. Mice and other device classes never inherit `[input.touchpad] scroll_method`.

`scroll_factor` also accepts per-axis values:

```toml
scroll_factor = { horizontal = 2.0, vertical = 1.5 }
```

This factor changes continuous two-finger application scrolling. Overview navigation uses the factors documented in [Workspaces Overview](workspaces-overview.md#settings-and-behavior).

Chrome, Brave, Edge and Electron apps make almost five times the distance of a touchpad movement that other apps make. Andromeda sends them less, so a page there moves as far as one in Files. A version whose own fix is on gets the full distance. The wheel of a mouse is not touched. To give one of them the speed it has on other desktops, set its window rule, here by its app id as `andromeda windows` lists it:

```toml
[[window_rule]]
match.app_id = "^google-chrome$"
touchpad_scroll_factor = 1.0
```

#### Gestures

Swipes of three and four fingers and a four-finger pinch each have a use, which `[gestures]` can change, as can Settings under Keyboard and mouse:

| Section                       | Fingers               | Built-in use                                                                                                                                        |
| ----------------------------- | --------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- |
| `[gestures.three_vertical]`   | Three, up or down     | Along the output's [workspace axis](workspaces.md#workspace-axis) it switches workspaces. Across it, it moves through the windows of the workspace. |
| `[gestures.three_horizontal]` | Three, left or right  | The same rule, so with the default vertical axis it moves through windows.                                                                          |
| `[gestures.four_vertical]`    | Four, up or down      | Opens and closes the overview.                                                                                                                      |
| `[gestures.four_horizontal]`  | Four, left or right   | Nothing.                                                                                                                                            |
| `[gestures.four_pinch]`       | Four, closing or open | Opens and closes the overview.                                                                                                                      |

`use` picks one of these:

| Value          | Description                                                                                                           |
| -------------- | --------------------------------------------------------------------------------------------------------------------- |
| `"auto"`       | The built-in use above.                                                                                               |
| `"workspaces"` | Switch workspaces, following the fingers. Not for the pinch.                                                          |
| `"windows"`    | Scroll the strip of windows, or step through the window switcher where the layout has no strip. Not for the pinch.    |
| `"overview"`   | Open and close the overview, following the fingers. Not for sideways swipes, which can run `overview-toggle` instead. |
| `"actions"`    | Run an action for each way.                                                                                           |
| `"none"`       | Nothing.                                                                                                              |

With `"actions"`, `left` and `right`, `up` and `down`, or `in` and `out` name the action for each way. Any action accepted by a keybind works. It runs once per gesture, as soon as the fingers have clearly moved. With `repeat = true` it runs again for each further step the fingers go, either way, which suits volume and brightness:

```toml
[gestures.four_horizontal]
use = "actions"
left = "shell:volume-down"
right = "shell:volume-up"
repeat = true

[gestures.four_pinch]
use = "actions"
in = "workspace-toggle-show-desktop"
```

Applications get a swipe when neither way of moving that many fingers has a use, and they always get pinches of two or three fingers and swipes of five.

### Mouse

```toml
[input.mouse]
natural_scroll = false
left_handed = false
# accel_profile = "flat"
sensitivity = 0.0
scroll_wheel_step = 60
# scroll_button = "MouseBack"
# scroll_button_lock = false
```

`sensitivity` ranges from -1.0 to 1.0. `scroll_wheel_step` accepts 1 to 1000 logical pixels per layout-scroll action. `left_handed` swaps the primary and secondary buttons; omit it to preserve the device default.

Omitting `accel_profile` preserves the device default. A custom libinput curve uses this form:

```toml
accel_profile = "custom 0.2 0.0 0.5 1.0 2.0"
```

`scroll_button` turns pointer motion into scrolling while the named button is held. Set `scroll_button_lock = true` to toggle that mode with a press instead. Accepted names are `MouseLeft`, `MouseRight`, `MouseMiddle`, `MouseBack`, and `MouseForward`.

`scroll_wheel_step` controls the distance used by layout scroll actions, not the scrolling sent to applications.

### Per-device overrides

Use `[[input.device]]` for a device whose case-sensitive name exactly matches the `Device` value from `libinput list-devices`:

```toml
[[input.device]]
name = "Acme Split Keyboard"
layout = "us"
variant = "colemak_dh"
model = "pc104angle"
repeat_rate = 40
repeat_delay = 250

[[input.device]]
name = "Acme Precision Touchpad"
tap = true
natural_scroll = false
left_handed = false
scroll_method = "edge"
click_method = "clickfinger"

[[input.device]]
name = "Acme Gaming Mouse"
accel_profile = "flat"
sensitivity = 0.0

[[input.device]]
name = "Acme Controller Touchpad"
enabled = false
```

Each rule inherits its keyboard, touchpad, or mouse class settings and replaces only the keys it contains. `enabled = false` turns off a keyboard, touchpad, or mouse. Duplicate rules for the same device name are rejected.

### Tablet

```toml
[input.tablet]
enabled = true
map_to_output = "DP-1"
map_to_focused_output = false
map_to_focused_window = false
left_handed = false
calibration_matrix = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0]
```

| Key                     | Description                                        |
| ----------------------- | -------------------------------------------------- |
| `enabled`               | Enable tablet and pad input.                       |
| `map_to_output`         | Confine the tablet to a connector or monitor name. |
| `map_to_focused_output` | Follow the output holding keyboard focus.          |
| `map_to_focused_window` | Map the tablet area to the focused window.         |
| `left_handed`           | Flip the tablet orientation.                       |
| `calibration_matrix`    | Pass a six-number calibration matrix to libinput.  |

Focused-window mapping takes precedence over focused-output mapping, which takes precedence over `map_to_output`.

### Touch

```toml
[input.touch]
enabled = true
map_to_output = "eDP-1"
```

| Key             | Description                                         |
| --------------- | --------------------------------------------------- |
| `enabled`       | Turn the touchscreen on or off.                     |
| `map_to_output` | Confine touch input to a connector or monitor name. |

With `enabled = false` the screen ignores fingers, while mice, touchpads, and pens keep working. The touchscreen stays on while no mouse or touchpad is connected and switched on, and while a 2-in-1 is folded into a tablet, so touch always works where it is the only way in.

Without `map_to_output`, a touchscreen maps to the output its device reports, or else to the built-in panel (`eDP-`, `LVDS-`, or `DSI-`) when exactly one is enabled. Otherwise it spans the whole output layout.

A touchscreen reports its output through the `WL_OUTPUT` udev property, which names a connector. A udev rule can set it so each touchscreen keeps its own monitor without the global `map_to_output`:

```text
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{idVendor}=="1234", ATTRS{idProduct}=="5678", ENV{WL_OUTPUT}="DP-1"
```

### On-screen keyboard

Tiled, maximized and snapped windows make room for the on-screen keyboard wherever it stands. Each one gives up only what the keyboard covers of it and keeps the largest part of its place above, below, left or right of the keyboard. It moves once the keyboard rests, not while it is dragged. A window that would keep less than half of its place, as with the keyboard in the middle of the screen, stays as it is under the keyboard; at an edge of the screen 30 % is enough. Floating windows keep their size and place; one that opens meanwhile starts beside the keyboard where it fits.

When the keyboard would cover the text cursor of the focused window, that window is shown higher, even if its title bar leaves the screen, or lower under a keyboard at the top. It comes back when the keyboard closes, the window loses focus, or the overview opens. Its saved place does not change. X11 windows report no text cursor, so they do not move.

### Cursor

```toml
[input.cursor]
theme = ""
size = 24
hardware_cursor = true
follows_focus = false
hide_when_typing = false
hide_timeout_ms = 0
shake_to_find = true
```

| Key                | Range or values | Description                                        |
| ------------------ | --------------- | -------------------------------------------------- |
| `theme`            | string          | Xcursor theme; empty uses the environment default. |
| `size`             | 1 to 512        | Cursor size in logical pixels.                     |
| `hardware_cursor`  | bool            | Use a hardware cursor plane when available.        |
| `follows_focus`    | bool            | Follow keyboard-driven window focus.               |
| `follows_focus_floating` | bool      | Whether `follows_focus` also acts on workspaces in the `floating` layout (default `false`). |
| `hide_when_typing` | bool            | Hide after a non-modifier key press.               |
| `hide_timeout_ms`  | 0 to 3600000    | Hide after inactivity; `0` disables the timeout.   |
| `shake_to_find`    | bool            | Shaking the mouse shows the pointer large until it rests (default `true`). |

Set `hardware_cursor = false` to work around hardware cursor flicker or disappearance. Set `hide_timeout_ms` to a value from 1 to 3600000 to hide an inactive cursor; `0` disables the timeout.

With `shake_to_find = true`, moving the mouse or a finger on the touchpad quickly back and forth shows the arrow about four times as large, so a pointer lost on a big or busy screen is easy to spot. It returns to its size when the motion ends, and at once when a button is pressed. Nothing happens while a button is held, in a game that locks the pointer, or in an app that hides it.

`follows_focus = true` moves the cursor to a newly focused window after keyboard-driven focus and transfer actions. Moving the focused window with a keybind, such as a move, swap, consume, or `window-move-by`, moves the cursor to the window's center. New windows, activation requests, and the replacement focus after a close do not move the cursor, so it stays on a dock, bar, or tray icon. Pointer-driven focus and gestures do not move it either. `window-focus-warp:<id>` always moves the cursor regardless of this setting. Active-workspace output swaps keep the cursor and seat focus on the invoking output when this setting is false; when it is true, both follow the previously focused window to its new output.

### Drag edge scroll

```toml
[input.drag_edge_scroll]
enabled = true
trigger_zone = 30
delay_ms = 100
max_speed = 1500.0
```

While a drag-and-drop or a tiled window move (Mod+left-click or the tab bar) is held near either end of a scrolling layout, the layout scrolls so offscreen columns can be reached.

| Key            | Range or values | Description                                                      |
| -------------- | --------------- | ---------------------------------------------------------------- |
| `enabled`      | bool            | Enable edge scrolling during a data drag or a tiled window move. |
| `trigger_zone` | 1 to 1000       | Width of the zone at each end, in logical pixels.                |
| `delay_ms`     | 0 to 10000      | Time inside the zone before scrolling starts.                    |
| `max_speed`    | 1.0 to 100000.0 | Peak scroll speed in logical pixels per second.                  |

Speed rises from zero at the inner edge of the trigger zone to `max_speed` at the outer edge of the layout, so scrolling accelerates as the pointer pushes further in. The zone is clamped to half the viewport, so the two zones never overlap. `delay_ms = 0` starts scrolling as soon as the pointer enters the zone. `enabled = false` turns the behavior off entirely.

### Focus

```toml
[input.focus]
follows_mouse = "off"
follows_mouse_floating = false
follows_mouse_max_scroll = 0.5
hover_raises = true
```

`follows_mouse` acts on workspaces in a tiling layout. In the `floating` layout windows overlap, so a click gives focus unless `follows_mouse_floating = true`.

`follows_mouse` accepts `"off"`, `"sloppy"`, or `"always"`. The older `true` and `false` still load as `"sloppy"` and `"off"`.

| Value    | Behavior                                                                                                                                                         |
| -------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `off`    | Only clicks, keybinds, and activation move focus.                                                                                                                |
| `sloppy` | Moving the pointer onto a window focuses it. Focus given elsewhere by a keybind, a new window, or an activation stays while the pointer remains over its window. |
| `always` | Every pointer motion focuses the window under the pointer, and so does a scene change that leaves another window under a still pointer.                          |

Scrolling or dragging a layout beneath a stationary pointer does not change focus, and neither does pointer motion during scrolling. This follows the actual seat focus across tiled, floating, and pinned windows, including pinned windows whose owning workspace is inactive.

With `sloppy`, real pointer motion onto another window focuses it. A still pointer changes focus only after a workspace switch: once the switch settles, the window under the pointer takes focus. When explicit layout scrolling, a layout command such as a move, swap, consume, or expel, or leaving fullscreen puts a different window beneath the pointer, the next real pointer motion focuses it without a border crossing. A window that opens or takes focus away from the pointer keeps that focus while the pointer moves within the window it was already over.

With `always`, any real pointer motion focuses the window beneath it, even inside the window the pointer was already over. Once the layout settles after a workspace switch, a closed or minimized window, a layout command, layout scrolling, or leaving fullscreen, Andromeda also focuses the window under a still pointer, without scrolling the layout to reveal it. A keyboard focus change, a new window, or an activation keeps focus until the pointer next moves, unless `[input.cursor] follows_focus = true` carried the pointer to the newly focused window. If another window, such as a floating one, covers the spot where the pointer lands, the next motion focuses that window.

When a dialog has focus, motion within the parent window beneath the pointer keeps the dialog focused so the pointer can reach it. This applies to floating dialogs and lets tiled dialogs finish scrolling into view. Crossing back into the parent from another window, clicking it, or choosing it with a focus command still transfers focus to the parent. This behavior is the same with either value of `hover_raises`.

`hover_raises = false` narrows hovering to focus alone: the entered window does not move above its neighbors, so sweeping the pointer across a larger window underneath cannot bury the window above it. Clicks, keybinds, and activation still raise. The key only matters when `follows_mouse` is not `off`, and defaults to `true`.

While a client holds a pointer or keyboard grab, such as an open tray menu, hovering a window or crossing outputs preserves that grab and its keyboard focus. An outside click or explicit focus action can still dismiss the menu.

X11 windows that declare `Input=False` without `WM_TAKE_FOCUS`, including Steam's on-screen keyboard, receive pointer input without taking keyboard focus. Hovering or clicking the keyboard leaves typing directed at the previously focused window. These windows are also skipped when Andromeda chooses replacement focus after a window closes.

A fullscreen game that asks for the mouse gets it as soon as it has the focus, also when the pointer rests on another display, so switching back with the keyboard needs no click. Other windows leave the pointer where it is, unless `[input.cursor] follows_focus = true`.

`follows_mouse_max_scroll` limits how far Andromeda may scroll a layout to reveal that window, measured in viewport widths. `0.0` allows only fully visible windows. Omit the key for no limit.

### Large text

```toml
[input.accessibility]
large_text = true
```

While Super and Ctrl are held alone for 150 ms and the pointer rests, the desktop shell shows the text under the pointer large. Where an application gives no text, or the shell does not answer within 100 ms, the picture around the pointer is magnified 2.5 times instead, unless screen zoom is already on. Releasing a key or pressing any other key or button ends it. Nothing is shown on the lock screen or over a protected surface. While a password field has focus the shell still shows the text it can read under the pointer, but the picture is never magnified. Hover click waits while Super and Ctrl are held for large text. Off by default. Shortcuts with Super+Ctrl keep working.

### Screen reader

```toml
[input.accessibility]
screen_reader = true
```

Andromeda starts Orca (`orca --replace`) and gives it the keyboard over `org.freedesktop.a11y.KeyboardMonitor`, so its own shortcuts work. Super+Alt+S turns it on and off, also on the lock screen. Only the Orca that Andromeda started may read the keyboard; on the lock screen it reads no key. Virtual Terminal switching and Super+Alt+S work even while Orca takes every key. Orca is an optional package: if it is not installed, or stops more than three times within a minute, the setting goes back to off and a message says why. Off by default.

### Controller desktop input

Steam's desktop controller mappings can control native Wayland windows through Andromeda's X11 input emulation. Andromeda asks for permission on the first request and remembers the decision for the current session. See [X11 desktop input](security.md#x11-desktop-input) for consent and lock-screen behavior.
