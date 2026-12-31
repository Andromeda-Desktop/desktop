# Andromeda

Andromeda is a Wayland compositor with scrolling, dwindle, master, and floating layouts, independent workspaces per monitor, and configurable visual effects. It works on its own or with [Noctalia](https://docs.noctalia.dev/noctalia/), a desktop shell designed to integrate with Andromeda.

> Andromeda is young and actively evolving. Configuration and behavior may change between releases, and you may encounter rough edges.

## Start here

1. [Install Andromeda](installation.md).
2. [Copy and edit the starting configuration](configuration.md#starting-configuration).
3. Configure your [outputs](outputs.md), [input devices](input.md), and [keybinds](keybinds.md).
4. Choose a [layout](layout.md) and [workspace model](workspaces.md).
5. Use [window rules](window-rules.md) for application-specific behavior.

Andromeda reloads most configuration changes when you save the file. Errors and warnings appear on screen, and `andromeda config validate` can check a configuration without a running session.

## Features

- [Scrolling, dwindle, master, and floating layouts](layout.md) with per-workspace selection
- [Floating workspaces](layout.md#floating-layout) with automatic placement, cascading, and edge and corner snapping
- Optional [title bars](appearance.md#title-bar) with close and maximize controls, plus modifier-free moving and resizing
- Independent workspaces and configuration per output
- Floating, pinned, fullscreen, and [scratchpad](scratchpad.md) windows
- Configurable keybinds, gestures, window rules, blur, shadows, animations, and [effects](effects.md)
- X11 application support through Xwayland
- Local [IPC](ipc.md) for scripts, panels, and runtime inspection
- [AI agents and scripts](agents.md) that see windows and run desktop actions
- [Proxies](proxy.md) that turn on by themselves on an office or school network

## Help and contributing

Bug reports are welcome. Feature requests are considered against the project's [scope statement](https://github.com/noctalia-dev/andromeda/blob/main/SCOPE.md). For general help and design discussion, join the community on [Discord](https://discord.noctalia.dev).
