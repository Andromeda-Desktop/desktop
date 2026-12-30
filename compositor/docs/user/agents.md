# Agents and scripts

Andromeda can show its windows to an AI agent and run desktop actions for it. Any agent that speaks the [Model Context Protocol](https://modelcontextprotocol.io) works, with any model. Scripts can use the same actions from the command line.

This is off until you turn it on:

```sh
systemctl --user enable --now andromeda-agentd.socket
```

> An agent you connect can read every window that is not marked secure, and it runs as you. Andromeda does not ask before each action yet. Nothing can be read while the screen is locked.

## Connect an agent

Agents start the server themselves, as `andromeda mcp`. Most take this entry in their MCP settings:

```json
{ "mcpServers": { "andromeda": { "command": "andromeda", "args": ["mcp"] } } }
```

For Claude Code:

```sh
claude mcp add --scope user andromeda -- andromeda mcp
```

The agent gets four tools:

| Tool      | Use                                                                                       |
| --------- | ----------------------------------------------------------------------------------------- |
| `windows` | List the open windows                                                                     |
| `look`    | See a window, or only what changed since an earlier look, as text or small pictures       |
| `actions` | Find desktop actions by words                                                             |
| `act`     | Run one or more actions in order; stops at the first that fails                           |

An agent cannot click or type in a window yet.

## Use it from a script

```sh
andromeda actions                                # what can be done
andromeda act workspace.switch --index 2         # run one action
andromeda state windows                          # read the state as JSON
```

Answers are JSON on standard output. Errors go to standard error, with one exit code for each kind: 2 invalid argument, 3 not found, 4 permission denied, 5 unavailable, 6 conflict, 7 cancelled.
