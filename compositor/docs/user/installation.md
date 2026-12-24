# Installing Andromeda

## Install the desktop

Andromeda publishes signed `x86_64` packages for Arch Linux, Ubuntu 26.04, Debian testing/sid and Kali. One command detects your system, adds the Andromeda repository and installs the whole desktop, this compositor included:

```sh
curl -fsSL https://github.com/Andromeda-Desktop/desktop/releases/latest/download/install.sh | bash
```

To read the script before you run it, download it with `curl -fsSLO` and run `bash install.sh`. The [main README](../../../README.md#install) covers updates and the separate apps.

There is no Andromeda package for Fedora, openSUSE, Guix or NixOS. Packages for Noctalia or Umbriel are other projects.

## Manual build

Manual installations have no automatic upgrade path. Prefer the packages above when they cover your system.

AndromedaFX builds as part of the source tree. No separate SceneFX package is needed.

Install a C++23 compiler, Meson, Ninja, `just`, `pkg-config`, `wayland-scanner`, and the development packages listed in [`PACKAGING.md`](../../PACKAGING.md#dependencies). Then clone the repository, and build and install the compositor:

```sh
git clone https://github.com/Andromeda-Desktop/desktop.git
cd desktop/compositor
just configure release /usr/local
just release
sudo meson install -C build-release --no-rebuild
```

The release binary is written to `build-release/andromeda`. `just debug` builds the debug binary at `build-debug/andromeda`.

libxkbcommon 1.10.0 or newer is required at build time and runtime. Its pkg-config name is `xkbcommon`; Andromeda uses its server-side modifier API to preserve keyboard locks and latches.

X11 window shapes require the `xcb-shape` library from libxcb. Debian and Ubuntu need `libxcb-shape0-dev` for building and `libxcb-shape0` at runtime. On openSUSE, `libxcb-devel` provides the build files and `libxcb-shape0` provides the runtime library. Arch, Fedora, Alpine, Nix, Guix, and Void bundle the shape library with libxcb.

`jemalloc` is optional and recommended on glibc. Meson's default `-Djemalloc=auto` uses it when the development package is installed. Use `-Djemalloc=enabled` or `-Djemalloc=disabled` to force the choice. The `auto` setting skips it on non-glibc systems.

The default installation prefix is `/usr/local`. Meson stores the prefix when the build directory is configured. To install under your home directory, configure that prefix explicitly before building, including when reusing an existing build directory:

```sh
just configure release "$HOME/.local"
just release
just install
```

An existing build directory keeps its stored prefix. For a fresh directory, the automatic configure call in `just release` and `just install` does not forward a `prefix=...` override. Use `just configure` to set or change the path, and check the stored `prefix` with `meson configure build-release` before installing. The system-wide example builds as your user and uses elevated permissions only for installation.

For a user-local installation, ensure `$HOME/.local/bin` is on `PATH` in your login profile. On systemd systems, the installed units under `$HOME/.local/lib/systemd/user` also need to be linked into the user manager's search path before starting a native session:

```sh
systemctl --user link \
  "$HOME/.local/lib/systemd/user/andromeda.service" \
  "$HOME/.local/lib/systemd/user/andromeda-session.target" \
  "$HOME/.local/lib/systemd/user/andromeda-shutdown.target"
systemctl --user daemon-reload
```

A user-local install places the session entry under `$HOME/.local/share/wayland-sessions`. Display-manager search paths vary, so the session may need additional display-manager configuration to appear in its menu. You can start it from a TTY with `start-andromeda` after the setup above.

For unit tests, the headless compositor harness, and contributor checks, see [Development Commands](../../CONTRIBUTING.md#development-commands).

## Starting Andromeda

Installed display-manager sessions start Andromeda through `start-andromeda`. Select Andromeda from your display manager, or start it from a TTY:

```sh
start-andromeda
```

The launcher loads the login profile for supported shells such as bash, zsh, and fish. Environment variables from that profile, including `PATH`, are available to Andromeda and applications started in the session. Interactive shell files such as `~/.zshrc` are not loaded. In a systemd-managed session, the launcher imports the login environment into the user manager before starting Andromeda. Login-profile values take precedence over values with the same names from `environment.d`; variables found only in the user manager remain available. The direct fallback inherits the same login environment without importing it.

In a managed native session, Andromeda places startup, autostart, event, and `spawn:` commands in scopes bound to the compositor service, so they are cleaned up when the session ends. This requires systemd 254 or newer.

The compositor service queues the graphical session targets at startup and reports readiness only after its display and IPC sockets are available and its session environment has been published to systemd and D-Bus. Services ordered after `graphical-session.target`, including desktop portals, wait for that readiness notification. Configured startup commands also wait for the environment import to finish.

Run `andromeda` directly only for a nested development session or an explicitly unmanaged launch.

## Screen sharing

Screen sharing in Discord, browsers, and other portal-aware applications needs [`xdg-desktop-portal-andromeda`](../../../portal/README.md). The desktop packages install it.

On rotated or flipped outputs, the shared cursor may appear offset because of a wlroots 0.20.2 cursor metadata issue.

### Picker missing after login

Start the session through `start-andromeda` and install the matching `andromeda.service` alongside the compositor binary. The packaged service uses `Type=notify` to hold the graphical session targets until Andromeda is ready; portal services with `After=graphical-session.target` then inherit the published session environment. No portal service override is required for this startup ordering.

If the picker is still missing, inspect the service and portal logs:

```sh
systemctl --user cat andromeda.service
journalctl --user -b \
  -u xdg-desktop-portal.service \
  -u xdg-desktop-portal-andromeda.service \
  -u xdg-desktop-portal-gtk.service \
  --no-pager
```

A portal that was already running before the session startup transaction can retain an earlier environment. Andromeda does not automatically restart portal services. Nested and unmanaged launches do not provide the packaged service's readiness ordering.

## Logs

Andromeda writes its main log to `$XDG_CACHE_HOME/andromeda/andromeda.log`. If `XDG_CACHE_HOME` is unset, the fallback path is `~/.cache/andromeda/andromeda.log`. The previous file is retained as `andromeda.log.1` when the current log reaches 1 MiB.

Messages from wlroots appear with the `[wlr]` tag at info level and above. To include wlroots debug output when reporting a rendering or display problem, start Andromeda with `ANDROMEDA_WLR_DEBUG=1` set in its environment.

When standard output or standard error is connected to a TTY, raw writes from Andromeda and its child processes are redirected to `$XDG_CACHE_HOME/andromeda/andromeda-stderr.log`, or `~/.cache/andromeda/andromeda-stderr.log` when `XDG_CACHE_HOME` is unset.

## Login screen (greeter mode)

`andromeda --greeter -s <greeter command>` runs a login screen session. The desktop packages set this up with greetd and the shell's own login screen, through this wrapper:

```toml
[default_session]
command = "/usr/lib/andromeda/andromeda-greeter-session"
```

In greeter mode Andromeda:

- runs only the `-s` client and exits when it exits;
- opens each window of that client fullscreen, one per output;
- reads `-c` (default `/etc/andromeda/greeter.toml`) for outputs, input, keyboard and cursor, and runs no `autostart`;
- opens no IPC socket and runs no keybinds, wheel binds or touchpad gestures of its own; VT switching still works;
- hides screen capture, clipboard managers, virtual input, input capture, window lists, output management, gamma and
  power control, and the private output protocol from every client; the private settings protocol is read-only.
