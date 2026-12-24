# Andromeda compositor

The Wayland compositor of the [Andromeda desktop](../README.md). It manages windows, workspaces, displays and input,
and draws the glass, blur, shadows and animations.

It is written in C++23 on [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) and `andromedafx`, our in-tree
hard fork of [SceneFX](https://github.com/wlrfx/scenefx).

## Features

- **Layouts:** scrolling, dwindle, master and [floating](docs/user/layout.md), with tab groups and [scratchpads](docs/user/scratchpad.md)
- **Displays:** workspaces per display, fractional scaling, [HDR, variable refresh rate and virtual outputs](docs/user/outputs.md)
- **Windows:** [window rules](docs/user/window-rules.md), edge snapping and an [overview](docs/user/workspaces-overview.md)
- **Input:** keyboard, touchpad gestures, touch, tablets and input methods
- **Configuration:** TOML that reloads live, and [IPC](docs/user/ipc.md)

## Use

Install the desktop with the [main instructions](../README.md#install). To configure the compositor by hand, start from
[`examples/config.toml`](examples/config.toml) and read the [user docs](docs/user/index.md).

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md) and [SCOPE.md](SCOPE.md). Report bugs in
[Issues](https://github.com/Andromeda-Desktop/desktop/issues).

## Origin and thanks

This compositor began from [Umbriel](https://github.com/noctalia-dev/umbriel), the Noctalia compositor, and still
contains its code. Thank you to its authors.

Thanks also to wlroots and SceneFX, which it is built on, and to [niri](https://github.com/YaLTeR/niri) and
[Hyprland](https://github.com/hyprwm/Hyprland), which inspired its scrolling layout and effects.

## License

GPL-3.0-or-later. The Noctalia MIT notice stays in [LICENSE](LICENSE). See [NOTICE](../NOTICE).
