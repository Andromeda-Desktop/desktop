# andromeda-ptyd protocol

The contract between `andromeda-ptyd` and its clients: the Terminal window, the workspace watcher, and viewers such
as linkd. The code in `../ptyd-proto/src/proto.rs` and `../ptyd-proto/src/frame.rs` (crate andromeda-ptyd-proto) is the source; this file must match it.

## Transport

- Unix stream socket `$XDG_RUNTIME_DIR/andromeda/ptyd-1.sock`, mode 0600 (`$ANDROMEDA_PTYD_SOCKET` overrides it). On
  macOS the folder is the per-user temporary folder (`confstr(_CS_DARWIN_USER_TEMP_DIR)`) instead of `$XDG_RUNTIME_DIR`,
  and a client that finds no socket starts the app's bundled `andromeda-ptyd --socket PATH --launch TERMINAL`.
- Frame: `u32` length (type byte + payload), `u8` type, payload. Length 0 or over 64 MiB (`MAX_FRAME`) is an error.
- Integers are little-endian. `f32` is its IEEE bits as `u32`. `str` and `bytes` are a `u32` length and the bytes;
  a `str` must be UTF-8. `strs` and other lists are a `u32` count and the items.
- `size` is four `u16`: cols, rows, xpixel, ypixel.
- A malformed frame or a string that is not UTF-8 ends the connection.
- Client and holder tags share one number space.

## Versions

- The holder speaks `MIN_VERSION..=VERSION` (2..=3). `Hello {version}` gives the client's highest version; the holder
  answers `Version {version, min}` with its own range and uses `min(client, holder)` with that client.
- A client that never sends `Hello` counts as version 2. A holder older than `Hello` (version 1) hangs up on it.
  A `Hello` below `min` ends the connection. A client whose version is below the holder's `min` must not use it.
- A `Version` without `min` comes from a holder before 3: read `min` as `version`.
- The holder sends a client only the messages of its version: `SizeChanged` and `CommandDone` go to version 3 and up,
  and a `Workspaces` session carries its status only for version 3 and up. Messages after `Version` use the
  lower of the client's `Hello` version and `Version`'s `version`.
- A client must skip a holder message whose tag it does not know. An incompatible format gets a new socket name
  (`ptyd-<n>.sock`).

## Clients

- The window (fd client) gets the pty master by SCM_RIGHTS in `Spawned` or `Attached`. It writes input on that fd
  and sends `Snapshot` when the holder asks with `WantSnapshot`: after 4 MiB of output, and after 256 KiB or more
  once the session gave no output for 10 s. A version 2 window sets the size on the fd itself.
- With version 3 only the holder sets the pty size. The window sends `TakeSize` with its size after each resize,
  and after a `SizeChanged` with owner `Window` and a size other than its own. The window's take always applies:
  it takes the size back from a viewer (the window sends it on its own key, click, paste or resize). The holder records each size at its output offset, so
  viewers reflow at the same byte.
- A viewer (`View`) gets no fd and no raw bytes. It gets screen frames, sends input as events, and reads scrollback
  with `History`. A viewer can start a session with `SpawnView` (a phone tab) and end one with `Close`.
- While no window holds a viewed session, the holder's screen engine encodes a snapshot each time the tail reaches
  its cap, so the child does not stop there. That snapshot has no images and at most 10 MB of scrollback; until the
  tail is full, the window's last snapshot stays. With no window and no viewer, the child stops at the tail cap until
  a client comes.
- A watcher (`Watch`) gets `Workspaces` now and after each change, and `CommandDone` (version 3) when a command ends.
  The holder drops a watcher whose queue is full; it reconnects and gets a new table.

## Viewer flow

0. `SpawnView {req, size, cwd, argv, env}` starts a session at `size` with no window. The holder answers
   `SpawnedView {req, id}` (no fd), then step 1 follows as after `View`; or `SpawnFailed {req, message}`. The
   session runs detached: it keeps running when the viewer leaves, and a window can `Attach` it. When the first
   view fails, the holder hangs up the new session. An empty `argv` or `env` takes the default launch: the holder
   runs `<--launch> default-launch` off its loop (5 s, at most 4 at once). It prints NUL-ended items `argv <item>`,
   `shell-env <NAME=value>` and `env <NAME=value>`. An empty `env` takes the `env` items; an empty `argv` takes the
   shell argv and adds the `shell-env` items. A holder with no `--launch`, a failed helper or a fifth request gets
   `SpawnFailed`.
1. `View {id}`. The holder answers `Viewing {id, size, owner}`, or `ViewFailed {id}` when the session has no live
   pty. `ViewFailed` can also come after `Viewing` when the session's screen engine fails; the view ends then.
2. Frames: the holder sends `Frame {id, seq, base, ...}`. `base` 0 means every row; else the rows that changed since
   frame `base`. At most one frame is in flight per viewer: the next one comes after `FrameAck {id, seq}`. A slow
   viewer gets fewer, newer frames, never a backlog.
3. Input: `Input` (raw bytes), `Key`, `Mouse` and `Paste` reach the pty in the order the holder got them, with the
   window's input in arrival order. The holder encodes `Key`, `Mouse` and `Paste` with the modes of the screen the
   viewer sees. An unsafe `Paste` without `force` gets `PasteUnsafe {id}` and sends nothing. When the screen engine
   stops, the waiting input is dropped and each sender gets `InputDropped {id, len}`.
4. `History {id, from, count}` returns at most 1000 scrollback rows (row 0 is the oldest). One read per client
   waits; a newer request replaces it.
5. `TakeSize {id, size}` makes the viewer the size owner and resizes the pty. All clients of the session get
   `SizeChanged {id, size, owner}`. The size goes back to the window when the owning viewer leaves or sends
   `ReleaseSize {id}` (from any other client it does nothing); the window then sends its own size.
6. Ended commands: `Commands {id, list}` holds the session's kept commands (the last 100) after `View`, then each
   new one, each once, at most once per frame round; acks do not hold them back. `n` counts the session's ended
   commands from 1. `prompt` is the stream offset of the OSC 133 A of the prompt the command was typed at (none
   when no A came since the last command); a frame or History line whose `command` equals it is that prompt's
   row. A row names the newest prompt drawn on it (a repaint replaces the name). A prompt row with no entry is an
   empty prompt or the running command (`Workspaces` shows Running). An entry has no row when its row is gone
   (trimmed), drawn in the alternate screen, or older than the viewer's screen engine. A viewer whose queue is
   full gets its commands in a later round.
7. At the end of the session the viewer gets its last commands and a last full frame, then `Exited {id, status}`. `Unview {id}` or a
   closed connection ends the view.

## Agent chat

An agent adapter (andromeda-term-hook for Claude Code) runs inside a session and posts what the agent does:
`AgentPost {id, post}`. The holder takes a post only when the first process with a controlling terminal, from the
poster up its parents, is on the session's pty; it answers every post with `Posted`, taken or not, so a poster's
next post on any connection lands after it. An `Ask` then gets `AskAnswer` or `AskDone`.

- Posts: `User` (the prompt), `Text {key, delta, done}` (agent text; deltas with one key join one item), `ToolStart
  {key, tool, object}`, `ToolEnd {key, ok, duration_ms}`, `Ask {tool, object, detail, choices}`, `TurnEnd`.
- An `Ask` binds to the newest running tool with the same tool and object. The asker waits on its connection for
  `AskAnswer {choice}` (a viewer picked it) or `AskDone` (the ask ended otherwise; refused asks get it at once).
- Ask states: `Open`, then `Answered(choice)` or `Elsewhere`, both final. A viewer's `AnswerAsk {id, n, choice}`
  counts only while the ask is open and `choice` is in range. The ask ends `Elsewhere` on its tool's `ToolEnd`, a
  `User` or `TurnEnd` post, the asker hanging up (claude kills the hook when the terminal answers No), the session
  ending, or when it drops out of the kept items.
- Viewers get `Chat {id, items}` after `View` with every kept item, then the items that changed, at most once per
  frame round (paced as `Commands`; at the session's end every viewer gets the last state). An item whose `n` the
  viewer has replaces it.
- Caps: text, object and detail 64 KiB; key, tool and each choice 1 KiB; 16 choices. The holder keeps at most 500
  items and 4 MiB, older first out. An asker has one open ask: a new `Ask` from it ends the older one.

## Commands

The shell marks commands with OSC 133: `C` starts one, `D[;code]` ends it. `Workspaces` shows each session's last
state (`None`, `Running`, `Done(code)`). A `D` after a `C` sends `CommandDone {id, exit, duration_ms}` to version 3
watchers; the time runs from when the holder read the last `C`. A `C` while a command runs (a nested shell)
restarts the time, so a `D` reports the command since the last `C`, and a `D` with no running command reports
nothing. Each child gets `ANDROMEDA_TERM_SESSION=<id>`.

## Program status

A program reports its state with OSC 7501 (spec rev 0.4: mitchellh.com/writing/program-status-osc7501). The holder
reads it from the output with or without a client, by the rules of ghostty 1.0.1's parser, and keeps only the root
record (no `id`): a report replaces it, `state=clear` removes it. A report with an `id` changes nothing. A new
prompt (OSC 133 `A`) removes `idle`, `working` and `blocked`; `done` and `error` stay. RIS removes the record.
`Workspaces` shows the root record; status changes send a table at most every 100 ms. The holder answers a `?` query on the pty with the
same terminator; the window must not answer it.

## Client messages

| Tag | Name | Payload | Since |
|---|---|---|---|
| 1 | Spawn | u32 req, size, str cwd, strs argv, strs env | 1 |
| 2 | Attach | u64 id | 1 |
| 3 | Snapshot | u64 id, u64 offset, bytes blob: the terminal state after every byte before `offset` | 1 |
| 4 | Close | u64 id: the holder hangs up the child; from a viewer (since 3) the window gets `Exited` | 1 |
| 5 | List | (empty): the holder answers `Orphans` | 1 |
| 6 | Watch | (empty) | 2 |
| 7 | PutWorkspace | u32 req, u64 id (0: new), str name, str root, str symbol | 2 |
| 8 | CloseWorkspace | u64 id: hangs up its sessions and forgets it | 2 |
| 9 | SetWorkspace | u64 id, u64 workspace (0: none) | 2 |
| 20 | Detach | u64 id: the session runs on with no client and is not relaunched | 2 |
| 21 | Hello | u32 version (empty payload: 2) | 2 |
| 23 | View | u64 id | 3 |
| 24 | Unview | u64 id | 3 |
| 25 | Input | u64 id, bytes (at most 1 MiB, `MAX_INPUT`) | 3 |
| 26 | TakeSize | u64 id, size | 3 |
| 31 | FrameAck | u64 id, u64 seq | 3 |
| 33 | History | u64 id, u64 from, u32 count | 3 |
| 34 | Key | u64 id, u16 key, u16 mods, u8 action, str text | 3 |
| 35 | Mouse | u64 id, u8 action, u8 button, u16 mods, f32 x, f32 y | 3 |
| 36 | Paste | u64 id, bytes text, u8 force | 3 |
| 41 | SpawnView | as Spawn | 3 |
| 43 | AgentPost | u64 id, post | 3 |
| 46 | AnswerAsk | u64 id, u64 n, u32 choice | 3 |

- Key: `key` is a libghostty-vt 1.0.1 `GhosttyKey` (W3C code numbering), `mods` its `GhosttyMods` bits; `action`
  0 release, 1 press, 2 repeat; `text` the unmodified character, empty for keys without one. An unknown key or
  action is dropped.
- Mouse: `x`, `y` in cells, fractions allowed, clamped to the grid; `action` 0 press, 1 release, 2 motion; `button`
  0 none, 1 left, 2 right, 3 middle, 4-11 the rest (4 and 5: wheel). Sent only while the program tracks the mouse.
  Motion inside the last reported cell sends nothing.
- Paste: at most 1 MiB. Text with a newline or an end-of-paste sequence is unsafe.

## Holder messages

| Tag | Name | Payload | Since |
|---|---|---|---|
| 10 | Spawned | u32 req, u64 id; carries the pty master fd | 1 |
| 11 | SpawnFailed | u32 req, str message | 1 |
| 12 | Attached | u64 id, u64 offset, bytes snapshot, bytes tail; carries the pty master fd | 1 |
| 13 | AttachFailed | u64 id | 1 |
| 14 | Output | u64 id, u64 offset, bytes | 1 |
| 15 | WantSnapshot | u64 id | 1 |
| 16 | Exited | u64 id, i32 status (raw wait status) | 1 |
| 17 | Orphans | list of u64 id | 1 |
| 18 | WorkspacePut | u32 req, u64 id | 2 |
| 19 | Workspaces | u64 seq, list of workspace, list of session | 2 |
| 22 | Version | u32 version, u32 min (absent before 3) | 2 |
| 27 | Viewing | u64 id, size, u8 owner | 3 |
| 28 | ViewFailed | u64 id | 3 |
| 29 | SizeChanged | u64 id, size, u8 owner | 3 |
| 30 | InputDropped | u64 id, u32 len | 3 |
| 32 | Frame | u64 id, frame | 3 |
| 37 | History | u64 id, u64 from, u64 total, list of line | 3 |
| 38 | PasteUnsafe | u64 id | 3 |
| 39 | CommandDone | u64 id, i32 exit, u64 duration_ms | 3 |
| 40 | Commands | u64 id, list of (u64 n, u8 has prompt, u64 prompt, i32 exit, u64 duration_ms) | 3 |
| 42 | SpawnedView | u32 req, u64 id; no fd | 3 |
| 44 | AskAnswer | u32 choice | 3 |
| 45 | AskDone | (empty) | 3 |
| 47 | Chat | u64 id, list of item | 3 |
| 48 | Posted | (empty) | 3 |
| 49 | ReleaseSize | u64 id | 3 |

- post: u8 kind, then 0 User: str text; 1 Text: str key, str delta, u8 done; 2 ToolStart: str key, str tool, str
  object; 3 ToolEnd: str key, u8 ok, u64 duration_ms; 4 Ask: str tool, str object, str detail, strs choices;
  5 TurnEnd.
- item: u64 n, u8 kind, then 0 User: str text; 1 Text: str text, u8 done; 2 Tool: str tool, str object, u8 state
  (0 running, 1 ok, 2 failed), u64 duration_ms; 3 Ask: str tool, str object, str detail, strs choices, u8 state (0
  open, 1 answered, 2 elsewhere), u32 choice; 4 TurnEnd.
- Attached: restore `snapshot` (empty: a fresh terminal), then parse `tail`, which starts at `offset`.
- Workspaces: `seq` grows by one per message; a client drops an older one. A workspace is u64 id, str name, str
  root, str symbol. A session is u64 id, u64 workspace, u8 attached, str program (foreground process), str cwd,
  u8 command kind, u32 command code, then from version 3 the status: u8 state (0 none, 1 idle, 2 working,
  3 blocked, 4 done, 5 error), u8 kind (0 none, 1 permission, 2 question, 3 auth; blocked only), u8 progress
  (0..=100, 255 none; working and blocked only), str app, str title, str msg (title and msg decoded; empty: none).
- Command kind: 0 none, 1 running, 2 done (code: exit status). Size owner, as the recipient sees it: 0 window,
  1 you, 2 another viewer.
- History: `total` rows exist now; fewer rows than asked at the end of the scrollback. Output since the request can
  shift the rows.

## Frame

| Field | Wire |
|---|---|
| header | u64 seq, u64 base, u16 cols, u16 rows |
| cursor | u16 x, u16 y, u8 visible, u8 shape (0 bar, 1 block, 2 underline, 3 hollow block) |
| title, alt | str title, u8 alt (alternate screen) |
| rows | list of (u16 y, line) |
| line | u8 row flags, u64 command (only with flag bit 3), list of run; the runs cover the row from column 0, cells after the last run are blank in the default style |
| row flags | bit 0 wrap: the row's text goes on in the next row (a soft wrap); bits 1-2 prompt: 0 none, 1 first row of a prompt, 2 later prompt row (OSC 133); bit 3: a prompt starts on this row, `command` (its OSC 133 A offset) follows; other bits 0 |
| run | color fg, color bg, color underline, u16 flags, u8 kind, u8 semantic, str text |
| semantic | what OSC 133 marks the cells as: 0 output, 1 input (typed at a prompt), 2 prompt |
| color | u8 tag: 0 default; 1 palette + u8 index; 2 rgb + u8 r, g, b |
| kind | 0 narrow, 1 wide, 2 cluster, 3 wide cluster |
| flags | bold 1, italic 2, faint 4, blink 8, inverse 16, invisible 32, strikethrough 64, overline 128; underline style in bits 8-10 (0-5) |

History lines use the same line format. A reader at another width joins a row with `wrap` to the next one and
wraps the text again; a command block starts at a row with prompt 1.

A frame with `base` 0 holds every row and applies to any screen. Any other frame applies only to the screen of
frame `base`; a viewer that does not have it drops the frame and waits for the next.
