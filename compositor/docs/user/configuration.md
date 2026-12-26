# Configuration

## Starting configuration

The packaged starting configuration is [`examples/config.toml`](https://github.com/noctalia-dev/andromeda/blob/main/examples/config.toml). Copy it before making local changes:

```sh
mkdir -p ~/.config/andromeda
cp /usr/share/andromeda/config.toml ~/.config/andromeda/config.toml
```

A manual installation under `/usr/local` places it at `/usr/local/share/andromeda/config.toml`. Nix users should prefer `programs.andromeda.settings` in Home Manager or hjem.

Andromeda watches the active configuration and applies valid changes when you save. Most options reload immediately; reference tables identify options that require a restart. If a reload fails, Andromeda keeps the last working configuration and tries again on the next save.

Without `-c`, Andromeda checks these locations in order:

1. `$XDG_CONFIG_HOME/andromeda/config.toml`
2. Each `$XDG_CONFIG_DIRS/andromeda/config.toml`
3. The packaged `share/andromeda/config.toml`

Use `andromeda -c <path>` to select one exact file. Andromeda never creates or modifies a user configuration automatically.

## Diagnostics

Configuration warnings and errors appear in a panel on the primary output. Errors keep the previous working configuration active. A warning-only panel closes after ten seconds; an error remains until the next successful reload.

Check a file without starting the compositor:

```sh
andromeda config validate
```

The command prints every diagnostic with its file, line, and column, and exits nonzero when it finds a problem.

List every configuration key the installed binary accepts:

```sh
andromeda config schema
andromeda config schema --json
```

Without `--json` it prints how many options each section has. With `--json` it prints each key's path, type, range, accepted values, format, and built-in default, plus the binary's `version` and `revision` (`null` for a build outside git). `name[]` marks the entries of an array of tables, such as `window_rule[].match.app_id`, and `<name>` a name you choose, such as `output.<name>.scale`.

Print the settings in use as one TOML file, with every include and `settings.toml` merged:

```sh
andromeda config export
andromeda config export full
```

`full` adds the built-in value of every key you left out. A configuration with errors prints them and exits nonzero.

## Include

Split a configuration into smaller files with required or optional includes:

```toml
[include]
files = [
  "appearance.toml",
  "keybinds.toml",
]

[include.optional]
files = [
  "~/.config/andromeda/andromeda-shell.toml",
]
```

Paths are relative to the file containing the include. `~`, `$VAR`, and `${VAR}` are expanded. Missing optional files are ignored and watched, so creating one later reloads the configuration.

Included files are applied in list order. The including file is applied last:

- Tables merge by key.
- Rule lists such as `[[window_rule]]` and `[[workspace]]` collect entries.
- Plain arrays and scalar values are replaced by the last file that sets them.
- Setting a rule list to `[]` discards entries collected earlier.

Every file must contain valid TOML. Duplicate device or workspace selectors, and an effect preset defined in two files, are errors even when they come from different files. At startup, any configuration error makes Andromeda use the default configuration and show an error banner; a reload keeps the previous configuration.

If any included file defines `[drm]`, also declare `[drm]` in the main file. This prevents an incomplete GPU exclusion policy from loading when an include is unavailable.

## Settings made in a settings app

Changes made from a desktop settings app (Andromeda's Settings) are written to
`settings.toml` next to `config.toml`. Andromeda loads it after `config.toml` and
its includes, without an include line, so a value chosen in the app wins over
the same key written by hand. Resetting a setting in the app removes it from
`settings.toml`, and the hand-written value or the default applies again. Keys
the app can change cover input, appearance, animation, layout, workspaces, the
overview, and focus; the list is in the private protocol's
`dsk_settings_manager_v1` documentation.

## Runtime overrides

Change a value in the running session without editing the file, for example to turn a touchpad off for a while:

```sh
andromeda config set input.touchpad.enabled false
andromeda config get input.touchpad.enabled
andromeda config unset input.touchpad.enabled
```

`config set <key> <value>` takes a dotted key, as in `andromeda config schema --json`, and a TOML value: quote strings for the shell and for TOML, as in `andromeda config set appearance.title_bar.font "'Inter 10'"`. Quote a key segment that holds a dot or other punctuation, as in `'output."HDMI-A-1".scale'`. A table or array value replaces what the file holds at that key, so a rule list such as `[[window_rule]]` cannot be extended one entry at a time, and `include` cannot be set.

Overrides live in memory only. They are never written to a file and last until the compositor exits. They stay on top of the file through reloads and `config-replace`, so saving the file never undoes them. A value that produces any new error or warning is refused and changes nothing; the reply lists why. Relative shader and profile paths need a file to resolve against, so give overrides absolute paths.

`config get <key>` prints the active value: the override, else the file's value, else the built-in default. Strings print bare and other values as JSON. With `--json` the reply is `{"value": ..., "override": true|false}`. A table key prints the whole table.

`config unset <key>` drops one override so the file or default applies again, and `config unset --all` drops every override.

## General

```toml
[general]
autostart = ["andromeda-shell", "kitty"]
mod_key = "Super"
xwayland = true
xwayland_native_resolution = "games"
xwayland_xsettings = true
focus_on_activate = false
developer_diagnostics = false
attach_modal_dialogs = true
honor_restored_maximize = false
```

| Key                          | Type         | Default                   | Description                                                                                                                                                                          |
| ---------------------------- | ------------ | ------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `autostart`                  | string array | `[]`                      | Commands started once with the session. Changes require a restart.                                                                                                                   |
| `mod_key`                    | string       | Super, or Alt when nested | Modifier represented by `Mod` in keybinds.                                                                                                                                           |
| `xwayland`                   | bool         | `true`                    | Start Xwayland lazily for X11 applications. Changes require a restart.                                                                                                               |
| `xwayland_native_resolution` | string       | `"games"`                 | Which X11 applications draw at the physical resolution of a scaled output: `"games"`, `"on"` for all, or `"off"` for none. `true` and `false` still work. Changes require a restart. |
| `xwayland_xsettings`         | bool         | `true`                    | Announce the interface scale and cursor theme to X11 applications through XSETTINGS. Turn it off to run your own XSETTINGS manager, such as `xsettingsd`. Changes require a restart. |
| `focus_on_activate`          | bool         | `false`                   | Let application activation requests focus and reveal their target.                                                                                                                   |
| `developer_diagnostics`      | bool         | `false`                   | When a frame or a shell main-loop pass blocks 250 ms or more, write a report to `~/.local/state/andromeda/stalls/`: thread samples, the main thread's stack, and the kernel stacks of GPU tasks. At most 6 reports per hour. |
| `attach_modal_dialogs`       | bool         | `true`                    | Attach a modal dialog to its parent, so it follows the parent and holds its input. See [Dialogs](layout.md#dialogs).                                                                 |
| `honor_restored_maximize`    | bool         | `false`                   | Honor maximize requests an application makes while its window opens, until it acknowledges its opening layout. Andromeda's own apps are honored without it, except as a new scrolling tile, which opens at `default_extent_fraction`. |

`Xwayland` must be installed and available on `PATH` when X11 support is enabled. It starts when the first X11 application connects.

X11 bounding shapes clip windows to their visible regions, including holes and separate rectangles. Shape changes apply while the window is open and are preserved in overview previews, window captures, and close animations. Input shapes remain independent, so a click-through overlay can keep drawing its visible widgets.

X11 applications have no per-output scale. They see every output at its logical size, and Andromeda upscales their windows on outputs with a scale above 1, which looks soft.

With the default `xwayland_native_resolution = "games"`, a game gets every pixel of the display. From the moment a game or a game launcher such as Steam opens a window, X11 applications see each output at its physical size, and a [game](window-rules.md#games) that covers its output is drawn at one pixel per screen pixel. Every other X11 window, a launcher and a game in a window included, keeps the size it had. A game that was already running when the first launcher opened may need a restart to offer the new resolutions.

With `xwayland_native_resolution = "on"` all X11 applications see each output at its physical size: a `3840x2160` output at scale `1.25` appears to them as `3840x2160` rather than `3072x1728`. Their windows render at one pixel per screen pixel and stay sharp, but X11 applications that do not scale their own interface look smaller on scaled outputs.

With `xwayland_xsettings = true`, Andromeda tells X11 applications that read XSETTINGS, such as GTK, Chromium, Electron, and Steam, the scale to draw their interface at: the largest output scale with `xwayland_native_resolution = "on"`, and `1` without it. It also announces `[input.cursor]` `theme` and `size`, the size scaled the same way. At native resolution X11 has one scale for every output, so on outputs with a smaller scale these applications look larger than native ones.

## DRM devices

Use `[drm]` only when Andromeda should leave a GPU unopened in a native session. Omit the section for automatic GPU discovery. Changes require a restart.

```toml
[drm]
ignored_pci_addresses = ["0000:01:00.0"]
# ignored_devices = ["/dev/dri/by-path/pci-0000:01:00.0-card"]
```

| Key                     | Type         | Default | Description                                                                 |
| ----------------------- | ------------ | ------- | --------------------------------------------------------------------------- |
| `ignored_devices`       | string array | `[]`    | Absolute card or render-node paths. Prefer stable `/dev/dri/by-path` links. |
| `ignored_pci_addresses` | string array | `[]`    | PCI addresses in `domain:bus:slot.function` form.                           |

Andromeda does not bind or unbind PCI drivers. Configure that lifecycle in libvirt or equivalent host tooling.

### Limits

- GPU exclusions affect native sessions only.
- Startup fails when no allowed GPU can initialize.
- Secondary GPUs must support the primary GPU's DMA-BUF formats and modifiers.
- Software rendering is incompatible with GPU exclusions.
- With exclusions, `WLR_BACKENDS` supports only `drm` and optional `libinput`.

## Environment

```toml
[environment]
ELECTRON_OZONE_PLATFORM_HINT = "auto"
SDL_VIDEODRIVER = "wayland"
```

These variables apply to Andromeda and commands started in its session. In a managed native session, they are also published to the systemd user manager for session services such as the Andromeda shell. Nested sessions do not modify the host session environment.

Names must match `[A-Za-z_][A-Za-z0-9_]*`, and values must be strings. Andromeda owns its display, input-emulation, and session variables, so this section cannot override `WAYLAND_DISPLAY`, `WAYLAND_SOCKET`, `DISPLAY`, `ANDROMEDA_SOCKET`, `LIBEI_SOCKET`, `XDG_CURRENT_DESKTOP`, `XDG_SESSION_DESKTOP`, or `XDG_SESSION_TYPE`.

Environment changes require an Andromeda restart. Fully quit and relaunch long-running applications that survived the restart.

Removing a key does not clear a value already published to the systemd user manager. Run `systemctl --user unset-environment NAME` to remove it immediately, or wait for the user manager to exit.

## Events

Run commands when the laptop lid closes or opens:

```toml
[events]
lid_close = "notify-send 'The laptop lid is closed!'"
lid_open = "notify-send 'The laptop lid is open!'"
```

Andromeda runs the command for the current lid state once during startup, after the compositor IPC socket is ready, then runs commands when that state changes. This also handles signing in while the lid is already closed or already open. If the system reports more than one lid switch, the combined state remains closed while any switch is closed. Device removal and re-addition during suspend do not repeat a command unless the combined state actually changed.

To take the laptop panel off the desktop while the lid is closed, use the panel's `lid_close` setting ([Closing the lid](outputs.md#closing-the-lid)), not an event command.

## Screencast

Target-changing screencast actions ask for confirmation the first time they are used during an active single-source share. Dismissing the panel cancels only the pending action, so invoking one again asks again. Approval lasts until the share ends.

```toml
[screencast]
disable_dynamic_confirmation = false
```

| Key                            | Type | Default | Description                                                                                                                                     |
| ------------------------------ | ---- | ------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `disable_dynamic_confirmation` | bool | `false` | Apply set and follow actions immediately without first confirming them. This can expose another window or output after an accidental key press. |

## Scratchpads

With no `[[scratchpad]]` entries, Andromeda provides one implicit scratchpad named `default`:

```toml
[keybinds]
"Mod+Shift+Space" = "window-move-to-scratchpad"
"Mod+Space" = "scratchpad-toggle"
```

To configure several scratchpads, give each one a unique name and include that name in its actions:

```toml
[[scratchpad]]
name = "terminal"

[[scratchpad]]
name = "music"

[keybinds]
"Mod+Space" = "scratchpad-toggle:terminal"
"Mod+M" = "scratchpad-toggle:music"
```

Defining a named scratchpad removes the implicit `default`. See [Scratchpads](scratchpad.md) for window assignment and behavior.

## Idle inhibition

Andromeda honors idle inhibitors only while their application surface is mapped and visible. Switching away from its workspace, hiding it in a scratchpad, disabling its output, or locking the session suspends the inhibitor until the surface becomes visible again.
