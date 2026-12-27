# Andromeda shell

The desktop shell of the [Andromeda desktop](../README.md): everything on screen around your apps.

## What it includes

- Bar, dynamic island, dock and control center
- Launcher and search, notifications, clipboard history and on-screen displays
- Lock screen, login screen and first-run setup
- Settings, wallpapers, themes and Desktop Layouts
- Luau plugins, and IPC for scripts

It draws directly with Wayland and OpenGL ES, without Qt or GTK, and is built for the
[Andromeda compositor](../compositor/README.md).

## Use

Install the desktop with the [main instructions](../README.md#install). [`example.toml`](example.toml) lists the
configuration, and the user docs are in [`docs/user/`](docs/user/).

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md), [ARCHITECTURE.md](ARCHITECTURE.md) and [SCOPE.md](SCOPE.md). Report bugs in
[Issues](https://github.com/Andromeda-Desktop/desktop/issues).

## Origin

This shell began from [Noctalia](https://github.com/noctalia-dev/noctalia) and still contains its code. Thank you to
its authors. See [CREDITS.md](../CREDITS.md).

## License

GPL-3.0-or-later. The Noctalia MIT notice stays in [LICENSE](LICENSE). See [NOTICE](../NOTICE).
