# Agents and scripts

Andromeda can show its windows to an AI agent and run desktop actions for it. Any agent that speaks the [Model Context Protocol](https://modelcontextprotocol.io) works, with any model. Scripts can use the same actions from the command line.

This is off until you turn it on:

```sh
systemctl --user enable --now andromeda-agentd.socket
```

## You decide what it may use

An agent gets nothing until you answer. The first time it wants the desktop, a sheet asks where it may work:

| Choice           | What the agent gets                                        |
| ---------------- | ---------------------------------------------------------- |
| Its own desktop  | A hidden desktop with its own windows. It never sees yours |
| Windows you pick | Only the windows you choose                                |
| All windows      | Every window that is not marked private                    |

**Remember** keeps its own desktop as the answer for the program that runs the agent. Your own windows are asked for each time the agent starts.

While an agent has access, its symbol and time are in the clock's pill. Click them for a card that shows what it sees, with **Watch**, **Pause** and **Stop**. `Super+Ctrl+Esc` stops every agent at once, also while the screen is locked. **Resume** in the card lets one go on; a second press ends the hidden desktops with their apps.

While the screen is locked, an agent cannot read your windows. One with its own desktop goes on.

> This guards against mistakes, not against a hostile program: an agent runs as you, so apps it opens and commands it runs in its own terminal can change your files. Scripts and `andromeda act` are not asked about.

## Connect an agent

Agents start the server themselves, as `andromeda mcp`. Most take this entry in their MCP settings:

```json
{ "mcpServers": { "andromeda": { "command": "andromeda", "args": ["mcp"] } } }
```

For Claude Code:

```sh
claude mcp add --scope user andromeda -- andromeda mcp
```

The agent gets six tools:

| Tool          | Use                                                                                 |
| ------------- | ----------------------------------------------------------------------------------- |
| `use_desktop` | Ask you for access; the others need it                                              |
| `windows`     | List the open windows                                                               |
| `look`        | See a window, or only what changed since an earlier look, as text or small pictures |
| `input`       | Click, type, press keys, scroll and drag, and get back only what changed            |
| `actions`     | Find desktop actions by words                                                       |
| `act`         | Run one or more actions in order; stops at the first that fails                     |

`input` works only on the agent's own desktop, never in your windows. It takes several steps at once, such as a click, some text and `Return`, and stops at the first that fails or changes nothing. A click is refused when the window's size, menus or dialogs changed since the agent last looked, or when you paused it in between.

## Use it from a script

```sh
andromeda actions                                # what can be done
andromeda act workspace.switch --index 2         # run one action
andromeda state windows                          # read the state as JSON
```

Answers are JSON on standard output. Errors go to standard error, with one exit code for each kind: 2 invalid argument, 3 not found, 4 permission denied, 5 unavailable, 6 conflict, 7 cancelled.
