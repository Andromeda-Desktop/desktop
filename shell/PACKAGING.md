# Packaging the Andromeda shell

Notes for distribution packagers. To install the desktop, see the [main README](../README.md#install).

## Official packages

Andromeda publishes signed `x86_64` packages for Arch Linux, Ubuntu 26.04, Debian testing/sid and Kali with each [release](https://github.com/Andromeda-Desktop/desktop/releases). Their recipes are the reference for any other package:

- Arch: [`pkg/PKGBUILD`](../pkg/PKGBUILD)
- Debian, Ubuntu and Kali: [`debian/`](../debian)

The shell is one part of the desktop. Package it together with the [compositor](../compositor/PACKAGING.md), the [portal](../portal/README.md) and `andromeda-system`.

## Identity

|                 |                                                                                                          |
| --------------- | -------------------------------------------------------------------------------------------------------- |
| Name            | `andromeda-shell`                                                                                        |
| Description     | Andromeda desktop shell                                                                                  |
| Homepage        | <https://github.com/Andromeda-Desktop/desktop>                                                           |
| License         | GPL-3.0-or-later. Ship [LICENSE](LICENSE) (it holds the Noctalia MIT notice) and [NOTICE](../NOTICE)      |
| Version         | [`VERSION`](VERSION), read by Meson `project(... version: files('VERSION'))`                             |
| Binary          | `andromeda-shell`                                                                                        |
| Icon            | `dev.andromeda.Settings` (`share/icons/hicolor/scalable/apps/dev.andromeda.Settings.svg`)                |

Only the latest release is maintained. Package tagged releases, unless you maintain a `-git` package on purpose.

## Build

- Build system: [Meson](https://mesonbuild.com/) and Ninja, with a C++23 compiler. The [`justfile`](justfile) is convenience only; packaging can call Meson directly.
- Build from the whole repository: `andromeda-ui` and `andromeda-services` are subprojects that live beside `shell/`.
- Recommended: `meson setup build --buildtype=release`, then compile and install.
- Do **not** enable `-Dnative_optimizations=true` for distribution packages: the output is tied to the build machine's CPU.
- Tests: `-Dtests=disabled` (or leave `auto`, which skips tests for release).
- `jemalloc`: recommended on glibc; `-Djemalloc=auto|enabled|disabled`. Only used on glibc builds.

The prefix, data and library directories are baked into the binary. Install with the same prefix you configured.

### Installed layout

The main files are:

```text
<prefix>/bin/andromeda-shell
<prefix>/bin/andromeda-askpass
<prefix>/<libdir>/noctalia/andromeda-shell.so
<prefix>/<libdir>/noctalia/andromeda-greeter.so
<prefix>/share/noctalia/assets/...
<prefix>/share/applications/dev.andromeda.*.desktop
<prefix>/share/icons/hicolor/scalable/apps/dev.andromeda.Settings.svg
<prefix>/share/xdg-desktop-portal/portals/andromeda-shell.portal
<prefix>/share/dbus-1/services/org.freedesktop.impl.portal.desktop.andromeda.shell.service
```

The `noctalia` folder names are kept for compatibility. The `assets/` tree is **required at runtime**: without it, fonts, translations, templates, glyphs and sounds break.

Meson installs no systemd units or PAM files. The official packages add them from [`session/`](../session); copy that list from the PKGBUILD.

### Runtime asset lookup

The shell looks for its assets in this order:

1. `ANDROMEDA_ASSETS_DIR`, or the old name `NOCTALIA_ASSETS_DIR` (a warning is logged if it is set but invalid)
2. `assets/` next to the executable
3. `Resources/assets/` one level above the executable
4. `assets/` one level above the executable
5. `../<datadir>/noctalia/assets` relative to the executable, when the configured Meson `datadir` is relative
6. `../share/noctalia/assets` relative to the executable
7. the compiled install path (`<prefix>/<datadir>/noctalia/assets`)

A candidate is accepted only if it contains `emoji.json`, `fonts/noctalia-tabler.ttf` and `translations/en.json`. If none qualifies, the shell logs a warning and uses the compiled install path.

### Shell completions

Completion files are not shipped. Generate them from the built binary and install them in the distribution's completion directories:

```text
andromeda-shell completions bash  → share/bash-completion/completions/andromeda-shell
andromeda-shell completions zsh   → share/zsh/site-functions/_andromeda-shell
andromeda-shell completions fish  → share/fish/vendor_completions.d/andromeda-shell.fish
```

This is a packaging step and not a Meson install rule, because running the target binary during installation would break cross-compilation.

## Dependencies

No Qt or GTK. The UI is Wayland and OpenGL ES (EGL/GLES, or `libepoxy` when separate EGL/GLES packages are missing).

### Build-time

The canonical list is the `dependency(...)` and header checks in [`meson.build`](meson.build). [BUILDING.md](BUILDING.md) has install lines for common distributions.

- **stb** must provide `stb/stb_image_resize2.h` and `stb/stb_image_write.h`. Older packages that only ship `stb_image_resize` are not enough.
- **WirePlumber 0.5** is required (`wireplumber-0.5` in pkg-config).

### Vendored

Luau and Material Color Utilities are in `third_party/`; fzy and Wuffs are in `../andromeda-ui/third_party/`. Each carries its own license file.

### Runtime

| Dependency                              | Role                                                                                                      |
| --------------------------------------- | --------------------------------------------------------------------------------------------------------- |
| `andromeda-system`                      | System service the shell uses for power profiles and other system settings                                |
| PipeWire **daemon** and WirePlumber 0.5 | Audio, volume display, privacy indicators and spectrum. The libraries alone are not enough                |
| PAM                                     | Lock screen and login screen authentication                                                               |
| Fontconfig and fonts                    | Text rendering                                                                                            |
| `git`                                   | Plugin sources and plugin updates                                                                         |
| `ddcutil`                               | Optional: external monitor brightness                                                                     |
| Secret Service provider                 | Optional but recommended: storing credentials (GNOME Keyring, KWallet, KeePassXC)                         |
| `libheif` (`libheif.so.1`)              | Optional but recommended: HEIC, HEIF and AVIF images. Loaded with `dlopen`, so declare it as a weak dependency |

## Session

The official packages start the shell as the systemd user service `andromeda-shell.service`. `andromeda-shell --daemon` starts it by hand, and `andromeda-shell msg ...` controls a running shell.

The shell provides `org.freedesktop.Notifications` and `org.kde.StatusNotifierWatcher` (the system tray host). Do not run another notification daemon or tray host beside it.

It is built for the [Andromeda compositor](../compositor/README.md). Other compositors are not supported.

## User data paths

| Kind   | Default                                                                                            |
| ------ | -------------------------------------------------------------------------------------------------- |
| Config | `$XDG_CONFIG_HOME/andromeda/shell` (`~/.config/andromeda/shell`), e.g. `config.toml`               |
| State  | `$XDG_STATE_HOME/andromeda/shell` (`~/.local/state/andromeda/shell`), e.g. `settings.toml`, caches |
| Data   | `$XDG_DATA_HOME/andromeda/shell` (`~/.local/share/andromeda/shell`)                                |
| Logs   | `$XDG_CACHE_HOME/andromeda/shell` (`~/.cache/andromeda/shell`)                                     |

Override bases with `ANDROMEDA_CONFIG_HOME`, `ANDROMEDA_STATE_HOME`, `ANDROMEDA_DATA_HOME`, or their old `NOCTALIA_` names (each still appends `/andromeda/shell`).

## Contact

Report packaging problems in [Issues](https://github.com/Andromeda-Desktop/desktop/issues).
