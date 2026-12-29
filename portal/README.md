# xdg-desktop-portal-andromeda

The [xdg-desktop-portal](https://github.com/flatpak/xdg-desktop-portal) backend of the
[Andromeda desktop](../README.md). It lets apps share the screen, take screenshots and offer remote control.

It began from [xdg-desktop-portal-umbriel](https://github.com/noctalia-dev/xdg-desktop-portal-umbriel) by the Noctalia
team and still contains its code. Thank you to its authors.

## Supported interfaces

- `org.freedesktop.impl.portal.ScreenCast`
- `org.freedesktop.impl.portal.Screenshot`
- `org.freedesktop.impl.portal.RemoteDesktop`
- `org.freedesktop.impl.portal.Clipboard`

## Building

Requires Meson >= 1.3 and a C++23 compiler.

### Dependencies

- sdbus-c++ >= 2.0
- libpipewire-0.3
- wayland-client
- wayland-protocols >= 1.39
- libdrm
- gbm
- cairo
- tomlplusplus
- nlohmann_json
- libei >= 1.3
- xkbcommon
- GIO (gio-unix-2.0)

### With just

```sh
just configure
just build
```

Modes: `debug` (default), `release`, `asan`.

```sh
just build release
just install        # release build + sudo meson install
just uninstall      # remove files installed by just install
```

### Manual

```sh
meson setup build
meson compile -C build
sudo meson install -C build
```

### Nix

```sh
nix build
```

A dev shell is also available via `nix develop`.

## Share picker

The picker is an Andromeda window that shows previews of your screens and windows. It is built with `andromeda-app-kit`.

## Configuration

The config file lives at `$XDG_CONFIG_HOME/xdg-desktop-portal-andromeda/config.toml` (or the system-installed default).

```toml
[screencast]
chooser_cmd = "/usr/local/libexec/andromeda-share-picker"
max_fps = 0

[screenshot]
cmd = ""
color_pick_cmd = ""
```

## Screencast cursor modes

Applications can request hidden, embedded, or metadata cursors for a screencast. Metadata cursors are published through PipeWire when version 1.4.8 or newer is available. If cursor metadata is unavailable, the cursor remains hidden so that a metadata request never burns it into the captured pixels.

## Changeable screencast targets

Every share with exactly one selected screen or window can be changed later with Andromeda actions. The selected source
starts sharing immediately. Shares containing several selected sources remain fixed because one target action cannot
unambiguously identify which stream to replace.

The first set or follow action while a changeable share is active opens a confirmation panel in Andromeda. Dismissing
the panel cancels that action and asks again the next time. After confirmation, later target changes are immediate
until the share ends. This protection can be disabled with Andromeda's
`screencast.disable_dynamic_confirmation` setting. Following lasts only for the active portal session. Window
following can expose any application you focus, so use it only when every window you may visit is safe to share.

Configure any of these Andromeda actions as keybinds or event actions:

- `screencast-set-window` selects the focused window and switches to manual mode.
- `screencast-set-window:<window-id>` selects a window by its IPC identifier and switches to manual mode.
- `screencast-set-output` selects the focused output and switches to manual mode.
- `screencast-set-output:<output>` selects a named output and switches to manual mode.
- `screencast-follow-window` follows the focused window.
- `screencast-follow-output` follows the focused output.
- `screencast-follow-stop` stops following while keeping the current target.
- `screencast-clear` stops following and pauses the stream.

Selecting another target replaces only the Wayland capture source. The PipeWire node remains the same, so
applications keep the original share without opening another chooser. Window and output targets are interchangeable
on that stream. Applications can restore the selected source without reopening the chooser, and a restored
single-source stream remains changeable. Immediate follow-up sessions from the same application reuse the mode and
target from the completed request,
including when that short-lived request closes during handoff. The grant expires two seconds after the user chose, however many follow-ups there are, and is invalidated
when the target changes or clears. Another application, an unrelated later share, or a follow-up whose source has
closed still requires a fresh picker choice, also while an earlier share of the same application runs.

The Andromeda shell records the screen or window that you choose in its own capture interface. It asks this portal
directly and names the source, so no picker opens, and the actions above don't move its recording to another target. The
portal accepts the shell only for ScreenCast. Every other call must come from the xdg-desktop-portal frontend.

## License

GPL-3.0-or-later; the upstream Noctalia MIT notice stays in [LICENSE](LICENSE). See [NOTICE](../NOTICE).
