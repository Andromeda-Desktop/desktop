# Agents and scripts

Andromeda can show its windows to an AI agent and run desktop actions for it. Any agent that speaks the [Model Context Protocol](https://modelcontextprotocol.io) works, with any model. Scripts can use the same actions from the command line.

Nothing runs until an agent or a script connects. To turn this off for good:

```sh
systemctl --user mask --now andromeda-agentd.socket andromeda-agentd.service
```

## You decide what it may use

An agent cannot see into a window, click or type until you answer. The first time it wants the desktop, a sheet asks where it may work:

| Choice           | What the agent gets                                        |
| ---------------- | ---------------------------------------------------------- |
| Its own desktop  | A hidden desktop with its own windows. It never sees yours |
| Windows you pick | Only the windows you choose                                |
| All windows      | Every window, except private ones and password managers    |

A password manager, such as KeePassXC or Bitwarden, is never offered and never shown, whatever you choose. A password page in a browser is part of that browser's window, so do not share the browser while one is open.

**Remember** keeps its own desktop as the answer for the program that runs the agent. Your own windows are asked for each time the agent starts. To be asked again, press **Ask Again** beside the program in **Settings › Agents**.

While an agent has access, its symbol and time are in the clock's pill. Click them for a card that shows what it sees, with **Watch**, **Pause** and **Stop**. `Super+Ctrl+Esc` stops every agent at once, also while the screen is locked. **Resume** in the card lets one go on; a second press ends the hidden desktops with their apps.

When an agent with its own desktop is stuck, such as at a sign-in page, press **Watch**, then **Take Over**. Its desktop opens in a window beside yours, and your pointer and keys work in it. `Ctrl+V` pastes what you copied; until you press it, that desktop does not get your copied text, so **Paste** in a menu there does not have it. The agent waits: it gets no pictures, and what you do is not in its history. **Hand Back**, or closing the window, lets it go on. An input method for Chinese, Japanese or Korean does not work in that window.

While the screen is locked, an agent cannot read your windows. One with its own desktop goes on, unless you turn on **Stop while the screen is locked** in **Settings › Agents**. It is then paused, and you resume it after you unlock.

To refuse every agent without a question, turn off **Agents may ask to use this desktop** there. This also stops the agents at work.

> This guards against mistakes, not against a hostile program: an agent runs as you, so apps it opens and commands it runs in its own terminal can change your files. Scripts and `andromeda act` are not asked about: they can list, focus, move and close windows and switch workspaces, but not see into a window, click or type.

## See what an agent did

**Settings › Agents** lists every agent of the last seven days with the apps it used. Open one to see its steps, in order, with a small picture of the window before and after each. The list is only on this computer, and **Delete All** removes it at once.

- Text that the agent typed is kept as a number of characters. A picture can still show it, as can a window's title.
- The first 500 steps of an agent are kept, with at most 200 pictures.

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

`input` takes several steps at once, such as a click, some text and `Return`, and stops at the first that fails or changes nothing. A click is refused when the window's size, menus or dialogs changed since the agent last looked, or when you paused it in between.

In your windows the agent works beside you:

- Each window it may use has a thin edge in your accent colour. The edge is strong where the agent works, and its own pointer shows there with its name. Screenshots, recordings and the agent's own pictures leave both out.
- You keep the focus, the pointer and the clipboard. The agent has its own clipboard, so it can neither read nor replace yours.
- You come first. When you go to an app, the agent leaves it at once, and it cannot type in an app that you are in. All X11 apps count as one app here.
- While your pointer rests over a window, the agent can click in it but not drag.
- A dialog that a shared window opens is shared too. It never takes your focus.
- A window may be covered or on another workspace.

Some things do not work yet: drag and drop between places in your windows (sliders and text selection do), and menus of X11 apps with the mouse (their keys do). When you copied something over 64 MB in an app, the agent cannot work in that app until you copy something else.

## Use it from a script

```sh
andromeda actions                                # what can be done
andromeda act workspace.switch --index 2         # run one action
andromeda state windows                          # read the state as JSON
```

Answers are JSON on standard output. Errors go to standard error, with one exit code for each kind: 2 invalid argument, 3 not found, 4 permission denied, 5 unavailable, 6 conflict, 7 cancelled.
