//! Wire format between andromeda-terminal and andromeda-ptyd.
//!
//! Frame: u32 length (of type byte + payload), u8 type, payload. Integers are little-endian; a string or
//! byte blob is a u32 length and its bytes; a list is a u32 count and its items. `Spawned` and `Attached`
//! carry a dup of the pty master in SCM_RIGHTS: the client writes input and sets the window size on it,
//! and never reads it. A new incompatible format gets a new socket name (`ptyd-<version>.sock`). A client sends `Hello` to
//! learn `VERSION` before it sends a message an older holder lacks; a holder older than `Hello` hangs up (version 1).
//! A client announces its version in `Hello`; the holder sends a client only message types of that version, and
//! a client that never sent `Hello` counts as version 2. A viewer (`View`) gets no fd: it sends input and size
//! through the holder.

use crate::status::{Kind, State, Status};
use crate::frame::{self, Color, Cursor, Line, RowPrompt, Run, RunKind, Semantic, Style};

pub const MAX_FRAME: usize = 64 << 20;
/// 2: `Hello`, `Detach` and the workspace messages. 3: viewers (`View`, `Unview`, `Input`, `Key`, `Mouse`, `Paste`,
/// `TakeSize`, `Frame`, `FrameAck`, `History`, `Commands`, `SpawnView`), agent chat (`AgentPost`, `Posted`,
/// `AskAnswer`, `AskDone`, `AnswerAsk`, `Chat`), `CommandDone`, program status on `Workspaces`, and `min` in `Version`.
/// 4: the cause in `Exited`.
pub const VERSION: u32 = 4;
/// The oldest client version this holder serves: a client that never sends `Hello` counts as 2.
pub const MIN_VERSION: u32 = 2;

/// The most bytes one `Input` carries.
pub const MAX_INPUT: usize = 1 << 20;

/// Who sets a session's size, as seen by the client the message goes to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SizeOwner {
    Window,
    You,
    /// A viewer other than the recipient.
    Viewer,
}

impl SizeOwner {
    fn code(self) -> u8 {
        match self {
            SizeOwner::Window => 0,
            SizeOwner::You => 1,
            SizeOwner::Viewer => 2,
        }
    }

    fn from_code(code: u8) -> Result<Self, DecodeError> {
        match code {
            0 => Ok(SizeOwner::Window),
            1 => Ok(SizeOwner::You),
            2 => Ok(SizeOwner::Viewer),
            c => Err(DecodeError::BadValue(c)),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct WinSize {
    pub cols: u16,
    pub rows: u16,
    pub xpixel: u16,
    pub ypixel: u16,
}

#[derive(Debug, Clone, PartialEq)]
pub enum ClientMsg {
    /// Joins session `id` as a viewer; the holder answers `Viewing` or `ViewFailed`. A `ViewFailed` after `Viewing`
    /// (the viewers' engine failed) ends the view.
    View {
        id: u64,
    },
    Unview {
        id: u64,
    },
    /// Viewers only, at most `MAX_INPUT` bytes; the holder writes it to the pty in order.
    Input {
        id: u64,
        bytes: Vec<u8>,
    },
    /// Sets the pty size to `size`. A viewer becomes the size owner; the fd client's take always applies and takes
    /// the size back from a viewer. A version 3 fd client never sets the size on its fd.
    TakeSize {
        id: u64,
        size: WinSize,
    },
    /// A viewer that owns the size gives it back to the window; from any other client it does nothing.
    ReleaseSize {
        id: u64,
    },
    Spawn {
        req: u32,
        size: WinSize,
        cwd: String,
        argv: Vec<String>,
        env: Vec<String>,
    },
    /// Version 3: a post to session `id`'s chat from a process on its tty. The holder answers `Posted`, and for an
    /// `Ask` later `AskAnswer` or `AskDone`.
    AgentPost {
        id: u64,
        post: ChatPost,
    },
    /// A viewer picks `choice` on ask item `n`.
    AnswerAsk {
        id: u64,
        n: u64,
        choice: u32,
    },
    /// Version 3: starts a session with no window and makes this client its viewer, as `View` does; the holder
    /// answers `SpawnedView` (no fd) and `Viewing`, or `SpawnFailed`. The session runs detached: a window can
    /// `Attach` it, and it keeps running when the viewer leaves. `workspace` 0 or an unknown id: none.
    SpawnView {
        req: u32,
        size: WinSize,
        cwd: String,
        argv: Vec<String>,
        env: Vec<String>,
        workspace: u64,
    },
    Attach {
        id: u64,
    },
    /// `blob` is the client's terminal state after it parsed every output byte before `offset`.
    Snapshot {
        id: u64,
        offset: u64,
        blob: Vec<u8>,
    },
    /// The user closed the session: the holder hangs up its child. From the fd client or a viewer.
    Close {
        id: u64,
    },
    List,
    /// The client lets the session go on purpose: it keeps running with no client and is not relaunched.
    Detach {
        id: u64,
    },
    /// Subscribes this connection to `Workspaces`: one now, then one after each change.
    Watch,
    /// The holder answers `Version`.
    /// `version` is the client's protocol version: 2 when the payload is empty (a client before 3).
    Hello {
        version: u32,
    },
    /// Creates (`id` 0) or edits a workspace; the holder answers `WorkspacePut`.
    PutWorkspace {
        req: u32,
        id: u64,
        name: String,
        root: String,
        symbol: String,
    },
    /// Hangs up every session in the workspace and forgets it.
    CloseWorkspace {
        id: u64,
    },
    /// Moves session `id` into `workspace` (0: none).
    SetWorkspace {
        id: u64,
        workspace: u64,
    },
    /// A viewer applied frame `seq`: the holder sends the next frame as a diff from it.
    FrameAck {
        id: u64,
        seq: u64,
    },
    /// A viewer asks for `count` scrollback rows from row `from` (0: the oldest); the answer is `History`.
    History {
        id: u64,
        from: u64,
        count: u32,
    },
    /// A viewer's key, encoded with the session's modes. `key` is a libghostty-vt 1.0.1 `GhosttyKey` (W3C code
    /// numbering); `mods` its `GhosttyMods` bits; `action` 0 release, 1 press, 2 repeat; `text` the unmodified
    /// character, empty for keys without one. An unknown key or action is dropped.
    Key {
        id: u64,
        key: u16,
        mods: u16,
        action: u8,
        text: String,
    },
    /// A viewer's mouse event at cell position (`x`, `y`), fractions within a cell allowed; `action` 0 press,
    /// 1 release, 2 motion; `button` 0 none, 1 left, 2 right, 3 middle, 4-11 the rest (4 and 5: wheel). Sent to the
    /// pty only while the program tracks the mouse.
    Mouse {
        id: u64,
        action: u8,
        button: u8,
        mods: u16,
        x: f32,
        y: f32,
    },
    /// A viewer's paste, bracketed when the program asks for it. Text with a newline or an end-of-paste sequence
    /// is unsafe: without `force` the holder answers `PasteUnsafe` and sends nothing.
    Paste {
        id: u64,
        text: Vec<u8>,
        force: bool,
    },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WorkspaceInfo {
    pub id: u64,
    pub name: String,
    pub root: String,
    pub symbol: String,
}

/// The last command of a session, from the shell's OSC 133 marks.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum LastCommand {
    #[default]
    None,
    Running,
    Done(i32),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SessionInfo {
    pub id: u64,
    pub workspace: u64,
    pub attached: bool,
    /// The foreground process name (`/proc/<pgid>/comm`); empty until first seen.
    pub program: String,
    pub cwd: String,
    pub command: LastCommand,
    /// The program's root OSC 7501 record (version 3).
    pub status: Option<Status>,
}

/// Why a session's programs ended.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub enum ExitCause {
    #[default]
    Normal,
    /// systemd-oomd killed the session's scope: `processes` it killed, `program` in the foreground then.
    OutOfMemory { processes: u32, program: String },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum HolderMsg {
    Viewing {
        id: u64,
        size: WinSize,
        owner: SizeOwner,
    },
    /// The answer to a `View` that cannot apply, or the end of a view whose engine failed.
    ViewFailed {
        id: u64,
    },
    /// To the fd client and every viewer. Under `Window` with a size other than its own, the fd client sends
    /// `TakeSize` with its size.
    SizeChanged {
        id: u64,
        size: WinSize,
        owner: SizeOwner,
    },
    /// The pty input queue was full: `len` bytes of one `Input` were not written.
    InputDropped {
        id: u64,
        len: u32,
    },
    Spawned {
        req: u32,
        id: u64,
    },
    SpawnFailed {
        req: u32,
        message: String,
    },
    /// Replay: restore `snapshot` (empty: a fresh terminal), then parse `tail`, which starts at `offset`.
    Attached {
        id: u64,
        offset: u64,
        snapshot: Vec<u8>,
        tail: Vec<u8>,
    },
    AttachFailed {
        id: u64,
    },
    Output {
        id: u64,
        offset: u64,
        bytes: Vec<u8>,
    },
    WantSnapshot {
        id: u64,
    },
    /// `status` is the raw wait status; `cause` reaches clients of version 4 and up (older ones read `Normal`).
    Exited {
        id: u64,
        status: i32,
        cause: ExitCause,
    },
    Orphans {
        ids: Vec<u64>,
    },
    WorkspacePut {
        req: u32,
        id: u64,
    },
    /// The whole table; `seq` grows by one per message, so a client drops an older one.
    Workspaces {
        seq: u64,
        workspaces: Vec<WorkspaceInfo>,
        sessions: Vec<SessionInfo>,
    },
    /// The holder's range: it speaks `min..=version` and uses `min(version, client's Hello version)` with the
    /// client. A holder before 3 sends no `min`; it decodes as `version`.
    Version {
        version: u32,
        min: u32,
    },
    /// To a viewer: the screen as a diff from frame `frame.base` (0: every row). The next comes after `FrameAck`.
    Frame {
        id: u64,
        frame: frame::Frame,
    },
    /// The answer to `History`: scrollback rows from `from`, `total` rows exist now. Fewer rows than asked at the
    /// end of the scrollback; output since the request can shift the rows.
    History {
        id: u64,
        from: u64,
        total: u64,
        lines: Vec<Line>,
    },
    /// A `Paste` without `force` was unsafe; nothing was sent.
    PasteUnsafe {
        id: u64,
    },
    /// To `Watch` clients of version 3 and up: a command in session `id` ended (OSC 133 D after C) with `exit`
    /// after `duration_ms` from its start mark.
    CommandDone {
        id: u64,
        exit: i32,
        duration_ms: u64,
    },
    /// To viewers of session `id`: ended commands, oldest first, that this viewer has not got yet.
    Commands {
        id: u64,
        list: Vec<CommandEntry>,
    },
    /// To an asker: a viewer picked `choice`.
    AskAnswer {
        choice: u32,
    },
    /// To an asker: its ask ended without a viewer's answer.
    AskDone,
    /// The holder took an `AgentPost` (or refused it: a poster on another tty).
    Posted,
    /// To viewers of session `id`: chat items changed since the last `Chat`, oldest first.
    Chat {
        id: u64,
        items: Vec<ChatItem>,
    },
    /// The answer to `SpawnView`; it carries no fd.
    SpawnedView {
        req: u32,
        id: u64,
    },
}

/// What an agent adapter posts to a session's chat.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ChatPost {
    /// The user's prompt.
    User { text: String },
    /// Agent text; posts with one `key` append to one item.
    Text { key: String, delta: String, done: bool },
    /// `object`: what the tool works on (a command, a file, a pattern).
    ToolStart { key: String, tool: String, object: String },
    ToolEnd { key: String, ok: bool, duration_ms: u64 },
    /// A permission ask; the poster waits for `AskAnswer` or `AskDone`.
    Ask { tool: String, object: String, detail: String, choices: Vec<String> },
    /// The agent finished its turn.
    TurnEnd,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ToolState {
    Running,
    Ok,
    Failed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AskState {
    Open,
    /// A viewer picked this choice.
    Answered(u32),
    /// Answered in the terminal, cancelled, timed out, or the session ended.
    Elsewhere,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ChatBody {
    User { text: String },
    Text { text: String, done: bool },
    Tool { tool: String, object: String, state: ToolState, duration_ms: u64 },
    Ask { tool: String, object: String, detail: String, choices: Vec<String>, state: AskState },
    TurnEnd,
}

/// A chat item; an item with a number the viewer has replaces it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ChatItem {
    pub n: u64,
    pub body: ChatBody,
}

/// An ended command: `n` counts the session's ended commands from 1; `prompt` is the stream offset of the OSC 133 A
/// of the prompt it was typed at (None: no prompt mark since the last command), which a `Line` names as `command`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CommandEntry {
    pub n: u64,
    pub prompt: Option<u64>,
    pub exit: i32,
    pub duration_ms: u64,
}

mod tag {
    pub const SPAWN: u8 = 1;
    pub const ATTACH: u8 = 2;
    pub const SNAPSHOT: u8 = 3;
    pub const CLOSE: u8 = 4;
    pub const LIST: u8 = 5;
    pub const WATCH: u8 = 6;
    pub const PUT_WORKSPACE: u8 = 7;
    pub const CLOSE_WORKSPACE: u8 = 8;
    pub const SET_WORKSPACE: u8 = 9;
    pub const DETACH: u8 = 20;
    pub const HELLO: u8 = 21;
    pub const VERSION: u8 = 22;
    pub const SPAWNED: u8 = 10;
    pub const SPAWN_FAILED: u8 = 11;
    pub const ATTACHED: u8 = 12;
    pub const ATTACH_FAILED: u8 = 13;
    pub const OUTPUT: u8 = 14;
    pub const WANT_SNAPSHOT: u8 = 15;
    pub const EXITED: u8 = 16;
    pub const ORPHANS: u8 = 17;
    pub const WORKSPACE_PUT: u8 = 18;
    pub const WORKSPACES: u8 = 19;
    pub const VIEW: u8 = 23;
    pub const UNVIEW: u8 = 24;
    pub const INPUT: u8 = 25;
    pub const TAKE_SIZE: u8 = 26;
    pub const VIEWING: u8 = 27;
    pub const VIEW_FAILED: u8 = 28;
    pub const SIZE_CHANGED: u8 = 29;
    pub const INPUT_DROPPED: u8 = 30;
    pub const FRAME_ACK: u8 = 31;
    pub const FRAME: u8 = 32;
    pub const HISTORY: u8 = 33;
    pub const KEY: u8 = 34;
    pub const MOUSE: u8 = 35;
    pub const PASTE: u8 = 36;
    pub const HISTORY_ROWS: u8 = 37;
    pub const PASTE_UNSAFE: u8 = 38;
    pub const COMMAND_DONE: u8 = 39;
    pub const COMMANDS: u8 = 40;
    pub const SPAWN_VIEW: u8 = 41;
    pub const SPAWNED_VIEW: u8 = 42;
    pub const AGENT_POST: u8 = 43;
    pub const ASK_ANSWER: u8 = 44;
    pub const ASK_DONE: u8 = 45;
    pub const ANSWER_ASK: u8 = 46;
    pub const CHAT: u8 = 47;
    pub const POSTED: u8 = 48;
    pub const RELEASE_SIZE: u8 = 49;
}

#[derive(Debug, PartialEq, Eq)]
pub enum DecodeError {
    Truncated,
    BadTag(u8),
    BadUtf8,
    TooLarge(usize),
    BadValue(u8),
}

struct Writer(Vec<u8>);

impl Writer {
    fn new(tag: u8) -> Self {
        let mut v = Vec::with_capacity(64);
        v.extend_from_slice(&[0, 0, 0, 0, tag]);
        Writer(v)
    }
    fn u8(&mut self, v: u8) -> &mut Self {
        self.0.push(v);
        self
    }
    fn size(&mut self, v: &WinSize) -> &mut Self {
        self.u16(v.cols).u16(v.rows).u16(v.xpixel).u16(v.ypixel)
    }
    fn str(&mut self, v: &str) -> &mut Self {
        self.bytes(v.as_bytes())
    }
    fn u16(&mut self, v: u16) -> &mut Self {
        self.0.extend_from_slice(&v.to_le_bytes());
        self
    }
    fn u32(&mut self, v: u32) -> &mut Self {
        self.0.extend_from_slice(&v.to_le_bytes());
        self
    }
    fn f32(&mut self, v: f32) -> &mut Self {
        self.u32(v.to_bits())
    }

    fn line(&mut self, line: &Line) -> &mut Self {
        let prompt = match line.prompt {
            RowPrompt::None => 0,
            RowPrompt::Prompt => 1,
            RowPrompt::Continuation => 2,
        };
        self.u8(u8::from(line.wrap) | prompt << 1 | u8::from(line.command.is_some()) << 3);
        if let Some(start) = line.command {
            self.u64(start);
        }
        self.u32(line.runs.len() as u32);
        for run in &line.runs {
            for color in [run.style.fg, run.style.bg, run.style.underline] {
                match color {
                    Color::Default => self.u8(0),
                    Color::Palette(i) => self.u8(1).u8(i),
                    Color::Rgb(r, g, b) => self.u8(2).u8(r).u8(g).u8(b),
                };
            }
            let kind = match run.kind {
                RunKind::Narrow => 0,
                RunKind::Wide => 1,
                RunKind::Cluster => 2,
                RunKind::WideCluster => 3,
            };
            let semantic = match run.semantic {
                Semantic::Output => 0,
                Semantic::Input => 1,
                Semantic::Prompt => 2,
            };
            self.u16(run.style.flags).u8(kind).u8(semantic).str(&run.text);
        }
        self
    }

    fn chat_post(&mut self, p: &ChatPost) -> &mut Self {
        match p {
            ChatPost::User { text } => self.u8(0).str(text),
            ChatPost::Text { key, delta, done } => self.u8(1).str(key).str(delta).u8(u8::from(*done)),
            ChatPost::ToolStart { key, tool, object } => self.u8(2).str(key).str(tool).str(object),
            ChatPost::ToolEnd { key, ok, duration_ms } => self.u8(3).str(key).u8(u8::from(*ok)).u64(*duration_ms),
            ChatPost::Ask { tool, object, detail, choices } => self.u8(4).str(tool).str(object).str(detail).strs(choices),
            ChatPost::TurnEnd => self.u8(5),
        }
    }

    fn chat_item(&mut self, item: &ChatItem) -> &mut Self {
        self.u64(item.n);
        match &item.body {
            ChatBody::User { text } => self.u8(0).str(text),
            ChatBody::Text { text, done } => self.u8(1).str(text).u8(u8::from(*done)),
            ChatBody::Tool { tool, object, state, duration_ms } => {
                let state = match state {
                    ToolState::Running => 0,
                    ToolState::Ok => 1,
                    ToolState::Failed => 2,
                };
                self.u8(2).str(tool).str(object).u8(state).u64(*duration_ms)
            }
            ChatBody::Ask { tool, object, detail, choices, state } => {
                self.u8(3).str(tool).str(object).str(detail).strs(choices);
                match state {
                    AskState::Open => self.u8(0).u32(0),
                    AskState::Answered(choice) => self.u8(1).u32(*choice),
                    AskState::Elsewhere => self.u8(2).u32(0),
                }
            }
            ChatBody::TurnEnd => self.u8(4),
        }
    }

    fn u64(&mut self, v: u64) -> &mut Self {
        self.0.extend_from_slice(&v.to_le_bytes());
        self
    }
    fn bytes(&mut self, v: &[u8]) -> &mut Self {
        self.u32(v.len() as u32);
        self.0.extend_from_slice(v);
        self
    }
    fn strs(&mut self, v: &[String]) -> &mut Self {
        self.u32(v.len() as u32);
        for s in v {
            self.bytes(s.as_bytes());
        }
        self
    }
    fn finish(&mut self) -> Vec<u8> {
        let mut v = std::mem::take(&mut self.0);
        let len = (v.len() - 4) as u32;
        v[..4].copy_from_slice(&len.to_le_bytes());
        v
    }
}

struct Reader<'a>(&'a [u8]);

impl Reader<'_> {
    fn take(&mut self, n: usize) -> Result<&[u8], DecodeError> {
        if self.0.len() < n {
            return Err(DecodeError::Truncated);
        }
        let (head, rest) = self.0.split_at(n);
        self.0 = rest;
        Ok(head)
    }
    fn u8(&mut self) -> Result<u8, DecodeError> {
        Ok(self.take(1)?[0])
    }
    fn u16(&mut self) -> Result<u16, DecodeError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32, DecodeError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn u64(&mut self) -> Result<u64, DecodeError> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    fn bytes(&mut self) -> Result<Vec<u8>, DecodeError> {
        let n = self.u32()? as usize;
        Ok(self.take(n)?.to_vec())
    }
    fn str(&mut self) -> Result<String, DecodeError> {
        String::from_utf8(self.bytes()?).map_err(|_| DecodeError::BadUtf8)
    }
    fn strs(&mut self) -> Result<Vec<String>, DecodeError> {
        let n = self.u32()? as usize;
        (0..n).map(|_| self.str()).collect()
    }
    fn color(&mut self) -> Result<Color, DecodeError> {
        Ok(match self.u8()? {
            0 => Color::Default,
            1 => Color::Palette(self.u8()?),
            2 => Color::Rgb(self.u8()?, self.u8()?, self.u8()?),
            t => return Err(DecodeError::BadValue(t)),
        })
    }

    fn f32(&mut self) -> Result<f32, DecodeError> {
        Ok(f32::from_bits(self.u32()?))
    }

    fn line(&mut self) -> Result<Line, DecodeError> {
        let flags = self.u8()?;
        let prompt = match flags >> 1 & 3 {
            0 => RowPrompt::None,
            1 => RowPrompt::Prompt,
            2 => RowPrompt::Continuation,
            _ => return Err(DecodeError::BadValue(flags)),
        };
        let command = if flags & 8 != 0 { Some(self.u64()?) } else { None };
        let runs = self.u32()?;
        Ok(Line { wrap: flags & 1 != 0, prompt, runs: (0..runs).map(|_| self.run()).collect::<Result<_, _>>()?, command })
    }

    fn run(&mut self) -> Result<Run, DecodeError> {
        let (fg, bg, underline) = (self.color()?, self.color()?, self.color()?);
        let flags = self.u16()?;
        let kind = match self.u8()? {
            0 => RunKind::Narrow,
            1 => RunKind::Wide,
            2 => RunKind::Cluster,
            3 => RunKind::WideCluster,
            t => return Err(DecodeError::BadValue(t)),
        };
        let semantic = match self.u8()? {
            0 => Semantic::Output,
            1 => Semantic::Input,
            2 => Semantic::Prompt,
            t => return Err(DecodeError::BadValue(t)),
        };
        Ok(Run { style: Style { fg, bg, underline, flags }, kind, semantic, text: self.str()? })
    }

    fn flag(&mut self) -> Result<bool, DecodeError> {
        match self.u8()? {
            0 => Ok(false),
            1 => Ok(true),
            v => Err(DecodeError::BadValue(v)),
        }
    }

    fn chat_post(&mut self) -> Result<ChatPost, DecodeError> {
        Ok(match self.u8()? {
            0 => ChatPost::User { text: self.str()? },
            1 => ChatPost::Text { key: self.str()?, delta: self.str()?, done: self.flag()? },
            2 => ChatPost::ToolStart { key: self.str()?, tool: self.str()?, object: self.str()? },
            3 => ChatPost::ToolEnd { key: self.str()?, ok: self.flag()?, duration_ms: self.u64()? },
            4 => ChatPost::Ask { tool: self.str()?, object: self.str()?, detail: self.str()?, choices: self.strs()? },
            5 => ChatPost::TurnEnd,
            v => return Err(DecodeError::BadValue(v)),
        })
    }

    fn chat_item(&mut self) -> Result<ChatItem, DecodeError> {
        let n = self.u64()?;
        let body = match self.u8()? {
            0 => ChatBody::User { text: self.str()? },
            1 => ChatBody::Text { text: self.str()?, done: self.flag()? },
            2 => ChatBody::Tool {
                tool: self.str()?,
                object: self.str()?,
                state: match self.u8()? {
                    0 => ToolState::Running,
                    1 => ToolState::Ok,
                    2 => ToolState::Failed,
                    v => return Err(DecodeError::BadValue(v)),
                },
                duration_ms: self.u64()?,
            },
            3 => {
                let (tool, object, detail, choices) = (self.str()?, self.str()?, self.str()?, self.strs()?);
                let state = match (self.u8()?, self.u32()?) {
                    (0, _) => AskState::Open,
                    (1, choice) => AskState::Answered(choice),
                    (2, _) => AskState::Elsewhere,
                    (v, _) => return Err(DecodeError::BadValue(v)),
                };
                ChatBody::Ask { tool, object, detail, choices, state }
            }
            4 => ChatBody::TurnEnd,
            v => return Err(DecodeError::BadValue(v)),
        };
        Ok(ChatItem { n, body })
    }

    fn size(&mut self) -> Result<WinSize, DecodeError> {
        Ok(WinSize {
            cols: self.u16()?,
            rows: self.u16()?,
            xpixel: self.u16()?,
            ypixel: self.u16()?,
        })
    }
}

/// Splits one frame off the front of `buf`: `Ok(None)` when the frame is not complete yet.
/// Type byte, payload, and bytes used from the buffer.
pub type Frame<'a> = (u8, &'a [u8], usize);

pub fn split_frame(buf: &[u8]) -> Result<Option<Frame<'_>>, DecodeError> {
    if buf.len() < 4 {
        return Ok(None);
    }
    let len = u32::from_le_bytes(buf[..4].try_into().unwrap()) as usize;
    if len == 0 {
        return Err(DecodeError::Truncated);
    }
    if len > MAX_FRAME {
        return Err(DecodeError::TooLarge(len));
    }
    if buf.len() < 4 + len {
        return Ok(None);
    }
    Ok(Some((buf[4], &buf[5..4 + len], 4 + len)))
}

impl ClientMsg {
    pub fn encode(&self) -> Vec<u8> {
        match self {
            ClientMsg::Spawn { req, size, cwd, argv, env } => Writer::new(tag::SPAWN)
                .u32(*req)
                .u16(size.cols)
                .u16(size.rows)
                .u16(size.xpixel)
                .u16(size.ypixel)
                .bytes(cwd.as_bytes())
                .strs(argv)
                .strs(env)
                .finish(),
            ClientMsg::SpawnView { req, size, cwd, argv, env, workspace } => Writer::new(tag::SPAWN_VIEW)
                .u32(*req)
                .u16(size.cols)
                .u16(size.rows)
                .u16(size.xpixel)
                .u16(size.ypixel)
                .bytes(cwd.as_bytes())
                .strs(argv)
                .strs(env)
                .u64(*workspace)
                .finish(),
            ClientMsg::Attach { id } => Writer::new(tag::ATTACH).u64(*id).finish(),
            ClientMsg::AgentPost { id, post } => Writer::new(tag::AGENT_POST).u64(*id).chat_post(post).finish(),
            ClientMsg::AnswerAsk { id, n, choice } => Writer::new(tag::ANSWER_ASK).u64(*id).u64(*n).u32(*choice).finish(),
            ClientMsg::Snapshot { id, offset, blob } => Writer::new(tag::SNAPSHOT)
                .u64(*id)
                .u64(*offset)
                .bytes(blob)
                .finish(),
            ClientMsg::Close { id } => Writer::new(tag::CLOSE).u64(*id).finish(),
            ClientMsg::List => Writer::new(tag::LIST).finish(),
            ClientMsg::Detach { id } => Writer::new(tag::DETACH).u64(*id).finish(),
            ClientMsg::FrameAck { id, seq } => Writer::new(tag::FRAME_ACK).u64(*id).u64(*seq).finish(),
            ClientMsg::History { id, from, count } => Writer::new(tag::HISTORY).u64(*id).u64(*from).u32(*count).finish(),
            ClientMsg::Key { id, key, mods, action, text } => {
                Writer::new(tag::KEY).u64(*id).u16(*key).u16(*mods).u8(*action).str(text).finish()
            }
            ClientMsg::Mouse { id, action, button, mods, x, y } => {
                Writer::new(tag::MOUSE).u64(*id).u8(*action).u8(*button).u16(*mods).f32(*x).f32(*y).finish()
            }
            ClientMsg::Paste { id, text, force } => {
                Writer::new(tag::PASTE).u64(*id).bytes(text).u8(u8::from(*force)).finish()
            }
            ClientMsg::Watch => Writer::new(tag::WATCH).finish(),
            ClientMsg::Hello { version } => Writer::new(tag::HELLO).u32(*version).finish(),
            ClientMsg::View { id } => Writer::new(tag::VIEW).u64(*id).finish(),
            ClientMsg::Unview { id } => Writer::new(tag::UNVIEW).u64(*id).finish(),
            ClientMsg::Input { id, bytes } => {
                Writer::new(tag::INPUT).u64(*id).bytes(bytes).finish()
            }
            ClientMsg::TakeSize { id, size } => {
                Writer::new(tag::TAKE_SIZE).u64(*id).size(size).finish()
            }
            ClientMsg::ReleaseSize { id } => Writer::new(tag::RELEASE_SIZE).u64(*id).finish(),
            ClientMsg::PutWorkspace {
                req,
                id,
                name,
                root,
                symbol,
            } => Writer::new(tag::PUT_WORKSPACE)
                .u32(*req)
                .u64(*id)
                .str(name)
                .str(root)
                .str(symbol)
                .finish(),
            ClientMsg::CloseWorkspace { id } => Writer::new(tag::CLOSE_WORKSPACE).u64(*id).finish(),
            ClientMsg::SetWorkspace { id, workspace } => Writer::new(tag::SET_WORKSPACE)
                .u64(*id)
                .u64(*workspace)
                .finish(),
        }
    }

    pub fn decode(tag: u8, payload: &[u8]) -> Result<Self, DecodeError> {
        let r = &mut Reader(payload);
        Ok(match tag {
            tag::SPAWN => ClientMsg::Spawn {
                req: r.u32()?,
                size: r.size()?,
                cwd: r.str()?,
                argv: r.strs()?,
                env: r.strs()?,
            },
            tag::SPAWN_VIEW => ClientMsg::SpawnView {
                req: r.u32()?,
                size: r.size()?,
                cwd: r.str()?,
                argv: r.strs()?,
                env: r.strs()?,
                workspace: r.u64()?,
            },
            tag::ATTACH => ClientMsg::Attach { id: r.u64()? },
            tag::AGENT_POST => ClientMsg::AgentPost { id: r.u64()?, post: r.chat_post()? },
            tag::ANSWER_ASK => ClientMsg::AnswerAsk { id: r.u64()?, n: r.u64()?, choice: r.u32()? },
            tag::SNAPSHOT => ClientMsg::Snapshot {
                id: r.u64()?,
                offset: r.u64()?,
                blob: r.bytes()?,
            },
            tag::CLOSE => ClientMsg::Close { id: r.u64()? },
            tag::LIST => ClientMsg::List,
            tag::DETACH => ClientMsg::Detach { id: r.u64()? },
            tag::FRAME_ACK => ClientMsg::FrameAck { id: r.u64()?, seq: r.u64()? },
            tag::HISTORY => ClientMsg::History { id: r.u64()?, from: r.u64()?, count: r.u32()? },
            tag::KEY => ClientMsg::Key { id: r.u64()?, key: r.u16()?, mods: r.u16()?, action: r.u8()?, text: r.str()? },
            tag::MOUSE => ClientMsg::Mouse {
                id: r.u64()?,
                action: r.u8()?,
                button: r.u8()?,
                mods: r.u16()?,
                x: r.f32()?,
                y: r.f32()?,
            },
            tag::PASTE => ClientMsg::Paste { id: r.u64()?, text: r.bytes()?, force: r.u8()? != 0 },
            tag::WATCH => ClientMsg::Watch,
            tag::HELLO => ClientMsg::Hello {
                version: if payload.is_empty() { 2 } else { r.u32()? },
            },
            tag::VIEW => ClientMsg::View { id: r.u64()? },
            tag::UNVIEW => ClientMsg::Unview { id: r.u64()? },
            tag::INPUT => ClientMsg::Input {
                id: r.u64()?,
                bytes: r.bytes()?,
            },
            tag::RELEASE_SIZE => ClientMsg::ReleaseSize { id: r.u64()? },
            tag::TAKE_SIZE => ClientMsg::TakeSize {
                id: r.u64()?,
                size: r.size()?,
            },
            tag::PUT_WORKSPACE => ClientMsg::PutWorkspace {
                req: r.u32()?,
                id: r.u64()?,
                name: r.str()?,
                root: r.str()?,
                symbol: r.str()?,
            },
            tag::CLOSE_WORKSPACE => ClientMsg::CloseWorkspace { id: r.u64()? },
            tag::SET_WORKSPACE => ClientMsg::SetWorkspace {
                id: r.u64()?,
                workspace: r.u64()?,
            },
            t => return Err(DecodeError::BadTag(t)),
        })
    }
}

impl HolderMsg {
    pub fn encode(&self) -> Vec<u8> {
        self.encode_for(VERSION)
    }

    /// Encodes for a client that said `Hello {version}`.
    pub fn encode_for(&self, version: u32) -> Vec<u8> {
        match self {
            HolderMsg::Spawned { req, id } => Writer::new(tag::SPAWNED).u32(*req).u64(*id).finish(),
            HolderMsg::SpawnedView { req, id } => Writer::new(tag::SPAWNED_VIEW).u32(*req).u64(*id).finish(),
            HolderMsg::AskAnswer { choice } => Writer::new(tag::ASK_ANSWER).u32(*choice).finish(),
            HolderMsg::AskDone => Writer::new(tag::ASK_DONE).finish(),
            HolderMsg::Posted => Writer::new(tag::POSTED).finish(),
            HolderMsg::Chat { id, items } => {
                let mut w = Writer::new(tag::CHAT);
                w.u64(*id).u32(items.len() as u32);
                for item in items {
                    w.chat_item(item);
                }
                w.finish()
            }
            HolderMsg::SpawnFailed { req, message } => Writer::new(tag::SPAWN_FAILED)
                .u32(*req)
                .bytes(message.as_bytes())
                .finish(),
            HolderMsg::Attached {
                id,
                offset,
                snapshot,
                tail,
            } => Writer::new(tag::ATTACHED)
                .u64(*id)
                .u64(*offset)
                .bytes(snapshot)
                .bytes(tail)
                .finish(),
            HolderMsg::AttachFailed { id } => Writer::new(tag::ATTACH_FAILED).u64(*id).finish(),
            HolderMsg::Output { id, offset, bytes } => Writer::new(tag::OUTPUT)
                .u64(*id)
                .u64(*offset)
                .bytes(bytes)
                .finish(),
            HolderMsg::WantSnapshot { id } => Writer::new(tag::WANT_SNAPSHOT).u64(*id).finish(),
            HolderMsg::Viewing { id, size, owner } => Writer::new(tag::VIEWING)
                .u64(*id)
                .size(size)
                .u8(owner.code())
                .finish(),
            HolderMsg::ViewFailed { id } => Writer::new(tag::VIEW_FAILED).u64(*id).finish(),
            HolderMsg::SizeChanged { id, size, owner } => Writer::new(tag::SIZE_CHANGED)
                .u64(*id)
                .size(size)
                .u8(owner.code())
                .finish(),
            HolderMsg::InputDropped { id, len } => {
                Writer::new(tag::INPUT_DROPPED).u64(*id).u32(*len).finish()
            }
            HolderMsg::Exited { id, status, cause } => {
                let mut w = Writer::new(tag::EXITED);
                w.u64(*id).u32(*status as u32);
                match cause {
                    _ if version < 4 => {}
                    ExitCause::Normal => {
                        w.u8(0);
                    }
                    ExitCause::OutOfMemory { processes, program } => {
                        w.u8(1).u32(*processes).str(program);
                    }
                }
                w.finish()
            }
            HolderMsg::Orphans { ids } => {
                let mut w = Writer::new(tag::ORPHANS);
                w.u32(ids.len() as u32);
                for id in ids {
                    w.u64(*id);
                }
                w.finish()
            }
            HolderMsg::WorkspacePut { req, id } => {
                Writer::new(tag::WORKSPACE_PUT).u32(*req).u64(*id).finish()
            }
            HolderMsg::Workspaces {
                seq,
                workspaces,
                sessions,
            } => {
                let mut w = Writer::new(tag::WORKSPACES);
                w.u64(*seq).u32(workspaces.len() as u32);
                for ws in workspaces {
                    w.u64(ws.id).str(&ws.name).str(&ws.root).str(&ws.symbol);
                }
                w.u32(sessions.len() as u32);
                for s in sessions {
                    let (kind, code) = match s.command {
                        LastCommand::None => (0, 0),
                        LastCommand::Running => (1, 0),
                        LastCommand::Done(code) => (2, code),
                    };
                    w.u64(s.id)
                        .u64(s.workspace)
                        .u8(u8::from(s.attached))
                        .str(&s.program)
                        .str(&s.cwd)
                        .u8(kind)
                        .u32(code as u32);
                    if version >= 3 {
                        write_status(&mut w, s.status.as_ref());
                    }
                }
                w.finish()
            }
            HolderMsg::Version { version, min } => Writer::new(tag::VERSION).u32(*version).u32(*min).finish(),
            HolderMsg::Frame { id, frame } => {
                let mut w = Writer::new(tag::FRAME);
                w.u64(*id).u64(frame.seq).u64(frame.base).u16(frame.cols).u16(frame.rows);
                let c = frame.cursor;
                w.u16(c.x).u16(c.y).u8(u8::from(c.visible)).u8(c.shape).str(&frame.title).u8(u8::from(frame.alt));
                w.u32(frame.lines.len() as u32);
                for (y, line) in &frame.lines {
                    w.u16(*y).line(line);
                }
                w.finish()
            }
            HolderMsg::History { id, from, total, lines } => {
                let mut w = Writer::new(tag::HISTORY_ROWS);
                w.u64(*id).u64(*from).u64(*total).u32(lines.len() as u32);
                for line in lines {
                    w.line(line);
                }
                w.finish()
            }
            HolderMsg::PasteUnsafe { id } => Writer::new(tag::PASTE_UNSAFE).u64(*id).finish(),
            HolderMsg::CommandDone { id, exit, duration_ms } => {
                Writer::new(tag::COMMAND_DONE).u64(*id).u32(*exit as u32).u64(*duration_ms).finish()
            }
            HolderMsg::Commands { id, list } => {
                let mut w = Writer::new(tag::COMMANDS);
                w.u64(*id).u32(list.len() as u32);
                for c in list {
                    w.u64(c.n).u8(u8::from(c.prompt.is_some())).u64(c.prompt.unwrap_or(0)).u32(c.exit as u32).u64(c.duration_ms);
                }
                w.finish()
            }
        }
    }

    pub fn decode(tag: u8, payload: &[u8]) -> Result<Self, DecodeError> {
        Self::decode_for(tag, payload, VERSION)
    }

    /// Decodes for a client whose `Hello {version}` the holder confirmed.
    pub fn decode_for(tag: u8, payload: &[u8], version: u32) -> Result<Self, DecodeError> {
        let r = &mut Reader(payload);
        Ok(match tag {
            tag::SPAWNED => HolderMsg::Spawned {
                req: r.u32()?,
                id: r.u64()?,
            },
            tag::SPAWNED_VIEW => HolderMsg::SpawnedView { req: r.u32()?, id: r.u64()? },
            tag::ASK_ANSWER => HolderMsg::AskAnswer { choice: r.u32()? },
            tag::ASK_DONE => HolderMsg::AskDone,
            tag::POSTED => HolderMsg::Posted,
            tag::CHAT => {
                let id = r.u64()?;
                let n = r.u32()? as usize;
                let items = (0..n).map(|_| r.chat_item()).collect::<Result<_, DecodeError>>()?;
                HolderMsg::Chat { id, items }
            }
            tag::SPAWN_FAILED => HolderMsg::SpawnFailed {
                req: r.u32()?,
                message: r.str()?,
            },
            tag::ATTACHED => HolderMsg::Attached {
                id: r.u64()?,
                offset: r.u64()?,
                snapshot: r.bytes()?,
                tail: r.bytes()?,
            },
            tag::ATTACH_FAILED => HolderMsg::AttachFailed { id: r.u64()? },
            tag::OUTPUT => HolderMsg::Output {
                id: r.u64()?,
                offset: r.u64()?,
                bytes: r.bytes()?,
            },
            tag::WANT_SNAPSHOT => HolderMsg::WantSnapshot { id: r.u64()? },
            tag::VIEWING => HolderMsg::Viewing {
                id: r.u64()?,
                size: r.size()?,
                owner: SizeOwner::from_code(r.u8()?)?,
            },
            tag::VIEW_FAILED => HolderMsg::ViewFailed { id: r.u64()? },
            tag::SIZE_CHANGED => HolderMsg::SizeChanged {
                id: r.u64()?,
                size: r.size()?,
                owner: SizeOwner::from_code(r.u8()?)?,
            },
            tag::INPUT_DROPPED => HolderMsg::InputDropped {
                id: r.u64()?,
                len: r.u32()?,
            },
            tag::EXITED => HolderMsg::Exited {
                id: r.u64()?,
                status: r.u32()? as i32,
                cause: match if r.0.is_empty() { 0 } else { r.u8()? } {
                    0 => ExitCause::Normal,
                    1 => ExitCause::OutOfMemory { processes: r.u32()?, program: r.str()? },
                    other => return Err(DecodeError::BadValue(other)),
                },
            },
            tag::ORPHANS => {
                let n = r.u32()? as usize;
                HolderMsg::Orphans {
                    ids: (0..n).map(|_| r.u64()).collect::<Result<_, _>>()?,
                }
            }
            tag::WORKSPACE_PUT => HolderMsg::WorkspacePut {
                req: r.u32()?,
                id: r.u64()?,
            },
            tag::VERSION => {
                let version = r.u32()?;
                HolderMsg::Version { version, min: if r.0.is_empty() { version } else { r.u32()? } }
            }
            tag::FRAME => {
                let id = r.u64()?;
                let (seq, base, cols, rows) = (r.u64()?, r.u64()?, r.u16()?, r.u16()?);
                let cursor = Cursor { x: r.u16()?, y: r.u16()?, visible: r.u8()? != 0, shape: r.u8()? };
                let (title, alt) = (r.str()?, r.u8()? != 0);
                let n = r.u32()?;
                let lines = (0..n)
                    .map(|_| {
                        let y = r.u16()?;
                        Ok((y, r.line()?))
                    })
                    .collect::<Result<_, DecodeError>>()?;
                HolderMsg::Frame { id, frame: frame::Frame { seq, base, cols, rows, cursor, title, alt, lines } }
            }
            tag::HISTORY_ROWS => {
                let (id, from, total) = (r.u64()?, r.u64()?, r.u64()?);
                let n = r.u32()?;
                let lines = (0..n).map(|_| r.line()).collect::<Result<_, _>>()?;
                HolderMsg::History { id, from, total, lines }
            }
            tag::PASTE_UNSAFE => HolderMsg::PasteUnsafe { id: r.u64()? },
            tag::COMMAND_DONE => HolderMsg::CommandDone { id: r.u64()?, exit: r.u32()? as i32, duration_ms: r.u64()? },
            tag::COMMANDS => {
                let id = r.u64()?;
                let n = r.u32()? as usize;
                let list = (0..n)
                    .map(|_| {
                        let n = r.u64()?;
                        let prompt = match (r.u8()?, r.u64()?) {
                            (0, _) => None,
                            (1, at) => Some(at),
                            (t, _) => return Err(DecodeError::BadValue(t)),
                        };
                        Ok(CommandEntry { n, prompt, exit: r.u32()? as i32, duration_ms: r.u64()? })
                    })
                    .collect::<Result<_, DecodeError>>()?;
                HolderMsg::Commands { id, list }
            }
            tag::WORKSPACES => {
                let seq = r.u64()?;
                let n = r.u32()? as usize;
                let workspaces = (0..n)
                    .map(|_| {
                        Ok(WorkspaceInfo {
                            id: r.u64()?,
                            name: r.str()?,
                            root: r.str()?,
                            symbol: r.str()?,
                        })
                    })
                    .collect::<Result<_, DecodeError>>()?;
                let n = r.u32()? as usize;
                let sessions = (0..n)
                    .map(|_| {
                        let id = r.u64()?;
                        let workspace = r.u64()?;
                        let attached = r.u8()? != 0;
                        let program = r.str()?;
                        let cwd = r.str()?;
                        let command = match (r.u8()?, r.u32()? as i32) {
                            (0, _) => LastCommand::None,
                            (1, _) => LastCommand::Running,
                            (2, code) => LastCommand::Done(code),
                            (t, _) => return Err(DecodeError::BadTag(t)),
                        };
                        let status = if version >= 3 { read_status(r)? } else { None };
                        Ok(SessionInfo {
                            id,
                            workspace,
                            attached,
                            program,
                            cwd,
                            command,
                            status,
                        })
                    })
                    .collect::<Result<_, DecodeError>>()?;
                HolderMsg::Workspaces {
                    seq,
                    workspaces,
                    sessions,
                }
            }
            t => return Err(DecodeError::BadTag(t)),
        })
    }
}


/// Status: u8 state (0 none, 1 idle, 2 working, 3 blocked, 4 done, 5 error), u8 kind (0 none, 1 permission,
/// 2 question, 3 auth), u8 progress (255 none), str app, str title, str msg (empty: none).
fn write_status(w: &mut Writer, status: Option<&Status>) {
    let Some(st) = status else {
        w.u8(0).u8(0).u8(255).str("").str("").str("");
        return;
    };
    let (state, kind, progress) = match st.state {
        State::Idle => (1, None, None),
        State::Working { progress } => (2, None, progress),
        State::Blocked { kind, progress } => (3, kind, progress),
        State::Done => (4, None, None),
        State::Error => (5, None, None),
    };
    let kind = match kind {
        None => 0,
        Some(Kind::Permission) => 1,
        Some(Kind::Question) => 2,
        Some(Kind::Auth) => 3,
    };
    let text = |t: &Option<String>| t.clone().unwrap_or_default();
    w.u8(state)
        .u8(kind)
        .u8(progress.unwrap_or(255))
        .str(&text(&st.app))
        .str(&text(&st.title))
        .str(&text(&st.msg));
}

fn read_status(r: &mut Reader) -> Result<Option<Status>, DecodeError> {
    let (state, kind, progress) = (r.u8()?, r.u8()?, r.u8()?);
    let text = |s: String| (!s.is_empty()).then_some(s);
    let (app, title, msg) = (text(r.str()?), text(r.str()?), text(r.str()?));
    let progress = (progress != 255).then_some(progress);
    let kind = match kind {
        0 => None,
        1 => Some(Kind::Permission),
        2 => Some(Kind::Question),
        3 => Some(Kind::Auth),
        t => return Err(DecodeError::BadTag(t)),
    };
    let state = match state {
        0 => return Ok(None),
        1 => State::Idle,
        2 => State::Working { progress },
        3 => State::Blocked { kind, progress },
        4 => State::Done,
        5 => State::Error,
        t => return Err(DecodeError::BadTag(t)),
    };
    Ok(Some(Status { state, app, title, msg }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lines_keep_wraps_shell_marks_and_semantics_on_the_wire() {
        let run = |semantic, text: &str| Run { style: Style::default(), kind: RunKind::Narrow, semantic, text: text.into() };
        let lines = vec![
            Line {
                wrap: false,
                prompt: RowPrompt::Prompt,
                runs: vec![run(Semantic::Prompt, "$ "), run(Semantic::Input, "ls")],
                command: Some(1 << 40),
            },
            Line { wrap: true, prompt: RowPrompt::Continuation, runs: vec![run(Semantic::Output, "a")], command: None },
            Line { wrap: true, prompt: RowPrompt::None, runs: vec![], command: None },
        ];
        let msg = HolderMsg::History { id: 7, from: 3, total: 9, lines };
        let bytes = msg.encode();
        let (tag, payload, _) = split_frame(&bytes).unwrap().unwrap();
        assert_eq!(HolderMsg::decode(tag, payload).unwrap(), msg);
    }

    #[test]
    fn session_status_crosses_the_wire_for_version_3_only() {
        let info = |id, status| SessionInfo {
            id,
            workspace: 0,
            attached: false,
            program: "sh".into(),
            cwd: "/".into(),
            command: LastCommand::Done(1),
            status,
        };
        let full = |state| Some(Status { state, app: Some("a".into()), title: Some("t".into()), msg: Some("m".into()) });
        let states = [
            State::Idle,
            State::Working { progress: Some(0) },
            State::Working { progress: None },
            State::Blocked { kind: Some(Kind::Auth), progress: Some(100) },
            State::Blocked { kind: None, progress: None },
            State::Done,
            State::Error,
        ];
        let mut sessions: Vec<_> = states.into_iter().zip(1..).map(|(s, id)| info(id, full(s))).collect();
        sessions.push(info(99, None));
        sessions.push(info(98, Some(Status { state: State::Idle, app: None, title: None, msg: None })));
        let msg = HolderMsg::Workspaces { seq: 4, workspaces: vec![], sessions };
        let round = |version| {
            let bytes = msg.encode_for(version);
            let (tag, payload, _) = split_frame(&bytes).unwrap().unwrap();
            HolderMsg::decode_for(tag, payload, version).unwrap()
        };
        assert_eq!(round(3), msg);
        let HolderMsg::Workspaces { sessions, .. } = round(2) else { panic!() };
        assert!(sessions.iter().all(|s| s.status.is_none() && s.command == LastCommand::Done(1)));
    }
}
