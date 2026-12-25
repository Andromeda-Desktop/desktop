//! The holder loop: one thread, one poll over the listener, the clients, the pty masters and the child exit watches.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::ffi::OsString;
use std::io::{IoSlice, Read};
use std::mem::MaybeUninit;
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::ffi::OsStringExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::os::unix::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use rustix::event::{PollFd, PollFlags, Timespec, poll};
use rustix::fs::{Mode, OFlags};
use rustix::net::{SendAncillaryBuffer, SendAncillaryMessage, SendFlags, sendmsg};
use rustix::process::{Pid, Signal};

use crate::os;
use crate::marks::{Mark, MarkParser};
use crate::status;
use crate::engine::{Encoded, KeyEvent, MouseEvent};
use crate::worker::{Answer, Answerer, Input, Phase, Worker};
use crate::chat::{Chat, Effect};
use crate::launch::Launches;
use crate::share::{Ended, Log, Share, Size, Viewed};

use crate::proto::{
    ChatPost,
    ClientMsg, CommandEntry, ExitCause, HolderMsg, LastCommand, MAX_INPUT, SessionInfo, SizeOwner, WinSize, WorkspaceInfo,
    split_frame,
};

pub struct Config {
    /// Run when a client disconnects and leaves running sessions with no owner.
    pub relaunch: Option<Vec<String>>,
    /// Start each session's program in its own systemd user scope `<scope>-<pid>s<session>.scope`: its memory then
    /// counts for the app the prefix names, and the OOM killer takes one session, not all of them.
    pub scope: Option<String>,
    /// Prints the default argv and env for a `SpawnView` that brings none (`<launch> default-launch`).
    pub launch: Option<String>,
    pub relaunch_delay: Duration,
    /// Ask the attached client for a snapshot when the unsnapshotted tail reaches this size.
    pub snapshot_at: usize,
    /// A session this long without output gives memory back: its window is asked for a snapshot in place of a tail of
    /// REST_TAIL or more, and the snapshot is packed.
    pub rest: Duration,
    /// Stop reading a pty while its tail is this large: the child blocks, and no output is lost.
    /// An attached session never blocks: its tail is cut back to this size each time it passes 1.25 times it.
    pub tail_cap: usize,
    /// Stop reading a pty while its client has this much unsent output queued.
    pub client_queue_cap: usize,
    /// Return when no client and no session was present for this long.
    pub idle_exit: Option<Duration>,
    /// A closed session's child that still runs this long after SIGHUP gets SIGKILL.
    pub close_grace: Duration,
    /// Longest rest after a read: a slow stream then arrives in fewer, larger reads, which saves
    /// wakeups in the holder and the client. A lone short read (an echo) still goes out at once.
    pub coalesce: Duration,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            relaunch: None,
            scope: None,
            launch: None,
            relaunch_delay: Duration::from_secs(1),
            snapshot_at: 4 << 20,
            rest: Duration::from_secs(10),
            tail_cap: 8 << 20,
            client_queue_cap: 1 << 20,
            idle_exit: Some(Duration::from_secs(30)),
            close_grace: Duration::from_secs(3),
            coalesce: Duration::from_micros(100),
        }
    }
}

const READ_CHUNK: usize = 64 << 10;
/// A smaller tail stays: a snapshot costs the window an encode of its whole history.
const REST_TAIL: usize = 256 << 10;
/// A rest aims to gather this much output; well under the 4 KiB tty buffer, so the writer does not block.
const COALESCE_TARGET: usize = 1 << 10;
/// A shorter rest saves less than the poll round it costs.
const COALESCE_MIN: Duration = Duration::from_micros(20);
/// A resting snapshot is packed this much at a time: about 2 ms on a slow laptop.
const PACK_BLOCK: usize = 1 << 20;
/// A read this long after the previous one starts no rest: a lone write (a prompt, a spinner frame) then costs no
/// timer wake, and a burst that follows rests from its second read.
const COALESCE_QUIET: Duration = Duration::from_millis(5);
const RELAUNCH_LIMIT: usize = 3;
const RELAUNCH_WINDOW: Duration = Duration::from_secs(60);
/// Shortest gap between two foreground-process checks of one session.
const FG_INTERVAL: Duration = Duration::from_secs(1);
/// Lookups of a new session's scope back off from MIN to MAX while systemd-run waits for its unit.
const SCOPE_WAIT_MIN: Duration = Duration::from_millis(5);
const SCOPE_WAIT_MAX: Duration = Duration::from_millis(200);
/// The shortest time between two frame rounds of one session (60 Hz).
const FRAME_INTERVAL: Duration = Duration::from_millis(16);
/// Program status changes send a table at most this often.
const STATUS_INTERVAL: Duration = Duration::from_millis(100);
/// Ended commands a session keeps for its viewers.
const MAX_COMMANDS: usize = 100;

type ClientId = u64;
type SessionId = u64;

enum Owner {
    Attached(ClientId),
    /// The client went away without a word (a crash): a relaunch and `List` bring it back.
    Orphaned,
    /// The client let it go on purpose (its window closed): it waits for an explicit Attach.
    Detached,
    /// The user closed it: the child got SIGHUP and gets SIGKILL at `kill_at` if it ignores that.
    Closing {
        kill_at: Instant,
    },
    /// Closed and the child got SIGKILL, or had already exited; the session goes when the child is reaped.
    Closed,
}

enum Life {
    Running {
        master: OwnedFd,
    },
    /// Reaped; other processes may still hold the pty, so output can still arrive.
    ChildGone {
        master: OwnedFd,
        status: i32,
    },
    /// The pty hung up or was closed; the child is not reaped yet.
    PtyGone,
    Exited {
        status: i32,
    },
}

/// The session's systemd scope folder, read for an oomd kill when the child is reaped.
enum ScopeDir {
    None,
    /// systemd-run moves the child into `unit` before it execs the program; looked up again at `at`.
    Pending { unit: String, at: Instant, wait: Duration },
    Open(OwnedFd),
}

struct Session {
    child: Child,
    /// Polls readable when the child exits (os::exit_watch); None once the child is reaped.
    pidfd: Option<OwnedFd>,
    life: Life,
    scope: ScopeDir,
    /// Set when the child is reaped.
    cause: ExitCause,
    owner: Owner,
    snapshot: Snapshot,
    snapshot_offset: u64,
    /// Output from `snapshot_offset` on.
    tail: Vec<u8>,
    /// The tail has no ESC or BEL before this offset: a cut scans on from here.
    plain_to: u64,
    want_sent_at: u64,
    pace: ReadPace,
    last_read: Instant,
    workspace: u64,
    program: String,
    cwd: String,
    marks: MarkParser,
    command: ShellCommand,
    /// The last MAX_COMMANDS ended commands, oldest first.
    commands: VecDeque<CommandEntry>,
    /// The stream offset of the newest prompt's OSC 133 A that no command start has taken yet.
    prompt: Option<u64>,
    /// The root record of the program's OSC 7501 reports.
    status: Option<status::Status>,
    fg_checked: Option<Instant>,
    /// A foreground check waits for FG_INTERVAL to pass since the last one.
    fg_due: Option<Instant>,
    share: Share<Worker>,
    chat: Chat,
    /// The pty slave's st_rdev: only processes on it post to `chat`.
    tty: u64,
    /// The next frame round waits for this time.
    frames_at: Instant,
    /// The pty size at `snapshot_offset`.
    base_size: WinSize,
    /// Each later size change, at the read offset of the first output after it: a viewer's engine replays the tail
    /// at the sizes the output met.
    sizes: VecDeque<(u64, WinSize)>,
    /// Viewer input and status query replies not yet written to the pty, at most `MAX_INPUT` bytes.
    input: VecDeque<u8>,
    /// Viewer input in arrival order that cannot go to `input` yet: encoded input waits for the engine, and raw
    /// bytes behind it wait with it.
    pending: VecDeque<Pending>,
    input_seq: u64,
    /// The newest scrollback read of each client that the engine has not answered; a replacement engine gets them
    /// again. `ask` numbers the session's reads.
    history_asks: Vec<HistoryAsk>,
    history_seq: u64,
}

#[derive(Clone, Copy)]
struct HistoryAsk {
    client: ClientId,
    ask: u64,
    from: u64,
    count: u32,
}

enum Pending {
    Bytes { client: ClientId, bytes: Vec<u8> },
    Waiting { seq: u64, input: Input, client: ClientId },
}

impl Pending {
    fn len(&self) -> usize {
        match self {
            Pending::Bytes { bytes, .. } => bytes.len(),
            Pending::Waiting { input, .. } => input_len(input),
        }
    }

    fn client(&self) -> ClientId {
        match self {
            Pending::Bytes { client, .. } | Pending::Waiting { client, .. } => *client,
        }
    }
}

/// The most bytes an input can encode to, counted against `MAX_INPUT`: a paste gains its two bracket sequences, a
/// kitty-protocol key or a mouse report stays under 32.
fn input_len(input: &Input) -> usize {
    match input {
        Input::Paste { text, .. } => text.len() + 12,
        Input::Key(k) => k.text.len() + 32,
        Input::Mouse(_) => 32,
    }
}

/// Viewer input the holder dropped: the sender gets `InputDropped`.
type Dropped = Vec<(ClientId, u32)>;


/// The rest that lets the next read gather about COALESCE_TARGET bytes at the rate of this read,
/// which brought `n` bytes `since` the previous one; None when the writer is fast or was quiet.
fn coalesce_rest(n: usize, since: Duration, max: Duration) -> Option<Duration> {
    if since >= COALESCE_QUIET {
        return None;
    }
    let rest = since
        .mul_f64(COALESCE_TARGET as f64 / n.max(1) as f64)
        .min(max);
    (rest >= COALESCE_MIN).then_some(rest)
}

/// When the pty is read next.
#[derive(Clone, Copy)]
enum ReadPace {
    Now,
    After(Instant),
}

/// The screen state a client sent. A resting session's is packed: cells of plain text shrink 5 to 20 times.
enum Snapshot {
    /// `packed`: the blocks of `blob` packed so far.
    Plain { blob: Vec<u8>, packed: Vec<Vec<u8>> },
    Packed(Vec<Vec<u8>>),
}

impl Default for Snapshot {
    fn default() -> Self {
        Snapshot::new(Vec::new())
    }
}

impl Snapshot {
    fn new(blob: Vec<u8>) -> Self {
        Snapshot::Plain { blob, packed: Vec::new() }
    }

    fn bytes(&self) -> Vec<u8> {
        match self {
            Snapshot::Plain { blob, .. } => blob.clone(),
            Snapshot::Packed(blocks) => {
                let mut blob = Vec::with_capacity(blocks.len() * PACK_BLOCK);
                for block in blocks {
                    blob.extend(lz4_flex::block::decompress_size_prepended(block).expect("pack_block() made it"));
                }
                blob
            }
        }
    }

    fn pack_block(&mut self) {
        let Snapshot::Plain { blob, packed } = self else {
            return;
        };
        let mut rest = blob.chunks(PACK_BLOCK).skip(packed.len());
        if let Some(block) = rest.next() {
            packed.push(lz4_flex::block::compress_prepend_size(block));
        }
        if rest.next().is_none() {
            *self = Snapshot::Packed(std::mem::take(packed));
        }
    }
}

impl Session {
    fn read_offset(&self) -> u64 {
        self.snapshot_offset + self.tail.len() as u64
    }

    fn master(&self) -> Option<&OwnedFd> {
        match &self.life {
            Life::Running { master } | Life::ChildGone { master, .. } => Some(master),
            Life::PtyGone | Life::Exited { .. } => None,
        }
    }

    fn winsize(&self) -> WinSize {
        self.master()
            .and_then(|m| rustix::termios::tcgetwinsize(m).ok())
            .map(|w| WinSize {
                cols: w.ws_col,
                rows: w.ws_row,
                xpixel: w.ws_xpixel,
                ypixel: w.ws_ypixel,
            })
            .unwrap_or_default()
    }

    /// Records a pty size change before the output at `read_offset`; the viewers' engine follows it.
    fn note_size(&mut self) {
        let size = self.winsize();
        let last = self.sizes.back().map_or(self.base_size, |&(_, s)| s);
        if size.cols == 0 || size.rows == 0 || size == last {
            return;
        }
        // Every step counts, also two with no output between: each resize can reflow and scroll. Past the cap, a step
        // with no output since the last one replaces it (a client that resizes in a loop).
        let at = self.read_offset();
        let full = self.sizes.len() >= MAX_SIZE_STEPS;
        match self.sizes.back_mut() {
            Some(last) if full && last.0 == at => last.1 = size,
            _ => self.sizes.push_back((at, size)),
        }
        if let Some(engine) = self.share.engine() {
            engine.resize(size);
        }
    }

    /// Keeps `blob`, the state after every byte before `offset`, in place of the stored snapshot and the tail it
    /// covers. An offset outside the tail changes nothing.
    fn keep_snapshot(&mut self, offset: u64, blob: Vec<u8>) {
        if offset < self.snapshot_offset || offset > self.read_offset() {
            return;
        }
        self.tail.drain(..(offset - self.snapshot_offset) as usize);
        // The output up to a snapshot is MiBs; an idle session would keep that much for good.
        self.tail.shrink_to(READ_CHUNK);
        self.snapshot = Snapshot::new(blob);
        self.snapshot_offset = offset;
        self.trim_sizes();
    }

    /// When the session has rested long enough to give memory back; None while it has nothing to give.
    fn rest_at(&self, config: &Config) -> Option<Instant> {
        let plain = matches!(&self.snapshot, Snapshot::Plain { blob, .. } if !blob.is_empty());
        (plain || self.wants_rest_snapshot()).then(|| self.last_read + config.rest)
    }

    /// Asked once for a tail: a window that cannot encode a snapshot does not answer.
    fn wants_rest_snapshot(&self) -> bool {
        matches!(self.owner, Owner::Attached(_)) && self.tail.len() >= REST_TAIL && self.want_sent_at < self.read_offset()
    }

    /// Drops the size changes the snapshot covers.
    fn trim_sizes(&mut self) {
        while let Some(&(at, size)) = self.sizes.front()
            && at <= self.snapshot_offset
        {
            self.base_size = size;
            self.sizes.pop_front();
        }
    }

    fn size_owner_for(&self, client: ClientId) -> SizeOwner {
        match self.share.size() {
            Size::Window => SizeOwner::Window,
            Size::Viewer(c) if c == client => SizeOwner::You,
            Size::Viewer(_) => SizeOwner::Viewer,
        }
    }

    /// Bytes of viewer input queued in the holder.
    fn queued_input(&self) -> usize {
        self.input.len() + self.pending.iter().map(Pending::len).sum::<usize>()
    }

    fn queue_raw(&mut self, client: ClientId, bytes: Vec<u8>) {
        self.pending.push_back(Pending::Bytes { client, bytes });
        self.flush_pending();
    }

    /// Only for a viewer: a viewer exists exactly while the engine does.
    fn queue_encoded(&mut self, client: ClientId, input: Input) {
        self.input_seq += 1;
        let seq = self.input_seq;
        if let Some(engine) = self.share.engine() {
            engine.encode(seq, input.clone());
        }
        self.pending.push_back(Pending::Waiting { seq, input, client });
    }

    /// The engine's answer for input `seq`; returns what its sender hears when it sends nothing.
    fn on_encoded(&mut self, id: SessionId, seq: u64, result: Encoded) -> Option<(ClientId, HolderMsg)> {
        let entry = self.pending.iter_mut().find(|p| matches!(p, Pending::Waiting { seq: s, .. } if *s == seq))?;
        let Pending::Waiting { client, input, .. } = entry else { return None };
        let (client, len) = (*client, input_len(input) as u32);
        let (bytes, reply) = match result {
            Encoded::Bytes(bytes) => (bytes, None),
            Encoded::Unsafe => (Vec::new(), Some((client, HolderMsg::PasteUnsafe { id }))),
            Encoded::Failed => (Vec::new(), Some((client, HolderMsg::InputDropped { id, len }))),
        };
        *entry = Pending::Bytes { client, bytes };
        self.flush_pending();
        reply
    }

    /// Engine replies go ahead of input that waits for the engine, like the status query replies.
    fn queue_replies(&mut self, bytes: Vec<u8>) {
        // A program that never reads its replies must not grow the input.
        if self.queued_input() + bytes.len() <= MAX_INPUT {
            self.input.extend(bytes);
            self.write_input();
        }
    }

    fn flush_pending(&mut self) {
        while let Some(Pending::Bytes { .. }) = self.pending.front() {
            if let Some(Pending::Bytes { bytes, .. }) = self.pending.pop_front() {
                self.input.extend(bytes);
            }
        }
        self.write_input();
    }

    /// A new engine (a replacement) gets the work the old one had not answered.
    fn resend_engine_work(&mut self) {
        let Some(engine) = self.share.engine() else { return };
        for p in &self.pending {
            if let Pending::Waiting { seq, input, .. } = p {
                engine.encode(*seq, input.clone());
            }
        }
        for a in &self.history_asks {
            engine.history(a.client, a.ask, a.from, a.count);
        }
    }

    /// With the engine gone, waiting input and reads have no answer. The queue starts at waiting input (the bytes
    /// before it went out), so all of it is dropped, and raw bytes never pass a dropped key.
    fn after_engine_change(&mut self) -> Dropped {
        if self.share.engine_ref().is_some() {
            return Vec::new();
        }
        self.history_asks.clear();
        self.pending.drain(..).map(|p| (p.client(), p.len() as u32)).collect()
    }

    /// `Share::unview`; returns whether the size went back to the window, and the input dropped when nobody views.
    fn unview(&mut self, client: ClientId) -> (bool, Dropped) {
        let back = self.share.unview(client);
        self.history_asks.retain(|a| a.client != client);
        (back, self.after_engine_change())
    }

    /// `Commands` and `Chat` for each viewer that lacks part of them.
    // Frame acks do not pace them: a viewer whose queue is at `cap` waits, so a stalled one cannot grow it.
    fn log_sends(&mut self, id: SessionId, clients: &HashMap<ClientId, Client>, cap: usize) -> Vec<(ClientId, HolderMsg)> {
        let ready = |c| clients.get(&c).is_some_and(|c: &Client| c.queued < cap);
        let commands = &self.commands;
        let mut out: Vec<_> = self
            .share
            .log_sends(Log::Commands, ready)
            .into_iter()
            .map(|(client, after)| {
                let list = commands.iter().filter(|c| c.n > after).copied().collect();
                (client, HolderMsg::Commands { id, list })
            })
            .collect();
        let chat = &self.chat;
        out.extend(
            self.share
                .log_sends(Log::Chat, ready)
                .into_iter()
                .map(|(client, seen)| (client, HolderMsg::Chat { id, items: chat.since(seen) })),
        );
        out
    }

    fn end_share(&mut self) -> (Ended<Worker>, Dropped) {
        let ended = self.share.end();
        (ended, self.after_engine_change())
    }

    fn write_input(&mut self) {
        let master = match &self.life {
            Life::Running { master } | Life::ChildGone { master, .. } => master,
            Life::PtyGone | Life::Exited { .. } => {
                self.input.clear();
                return;
            }
        };
        while !self.input.is_empty() {
            match rustix::io::write(master, self.input.as_slices().0) {
                Ok(0) | Err(rustix::io::Errno::AGAIN) => break,
                Ok(n) => {
                    self.input.drain(..n);
                }
                Err(rustix::io::Errno::INTR) => {}
                Err(_) => self.input.clear(),
            }
        }
    }

    fn scope_due(&self) -> Option<Instant> {
        match self.scope {
            ScopeDir::Pending { at, .. } => Some(at),
            _ => None,
        }
    }

    /// Opens the scope folder once the child is in its unit; gives up once the child has left systemd-run
    /// (it moves before it execs), so a quiet program is found too and a failed move costs no more lookups.
    fn find_scope(&mut self, now: Instant) {
        let ScopeDir::Pending { unit, wait, .. } = &self.scope else { return };
        let pid = self.child.id();
        let execed = os::process_name(pid as i32).is_none_or(|name| name != "systemd-run");
        self.scope = match os::scope_dir(pid, unit) {
            Some(dir) => ScopeDir::Open(dir),
            None if execed => ScopeDir::None,
            None => ScopeDir::Pending {
                unit: unit.clone(),
                at: now + *wait,
                wait: (*wait * 2).min(SCOPE_WAIT_MAX),
            },
        };
    }

    fn on_reaped(&mut self, status: i32) {
        self.pidfd = None;
        if let ScopeDir::Open(dir) = &self.scope
            && let Some(processes) = os::oomd_kill(dir)
        {
            self.cause = ExitCause::OutOfMemory { processes, program: self.program.clone() };
        }
        self.scope = ScopeDir::None;
        self.life = match std::mem::replace(&mut self.life, Life::PtyGone) {
            Life::Running { master } => Life::ChildGone { master, status },
            Life::PtyGone => Life::Exited { status },
            other => other,
        };
    }

    /// Reads the foreground process name and the shell's folder; returns true when either changed.
    fn refresh_fg(&mut self, now: Instant) -> bool {
        self.fg_checked = Some(now);
        self.fg_due = None;
        let program = self
            .master()
            .and_then(|m| rustix::termios::tcgetpgrp(m).ok())
            .and_then(|pg| os::process_name(pg.as_raw_nonzero().get()));
        let cwd = os::process_cwd(self.child.id());
        let mut changed = false;
        // A gone process keeps the last known values.
        for (new, old) in [(program, &mut self.program), (cwd, &mut self.cwd)] {
            if let Some(new) = new
                && new != *old
            {
                *old = new;
                changed = true;
            }
        }
        changed
    }

    fn info(&self, id: SessionId) -> SessionInfo {
        SessionInfo {
            id,
            workspace: self.workspace,
            attached: matches!(self.owner, Owner::Attached(_)),
            program: self.program.clone(),
            cwd: self.cwd.clone(),
            command: match self.command {
                ShellCommand::None => LastCommand::None,
                ShellCommand::Running { .. } => LastCommand::Running,
                ShellCommand::Done(code) => LastCommand::Done(code),
            },
            status: self.status.clone(),
        }
    }

    fn on_hangup(&mut self) {
        self.life = match std::mem::replace(&mut self.life, Life::PtyGone) {
            Life::Running { .. } => Life::PtyGone,
            Life::ChildGone { status, .. } => Life::Exited { status },
            other => other,
        };
    }
}

/// The shell's command state from OSC 133 marks; `since` is when the holder read the start mark.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ShellCommand {
    None,
    /// `prompt`: the stream offset of the OSC 133 A of the prompt the command was typed at.
    Running { since: Instant, prompt: Option<u64> },
    Done(i32),
}

impl ShellCommand {
    /// The next state, and the exit code, run time and prompt offset when a running command ended. A start mark while
    /// a command runs (a nested shell's command) restarts it, so an end mark reports the command since the last start.
    fn on_mark(self, mark: LastCommand, now: Instant, prompt: Option<u64>) -> (ShellCommand, Option<(i32, Duration, Option<u64>)>) {
        match (self, mark) {
            (_, LastCommand::Running) => (ShellCommand::Running { since: now, prompt }, None),
            (ShellCommand::Running { since, prompt }, LastCommand::Done(code)) => {
                (ShellCommand::Done(code), Some((code, now - since, prompt)))
            }
            (_, LastCommand::Done(code)) => (ShellCommand::Done(code), None),
            (_, LastCommand::None) => (ShellCommand::None, None),
        }
    }
}

struct Outgoing {
    bytes: Vec<u8>,
    sent: usize,
    fd: Option<OwnedFd>,
}

struct Client {
    stream: UnixStream,
    inbuf: Vec<u8>,
    out: VecDeque<Outgoing>,
    queued: usize,
    watch: bool,
    /// From its `Hello`; 2 until then. `SizeChanged` goes only to version 3 and up.
    version: u32,
    /// The session this connection posted to, and whether it runs on that session's tty (its pid is fixed).
    posts_to: Option<(SessionId, bool)>,
}

impl Client {
    fn send(&mut self, msg: &HolderMsg, fd: Option<OwnedFd>) {
        let bytes = msg.encode_for(self.version);
        self.queued += bytes.len();
        self.out.push_back(Outgoing { bytes, sent: 0, fd });
    }

    /// Returns false when the peer is gone.
    fn flush(&mut self) -> bool {
        while let Some(head) = self.out.front_mut() {
            let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
            let mut control = SendAncillaryBuffer::new(&mut space);
            let fds;
            if let Some(fd) = &head.fd {
                fds = [fd.as_fd()];
                control.push(SendAncillaryMessage::ScmRights(&fds));
            }
            let iov = [IoSlice::new(&head.bytes[head.sent..])];
            match sendmsg(
                &self.stream,
                &iov,
                &mut control,
                os::SEND_FLAGS | SendFlags::DONTWAIT,
            ) {
                Ok(n) => {
                    head.fd = None;
                    head.sent += n;
                    self.queued -= n;
                    if head.sent == head.bytes.len() {
                        self.out.pop_front();
                    }
                }
                Err(rustix::io::Errno::AGAIN) => return true,
                Err(rustix::io::Errno::INTR) => {}
                Err(_) => return false,
            }
        }
        true
    }
}

/// Size changes kept for engine replays before steps with no output between merge.
const MAX_SIZE_STEPS: usize = 1024;

enum Event {
    Listener,
    Client(ClientId, PollFlags),
    Master(SessionId),
    MasterWritable(SessionId),
    Pidfd(SessionId),
    /// A viewer engine published a screen.
    Wake(SessionId),
    /// The engine of an ended session's viewers published.
    Ending(SessionId),
    /// A default launch finished.
    Launch,
}

/// A `SpawnView` waiting for its default launch.
struct PendingSpawn {
    client: ClientId,
    req: u32,
    size: WinSize,
    cwd: String,
    argv: Vec<String>,
    env: Vec<String>,
    workspace: u64,
}

/// An ended session's viewers; the session itself may be gone.
struct Ending {
    id: SessionId,
    status: i32,
    cause: ExitCause,
    viewers: Vec<ClientId>,
    seq: u64,
    worker: Worker,
}

pub struct Holder {
    config: Config,
    listener: UnixListener,
    clients: HashMap<ClientId, Client>,
    sessions: BTreeMap<SessionId, Session>,
    next_client: ClientId,
    next_session: SessionId,
    relaunch_at: Option<Instant>,
    /// Viewers of ended sessions, waiting for their engine's last screen before `Exited`.
    endings: Vec<Ending>,
    relaunches: VecDeque<Instant>,
    idle_since: Option<Instant>,
    workspaces: BTreeMap<u64, WorkspaceInfo>,
    next_workspace: u64,
    workspaces_seq: u64,
    /// The table changed since the last `Workspaces` went out.
    workspaces_dirty: bool,
    status_publish: StatusPublish,
    /// When the last table went out.
    published_at: Instant,
    launches: Launches<PendingSpawn>,
}

/// A program status change waits for its table until STATUS_INTERVAL has passed since the last one.
#[derive(Clone, Copy)]
enum StatusPublish {
    Quiet,
    Due(Instant),
}

impl Holder {
    pub fn new(listener: UnixListener, config: Config) -> std::io::Result<Self> {
        listener.set_nonblocking(true)?;
        Ok(Holder {
            config,
            listener,
            clients: HashMap::new(),
            sessions: BTreeMap::new(),
            next_client: 1,
            next_session: 1,
            relaunch_at: None,
            endings: Vec::new(),
            relaunches: VecDeque::new(),
            idle_since: Some(Instant::now()),
            workspaces: BTreeMap::new(),
            next_workspace: 1,
            workspaces_seq: 0,
            workspaces_dirty: false,
            status_publish: StatusPublish::Quiet,
            published_at: Instant::now(),
            launches: Launches::new()?,
        })
    }

    fn watched(&self) -> bool {
        self.clients.values().any(|c| c.watch)
    }

    /// Publishes when the table changed or a status change is due.
    fn publish_due(&mut self, now: Instant) {
        match self.status_publish {
            StatusPublish::Due(at) if at <= now => self.workspaces_dirty = true,
            StatusPublish::Due(_) | StatusPublish::Quiet => {}
        }
        if self.workspaces_dirty {
            self.publish();
        }
    }

    fn publish(&mut self) {
        self.workspaces_dirty = false;
        // Every table carries the current status.
        self.status_publish = StatusPublish::Quiet;
        self.published_at = Instant::now();
        if !self.watched() {
            return;
        }
        self.workspaces_seq += 1;
        let msg = HolderMsg::Workspaces {
            seq: self.workspaces_seq,
            workspaces: self.workspaces.values().cloned().collect(),
            sessions: self
                .sessions
                .iter()
                .filter(|(_, s)| {
                    matches!(
                        s.owner,
                        Owner::Attached(_) | Owner::Orphaned | Owner::Detached
                    )
                })
                .map(|(id, s)| s.info(*id))
                .collect(),
        };
        let mut gone = Vec::new();
        for (id, c) in self.clients.iter_mut().filter(|(_, c)| c.watch) {
            c.send(&msg, None);
            if !c.flush() {
                gone.push(*id);
            }
        }
        for id in gone {
            self.disconnect(id);
        }
    }

    /// Runs until the holder was idle for `idle_exit`.
    pub fn run(&mut self) -> std::io::Result<()> {
        loop {
            let now = Instant::now();
            if self.relaunch_at.is_some_and(|at| at <= now) {
                self.relaunch_at = None;
                self.relaunch(now);
            }
            for s in self.sessions.values_mut() {
                if let ReadPace::After(at) = s.pace
                    && at <= now
                {
                    s.pace = ReadPace::Now;
                }
                if let Owner::Closing { kill_at } = s.owner
                    && kill_at <= now
                {
                    if s.pidfd.is_some() {
                        let _ =
                            rustix::process::kill_process(Pid::from_child(&s.child), Signal::KILL);
                    }
                    s.owner = Owner::Closed;
                }
                if s.fg_due.is_some_and(|at| at <= now) && s.refresh_fg(now) {
                    self.workspaces_dirty = true;
                }
                if s.scope_due().is_some_and(|at| at <= now) {
                    s.find_scope(now);
                }
            }
            self.rest_sessions(now);
            self.publish_due(now);
            self.send_frames(now);
            let frames_at =
                self.sessions.values().filter(|s| s.share.wants_frames()).map(|s| s.frames_at).min();
            let fg_at = self.sessions.values().filter_map(|s| s.fg_due).min();
            let kill_at = self
                .sessions
                .values()
                .filter_map(|s| match s.owner {
                    Owner::Closing { kill_at } => Some(kill_at),
                    _ => None,
                })
                .min();
            let idle_deadline = self
                .idle_since
                .zip(self.config.idle_exit)
                .map(|(since, d)| since + d);
            if idle_deadline.is_some_and(|at| at <= now) {
                return Ok(());
            }
            let read_at = self
                .sessions
                .values()
                .filter_map(|s| match s.pace {
                    ReadPace::After(at) => Some(at),
                    ReadPace::Now => None,
                })
                .min();
            let status_at = match self.status_publish {
                StatusPublish::Due(at) => Some(at),
                StatusPublish::Quiet => None,
            };
            let scope_at = self.sessions.values().filter_map(Session::scope_due).min();
            let rest_at = self.sessions.values().filter_map(|s| s.rest_at(&self.config)).min();
            let deadline = [self.relaunch_at, idle_deadline, kill_at, read_at, fg_at, frames_at, status_at, scope_at, rest_at]
                .into_iter()
                .flatten()
                .min();
            let events = self.wait(deadline.map(|at| at.saturating_duration_since(now)))?;
            for event in events {
                self.handle(event);
            }
            self.publish_due(Instant::now());
            self.idle_since = match (
                self.clients.is_empty() && self.sessions.is_empty(),
                self.idle_since,
            ) {
                (true, None) => Some(Instant::now()),
                (true, since) => since,
                (false, _) => None,
            };
        }
    }

    /// An attached session never waits for the tail cap: a snapshot can be impossible until the
    /// child gets further (an escape sequence longer than the client keeps), so `read_master` drops
    /// the oldest tail instead.
    fn paused(&self, s: &Session) -> bool {
        match s.owner {
            Owner::Attached(c) => self
                .clients
                .get(&c)
                .is_some_and(|c| c.queued >= self.config.client_queue_cap),
            Owner::Orphaned | Owner::Detached | Owner::Closing { .. } | Owner::Closed => {
                s.tail.len() >= self.config.tail_cap
            }
        }
    }

    fn wait(&self, timeout: Option<Duration>) -> std::io::Result<Vec<Event>> {
        let mut fds = vec![PollFd::new(&self.listener, PollFlags::IN)];
        let mut kinds = vec![Event::Listener];
        for (id, c) in &self.clients {
            let flags = if c.out.is_empty() {
                PollFlags::IN
            } else {
                PollFlags::IN | PollFlags::OUT
            };
            fds.push(PollFd::new(&c.stream, flags));
            kinds.push(Event::Client(*id, PollFlags::empty()));
        }
        for (id, s) in &self.sessions {
            if let Some(master) = s
                .master()
                .filter(|_| matches!(s.pace, ReadPace::Now) && !self.paused(s))
            {
                fds.push(PollFd::new(master, PollFlags::IN));
                kinds.push(Event::Master(*id));
            }
            if let Some(master) = s.master().filter(|_| !s.input.is_empty()) {
                fds.push(PollFd::new(master, PollFlags::OUT));
                kinds.push(Event::MasterWritable(*id));
            }
            if let Some(pidfd) = &s.pidfd {
                fds.push(PollFd::new(pidfd, PollFlags::IN));
                kinds.push(Event::Pidfd(*id));
            }
            if let Some(worker) = s.share.engine_ref() {
                fds.push(PollFd::from_borrowed_fd(worker.wake_fd(), PollFlags::IN));
                kinds.push(Event::Wake(*id));
            }
        }
        for e in &self.endings {
            fds.push(PollFd::from_borrowed_fd(e.worker.wake_fd(), PollFlags::IN));
            kinds.push(Event::Ending(e.id));
        }
        fds.push(PollFd::from_borrowed_fd(self.launches.wake_fd(), PollFlags::IN));
        kinds.push(Event::Launch);
        let timeout = timeout.map(|d| Timespec {
            tv_sec: d.as_secs() as i64,
            tv_nsec: d.subsec_nanos() as i64,
        });
        match poll(&mut fds, timeout.as_ref()) {
            Ok(_) | Err(rustix::io::Errno::INTR) => {}
            Err(e) => return Err(e.into()),
        }
        Ok(fds
            .iter()
            .zip(kinds)
            .filter(|(fd, _)| !fd.revents().is_empty())
            .map(|(fd, kind)| match kind {
                Event::Client(id, _) => Event::Client(id, fd.revents()),
                other => other,
            })
            .collect())
    }

    fn handle(&mut self, event: Event) {
        match event {
            Event::Listener => self.accept(),
            Event::Client(id, revents) => {
                let alive = (!revents.contains(PollFlags::IN) || self.read_client(id))
                    && self.clients.get_mut(&id).is_some_and(|c| c.flush());
                if !alive {
                    self.disconnect(id);
                }
            }
            Event::Master(id) => {
                self.read_master(id);
            }
            Event::MasterWritable(id) => {
                if let Some(s) = self.sessions.get_mut(&id) {
                    s.write_input();
                }
            }
            Event::Pidfd(id) => self.reap(id),
            Event::Wake(id) => {
                let Some(s) = self.sessions.get_mut(&id) else {
                    return;
                };
                let Some(worker) = s.share.engine() else {
                    return;
                };
                worker.take_wake();
                let phase = worker.phase();
                let mut replies = Vec::new();
                for answer in worker.take_answers() {
                    match answer {
                        Answer::Encoded { seq, result } => replies.extend(s.on_encoded(id, seq, result)),
                        // A window that attached meanwhile keeps its own, fuller snapshot.
                        Answer::Snapshot { offset, blob } => {
                            if !matches!(s.owner, Owner::Attached(_)) {
                                s.keep_snapshot(offset, blob);
                            }
                        }
                        Answer::Replies(bytes) => s.queue_replies(bytes),
                        Answer::History { client, ask, from, total, lines } => {
                            // Only the client's newest read is answered; an older one it replaced is not.
                            if let Some(i) = s.history_asks.iter().position(|a| a.client == client && a.ask == ask) {
                                s.history_asks.swap_remove(i);
                                replies.push((client, HolderMsg::History { id, from, total, lines }));
                            }
                        }
                    }
                }
                if phase != Phase::Failed {
                    s.share.changed();
                }
                for (client, msg) in replies {
                    self.send(client, &msg, None);
                }
                match phase {
                    Phase::Failed => self.fail_viewers(id),
                    // A session paused at its tail cap reads nothing, so a ready engine asks here.
                    Phase::Ready => self.maybe_want_snapshot(id),
                    Phase::Starting | Phase::Settled => {}
                }
            }
            Event::Ending(id) => self.finish_ending(id),
            Event::Launch => {
                for (p, launch) in self.launches.take() {
                    // A client that left meanwhile gets nothing; its ids are never reused.
                    if !self.clients.contains_key(&p.client) {
                        continue;
                    }
                    match launch {
                        Ok(l) => {
                            let (argv, env) = l.complete(p.argv, p.env);
                            self.spawn_view(p.client, p.req, p.size, &p.cwd, &argv, &env, p.workspace);
                        }
                        Err(message) => self.send(p.client, &HolderMsg::SpawnFailed { req: p.req, message }, None),
                    }
                }
            }
        }
    }

    fn accept(&mut self) {
        while let Ok((stream, _)) = self.listener.accept() {
            let same_user = os::peer_uid(&stream) == Some(rustix::process::getuid().as_raw());
            if !same_user || os::prepare_stream(&stream).is_err() || stream.set_nonblocking(true).is_err() {
                continue;
            }
            let id = self.next_client;
            self.next_client += 1;
            self.clients.insert(
                id,
                Client {
                    stream,
                    inbuf: Vec::new(),
                    out: VecDeque::new(),
                    queued: 0,
                    watch: false,
                    posts_to: None,
                    version: 2,
                },
            );
        }
    }

    /// Returns false when the client hung up or broke the protocol.
    fn read_client(&mut self, id: ClientId) -> bool {
        let Some(client) = self.clients.get_mut(&id) else {
            return false;
        };
        let mut buf = [0u8; READ_CHUNK];
        let mut ok = true;
        loop {
            match client.stream.read(&mut buf) {
                Ok(0) => {
                    ok = false;
                    break;
                }
                Ok(n) => client.inbuf.extend_from_slice(&buf[..n]),
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                Err(_) => {
                    ok = false;
                    break;
                }
            }
        }
        // Frames that came before a hang-up still count: a client sends its last Snapshot or Close and then exits.
        // A client that exits with unread output resets the socket (ECONNRESET), not EOF.
        let inbuf = std::mem::take(&mut client.inbuf);
        let mut pos = 0;
        loop {
            match split_frame(&inbuf[pos..]) {
                Ok(Some((tag, payload, used))) => {
                    pos += used;
                    match ClientMsg::decode(tag, payload) {
                        Ok(msg) => self.on_message(id, msg),
                        Err(_) => {
                            ok = false;
                            break;
                        }
                    }
                }
                Ok(None) => break,
                Err(_) => {
                    ok = false;
                    break;
                }
            }
        }
        if let Some(client) = self.clients.get_mut(&id) {
            client.inbuf = inbuf[pos..].to_vec();
        }
        ok
    }

    /// One frame round for each session whose viewers may lack its newest screen and whose interval passed.
    fn send_frames(&mut self, now: Instant) {
        let mut out = Vec::new();
        let cap = self.config.client_queue_cap;
        for (id, s) in &mut self.sessions {
            if s.frames_at <= now && s.share.wants_frames() {
                let frames = s.share.frames();
                out.extend(s.log_sends(*id, &self.clients, cap));
                // Also after an empty round: commands held for a full queue retry next round, not in a busy loop.
                s.frames_at = now + FRAME_INTERVAL;
                out.extend(frames.into_iter().map(|(client, frame)| (client, HolderMsg::Frame { id: *id, frame })));
            }
        }
        for (client, msg) in out {
            self.send(client, &msg, None);
        }
    }

    /// The viewers of a session that ends get its last screen, then Exited, once their engine has parsed all
    /// output; the holder loop does not wait for that.
    fn end_viewers(&mut self, id: SessionId, status: i32) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        let cause = s.cause.clone();
        let done = s.chat.end();
        s.share.set_newest(Log::Chat, s.chat.rev());
        // The share ends now, so every viewer gets the last logs (the chat is bounded by chat::MAX_BYTES).
        let commands = s.log_sends(id, &self.clients, usize::MAX);
        let (Ended { viewers, engine, seq }, dropped) = s.end_share();
        self.chat_effects(done);
        for (client, msg) in commands {
            self.send(client, &msg, None);
        }
        self.send_dropped(id, dropped);
        let Some(mut worker) = engine else {
            return;
        };
        worker.settle();
        self.endings.push(Ending { id, status, cause, viewers, seq, worker });
        self.finish_ending(id);
    }

    /// `client` no longer waits for the end of session `only` (every session when None); an ending nobody waits
    /// for drops its worker.
    fn leave_endings(&mut self, client: ClientId, only: Option<SessionId>) {
        for e in self.endings.iter_mut().filter(|e| only.is_none_or(|id| id == e.id)) {
            e.viewers.retain(|&v| v != client);
        }
        self.endings.retain(|e| !e.viewers.is_empty());
    }

    fn finish_ending(&mut self, id: SessionId) {
        let Some(i) = self.endings.iter().position(|e| e.id == id) else {
            return;
        };
        let e = &self.endings[i];
        e.worker.take_wake();
        let last = match e.worker.phase() {
            Phase::Starting | Phase::Ready => return,
            Phase::Settled => e.worker.settled(),
            Phase::Failed => None,
        };
        let Ending { status, cause, viewers, seq, .. } = self.endings.swap_remove(i);
        let frame = last.map(|screen| screen.diff(None, seq));
        let exited = HolderMsg::Exited { id, status, cause };
        for viewer in viewers {
            if let Some(frame) = &frame {
                self.send(viewer, &HolderMsg::Frame { id, frame: frame.clone() }, None);
            }
            self.send(viewer, &exited, None);
        }
    }

    /// The viewers' engine failed: each viewer gets ViewFailed, and a size a viewer held goes back to the window.
    fn fail_viewers(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        let size_back = s.share.size() != Size::Window;
        let (ended, dropped) = s.end_share();
        self.send_dropped(id, dropped);
        for viewer in ended.viewers {
            self.send(viewer, &HolderMsg::ViewFailed { id }, None);
        }
        if size_back {
            self.send_size(id);
        }
    }

    fn send_dropped(&mut self, id: SessionId, dropped: Dropped) {
        for (client, len) in dropped {
            self.send(client, &HolderMsg::InputDropped { id, len }, None);
        }
    }

    /// A post from `client` goes into the session's chat only when the client runs on the session's pty; every post
    /// gets `Posted`, and an `Ask` then waits for `AskAnswer` or `AskDone`.
    fn agent_post(&mut self, client: ClientId, id: SessionId, post: ChatPost) {
        let ask = matches!(post, ChatPost::Ask { .. });
        let on_tty = |c: &mut Client, s: &Session| match c.posts_to {
            Some((sid, ok)) if sid == id => ok,
            _ => {
                let ok = os::peer_on_tty(&c.stream, s.tty);
                c.posts_to = Some((id, ok));
                ok
            }
        };
        let effects = match self.sessions.get_mut(&id) {
            Some(s) if self.clients.get_mut(&client).is_some_and(|c| on_tty(c, s)) => {
                let effects = s.chat.post(client, post);
                s.share.set_newest(Log::Chat, s.chat.rev());
                effects
            }
            _ if ask => vec![Effect::AskDone(client)],
            _ => Vec::new(),
        };
        self.send(client, &HolderMsg::Posted, None);
        self.chat_effects(effects);
    }

    fn chat_effects(&mut self, effects: Vec<Effect>) {
        for e in effects {
            match e {
                Effect::AskDone(asker) => self.send(asker, &HolderMsg::AskDone, None),
                Effect::AskAnswer { asker, choice } => self.send(asker, &HolderMsg::AskAnswer { choice }, None),
            }
        }
    }

    fn send(&mut self, client: ClientId, msg: &HolderMsg, fd: Option<OwnedFd>) {
        if let Some(c) = self.clients.get_mut(&client) {
            c.send(msg, fd);
        }
    }


    fn on_message(&mut self, client: ClientId, msg: ClientMsg) {
        if !matches!(
            msg,
            ClientMsg::Snapshot { .. }
                | ClientMsg::List
                | ClientMsg::Hello { .. }
                | ClientMsg::View { .. }
                | ClientMsg::Unview { .. }
                | ClientMsg::Input { .. }
                | ClientMsg::TakeSize { .. }
                | ClientMsg::ReleaseSize { .. }
                | ClientMsg::FrameAck { .. }
                | ClientMsg::History { .. }
                | ClientMsg::Key { .. }
                | ClientMsg::Mouse { .. }
                | ClientMsg::Paste { .. }
                | ClientMsg::AgentPost { .. }
                | ClientMsg::AnswerAsk { .. }
        ) {
            self.workspaces_dirty = true;
        }
        match msg {
            ClientMsg::Spawn {
                req,
                size,
                cwd,
                argv,
                env,
            } => match self.spawn(size, &cwd, &argv, &env) {
                Ok((session, fd)) => {
                    let id = self.next_session;
                    self.next_session += 1;
                    self.sessions.insert(
                        id,
                        Session {
                            owner: Owner::Attached(client),
                            ..session
                        },
                    );
                    self.send(client, &HolderMsg::Spawned { req, id }, Some(fd));
                }
                Err(e) => self.send(
                    client,
                    &HolderMsg::SpawnFailed {
                        req,
                        message: e.to_string(),
                    },
                    None,
                ),
            },
            ClientMsg::SpawnView { req, size, cwd, argv, env, workspace } => {
                if !argv.is_empty() && !env.is_empty() {
                    return self.spawn_view(client, req, size, &cwd, &argv, &env, workspace);
                }
                let failed = match &self.config.launch {
                    Some(helper) => self
                        .launches
                        .start(helper, PendingSpawn { client, req, size, cwd, argv, env, workspace })
                        .err()
                        .map(|(_, message)| message),
                    None => Some("this holder has no default launch".to_string()),
                };
                if let Some(message) = failed {
                    self.send(client, &HolderMsg::SpawnFailed { req, message }, None);
                }
            }
            ClientMsg::Attach { id } => self.attach(client, id),
            ClientMsg::View { id } => {
                self.view(client, id);
            }
            ClientMsg::AgentPost { id, post } => self.agent_post(client, id, post),
            ClientMsg::AnswerAsk { id, n, choice } => {
                let Some(s) = self.sessions.get_mut(&id).filter(|s| s.share.is_viewer(client)) else {
                    return;
                };
                let effect = s.chat.answer(n, choice);
                s.share.set_newest(Log::Chat, s.chat.rev());
                self.chat_effects(effect.into_iter().collect());
            }
            ClientMsg::History { id, from, count } => self.history(client, id, from, count),
            ClientMsg::Key { id, key, mods, action, text } => {
                self.encoded_input(client, id, Input::Key(KeyEvent { key, mods, action, text }));
            }
            ClientMsg::Mouse { id, action, button, mods, x, y } => {
                self.encoded_input(client, id, Input::Mouse(MouseEvent { action, button, mods, x, y }));
            }
            ClientMsg::Paste { id, text, force } => self.encoded_input(client, id, Input::Paste { text, force }),
            ClientMsg::FrameAck { id, seq } => {
                if let Some(s) = self.sessions.get_mut(&id) {
                    s.share.ack(client, seq);
                }
            }
            ClientMsg::Unview { id } => {
                self.leave_endings(client, Some(id));
                let Some((back, dropped)) = self.sessions.get_mut(&id).map(|s| s.unview(client)) else {
                    return;
                };
                self.send_dropped(id, dropped);
                if back {
                    self.send_size(id);
                }
            }
            ClientMsg::Input { id, bytes } => self.input(client, id, bytes),
            ClientMsg::TakeSize { id, size } => self.take_size(client, id, size),
            ClientMsg::ReleaseSize { id } => {
                // The window hears the size is back and sends its own.
                if self.sessions.get_mut(&id).is_some_and(|s| s.share.release_size(client)) {
                    self.send_size(id);
                }
            }
            ClientMsg::Snapshot { id, offset, blob } => {
                if let Some(s) = self
                    .sessions
                    .get_mut(&id)
                    .filter(|s| matches!(s.owner, Owner::Attached(c) if c == client))
                {
                    s.keep_snapshot(offset, blob);
                }
            }
            ClientMsg::Close { id } => {
                if self
                    .sessions
                    .get(&id)
                    .is_some_and(|s| matches!(s.owner, Owner::Attached(c) if c == client) || s.share.is_viewer(client))
                {
                    // A window that did not close it hears the end, as on CloseWorkspace.
                    if let Some(Owner::Attached(c)) = self.sessions.get(&id).map(|s| &s.owner)
                        && *c != client
                    {
                        let c = *c;
                        self.send(c, &HolderMsg::Exited { id, status: 1, cause: ExitCause::Normal }, None);
                    }
                    self.hang_up(id);
                }
            }
            ClientMsg::Detach { id } => {
                if let Some(s) = self
                    .sessions
                    .get_mut(&id)
                    .filter(|s| matches!(s.owner, Owner::Attached(c) if c == client))
                {
                    s.owner = Owner::Detached;
                }
                self.finish_if_exited(id);
            }
            ClientMsg::Watch => {
                if let Some(c) = self.clients.get_mut(&client) {
                    c.watch = true;
                }
                let now = Instant::now();
                for s in self
                    .sessions
                    .values_mut()
                    .filter(|s| s.fg_checked.is_none())
                {
                    s.refresh_fg(now);
                }
            }
            ClientMsg::PutWorkspace {
                req,
                id,
                name,
                root,
                symbol,
            } => {
                let id = if id == 0 || !self.workspaces.contains_key(&id) {
                    self.next_workspace += 1;
                    self.next_workspace - 1
                } else {
                    id
                };
                self.workspaces.insert(
                    id,
                    WorkspaceInfo {
                        id,
                        name,
                        root,
                        symbol,
                    },
                );
                self.send(client, &HolderMsg::WorkspacePut { req, id }, None);
            }
            ClientMsg::CloseWorkspace { id } => {
                let ids: Vec<_> = self
                    .sessions
                    .iter()
                    .filter(|(_, s)| {
                        s.workspace == id
                            && matches!(
                                s.owner,
                                Owner::Attached(_) | Owner::Orphaned | Owner::Detached
                            )
                    })
                    .map(|(sid, _)| *sid)
                    .collect();
                for sid in ids {
                    if let Some(Owner::Attached(c)) = self.sessions.get(&sid).map(|s| &s.owner) {
                        // Raw wait status of a child killed by SIGHUP.
                        let c = *c;
                        self.send(c, &HolderMsg::Exited { id: sid, status: 1, cause: ExitCause::Normal }, None);
                    }
                    self.hang_up(sid);
                }
                self.workspaces.remove(&id);
            }
            ClientMsg::SetWorkspace { id, workspace } => {
                if let Some(s) = self.sessions.get_mut(&id)
                    && (workspace == 0 || self.workspaces.contains_key(&workspace))
                {
                    s.workspace = workspace;
                }
            }
            ClientMsg::List => {
                let ids = self
                    .sessions
                    .iter()
                    .filter(|(_, s)| matches!(s.owner, Owner::Orphaned))
                    .map(|(id, _)| *id)
                    .collect();
                self.send(client, &HolderMsg::Orphans { ids }, None);
            }
            ClientMsg::Hello { version } if version < crate::proto::MIN_VERSION => {
                // The poll loop drops the client at its hang-up.
                if let Some(c) = self.clients.get(&client) {
                    let _ = c.stream.shutdown(std::net::Shutdown::Both);
                }
            }
            ClientMsg::Hello { version } => {
                if let Some(c) = self.clients.get_mut(&client) {
                    c.version = version.min(crate::proto::VERSION);
                }
                self.send(
                    client,
                    &HolderMsg::Version {
                        version: crate::proto::VERSION,
                        min: crate::proto::MIN_VERSION,
                    },
                    None,
                );
            }
        }
    }

    /// The user closed the session: SIGHUP now, SIGKILL after the grace period.
    fn hang_up(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        // Closed already: a second Close must not postpone the SIGKILL the first one armed.
        if matches!(s.owner, Owner::Closing { .. } | Owner::Closed) {
            return;
        }
        s.owner = Owner::Closed;
        if s.pidfd.is_some() {
            let _ = rustix::process::kill_process(Pid::from_child(&s.child), Signal::HUP);
            s.owner = Owner::Closing {
                kill_at: Instant::now() + self.config.close_grace,
            };
        } else {
            hang_up_session(s.child.id());
        }
        s.on_hangup();
        s.tail = Vec::new();
        s.snapshot = Snapshot::default();
        self.drop_if_done(id);
    }

    #[allow(clippy::too_many_arguments)]
    fn spawn_view(&mut self, client: ClientId, req: u32, size: WinSize, cwd: &str, argv: &[String], env: &[String], workspace: u64) {
        match self.spawn(size, cwd, argv, env) {
            // The fd is for a window; the session gets one when a window attaches it.
            Ok((session, _fd)) => {
                let id = self.next_session;
                self.next_session += 1;
                // The workspace may have closed while a default launch ran.
                let workspace = if self.workspaces.contains_key(&workspace) { workspace } else { 0 };
                self.sessions.insert(id, Session { owner: Owner::Detached, workspace, ..session });
                self.workspaces_dirty = true;
                self.send(client, &HolderMsg::SpawnedView { req, id }, None);
                // No one could reach a session whose first view failed.
                if !self.view(client, id) {
                    self.hang_up(id);
                }
            }
            Err(e) => self.send(client, &HolderMsg::SpawnFailed { req, message: e.to_string() }, None),
        }
    }

    fn spawn(
        &self,
        size: WinSize,
        cwd: &str,
        argv: &[String],
        env: &[String],
    ) -> std::io::Result<(Session, OwnedFd)> {
        let program = argv.first().ok_or(std::io::ErrorKind::InvalidInput)?;
        let master =
            rustix::pty::openpt(rustix::pty::OpenptFlags::RDWR | rustix::pty::OpenptFlags::NOCTTY)?;
        rustix::pty::grantpt(&master)?;
        rustix::pty::unlockpt(&master)?;
        let name = rustix::pty::ptsname(&master, Vec::new())?;
        let slave = rustix::fs::open(
            name.as_c_str(),
            OFlags::RDWR | OFlags::NOCTTY | OFlags::CLOEXEC,
            Mode::empty(),
        )?;
        let tty = os::tty_id(rustix::fs::fstat(&slave)?.st_rdev);
        rustix::termios::tcsetwinsize(
            &slave,
            rustix::termios::Winsize {
                ws_row: size.rows,
                ws_col: size.cols,
                ws_xpixel: size.xpixel,
                ws_ypixel: size.ypixel,
            },
        )?;
        rustix::io::fcntl_setfd(&master, rustix::io::FdFlags::CLOEXEC)?;
        rustix::fs::fcntl_setfl(&master, OFlags::NONBLOCK)?;

        let unit = self
            .config
            .scope
            .as_ref()
            .map(|prefix| format!("{prefix}-{}s{}.scope", std::process::id(), self.next_session));
        // systemd-run --scope execs the program in this process, so the child pid, session and tty stay the same.
        let mut cmd = match &unit {
            Some(unit) => {
                let mut cmd = Command::new("systemd-run");
                cmd.args([
                    "--user",
                    "--scope",
                    "--quiet",
                    "--collect",
                    "--expand-environment=no",
                    "--slice=app.slice",
                    // Jobs typed in a terminal yield to visible apps (QoS T1 = 100) and to launches.
                    "--property=CPUWeight=50",
                    "--property=IOWeight=50",
                    // An OOM-killed job ends alone; systemd's default stop would kill the tab's shell with it.
                    "--property=OOMPolicy=continue",
                ])
                .arg(format!("--unit={unit}"))
                .arg("--")
                .args(argv);
                cmd
            }
            None => {
                let mut cmd = Command::new(program);
                cmd.args(&argv[1..]);
                cmd
            }
        };
        cmd.env_clear()
            .envs(
                env.iter()
                    .filter_map(|kv| kv.split_once('='))
                    .map(|(k, v)| (OsString::from(k), OsString::from_vec(v.into()))),
            )
            .env("ANDROMEDA_TERM_SESSION", self.next_session.to_string())
            .stdin(Stdio::from(slave.try_clone()?))
            .stdout(Stdio::from(slave.try_clone()?))
            .stderr(Stdio::from(slave));
        if !cwd.is_empty() {
            cmd.current_dir(cwd);
        }
        // SAFETY: signal, setsid and ioctl are async-signal-safe and touch no memory of the parent.
        #[allow(unsafe_code)]
        unsafe {
            cmd.pre_exec(|| {
                // A holder started from a script inherits ignored SIGINT/SIGQUIT; the shell must start with defaults.
                for sig in 1..=os::max_signal() {
                    libc::signal(sig, libc::SIG_DFL);
                }
                rustix::process::setsid()?;
                rustix::process::ioctl_tiocsctty(std::os::fd::BorrowedFd::borrow_raw(0))?;
                Ok(())
            });
        }
        let child = cmd.spawn()?;
        let pidfd = os::exit_watch(&child)?;
        let client_fd = rustix::io::fcntl_dupfd_cloexec(&master, 0)?;
        Ok((
            Session {
                child,
                pidfd: Some(pidfd),
                life: Life::Running { master },
                scope: unit.map_or(ScopeDir::None, |unit| ScopeDir::Pending {
                    unit,
                    at: Instant::now() + SCOPE_WAIT_MIN,
                    wait: SCOPE_WAIT_MIN * 2,
                }),
                cause: ExitCause::Normal,
                owner: Owner::Orphaned,
                snapshot: Snapshot::default(),
                snapshot_offset: 0,
                plain_to: 0,
                tail: Vec::new(),
                want_sent_at: 0,
                pace: ReadPace::Now,
                last_read: Instant::now(),
                workspace: 0,
                program: String::new(),
                cwd: String::new(),
                marks: MarkParser::default(),
                command: ShellCommand::None,
                commands: VecDeque::new(),
                prompt: None,
                status: None,
                fg_checked: None,
                fg_due: None,
                share: Share::default(),
                frames_at: Instant::now(),
                base_size: size,
                sizes: VecDeque::new(),
                input: VecDeque::new(),
                pending: VecDeque::new(),
                input_seq: 0,
                history_asks: Vec::new(),
                history_seq: 0,
                chat: Chat::default(),
                tty,
            },
            client_fd,
        ))
    }

    fn attach(&mut self, client: ClientId, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id).filter(|s| {
            matches!(s.owner, Owner::Orphaned | Owner::Detached) && !s.share.is_viewer(client)
        }) else {
            self.send(client, &HolderMsg::AttachFailed { id }, None);
            return;
        };
        let fd = s
            .master()
            .map(|m| rustix::io::fcntl_dupfd_cloexec(m, 0))
            .transpose()
            .ok()
            .flatten();
        s.owner = Owner::Attached(client);
        let attached = HolderMsg::Attached {
            id,
            offset: s.snapshot_offset,
            snapshot: s.snapshot.bytes(),
            tail: s.tail.clone(),
        };
        let exited = match s.life {
            Life::Exited { status } => Some(HolderMsg::Exited { id, status, cause: s.cause.clone() }),
            _ => None,
        };
        self.send(client, &attached, fd);
        self.send_size_to(client, id);
        if let Some(exited) = exited {
            self.send(client, &exited, None);
        }
        // Reaped while no client held it, with a background job still holding the pty: the exit is reported now,
        // as reap() does for an attached session, instead of showing a live session with a dead shell.
        if self.end_child_gone(id) {
            self.finish_if_exited(id);
        }
        self.maybe_want_snapshot(id);
    }

    /// Returns false when it answered ViewFailed.
    fn view(&mut self, client: ClientId, id: SessionId) -> bool {
        let Some(s) = self.sessions.get_mut(&id).filter(|s| {
            !matches!(s.owner, Owner::Attached(c) if c == client)
                && !matches!(s.owner, Owner::Closing { .. } | Owner::Closed)
                && matches!(s.life, Life::Running { .. } | Life::ChildGone { .. })
        }) else {
            self.send(client, &HolderMsg::ViewFailed { id }, None);
            return false;
        };
        let resizes = s.sizes.iter().map(|&(at, size)| ((at - s.snapshot_offset) as usize, size)).collect();
        let start = || Worker::start(s.snapshot.bytes(), s.base_size, s.tail.clone(), s.snapshot_offset, resizes);
        if s.share.view(client, start) == Viewed::NoEngine {
            self.send(client, &HolderMsg::ViewFailed { id }, None);
            return false;
        }
        let viewing = HolderMsg::Viewing {
            id,
            size: s.winsize(),
            owner: s.size_owner_for(client),
        };
        self.send(client, &viewing, None);
        true
    }

    fn input(&mut self, client: ClientId, id: SessionId, bytes: Vec<u8>) {
        let Some(s) = self
            .sessions
            .get_mut(&id)
            .filter(|s| s.share.is_viewer(client))
        else {
            return;
        };
        if s.queued_input() + bytes.len() > MAX_INPUT {
            let len = bytes.len() as u32;
            self.send(client, &HolderMsg::InputDropped { id, len }, None);
            return;
        }
        s.queue_raw(client, bytes);
    }

    /// A viewer's key, mouse event or paste: the engine encodes it with the modes of the output read before it.
    fn encoded_input(&mut self, client: ClientId, id: SessionId, input: Input) {
        let Some(s) = self.sessions.get_mut(&id).filter(|s| s.share.is_viewer(client)) else {
            return;
        };
        let len = input_len(&input);
        if s.queued_input() + len > MAX_INPUT {
            self.send(client, &HolderMsg::InputDropped { id, len: len as u32 }, None);
            return;
        }
        s.queue_encoded(client, input);
    }

    fn history(&mut self, client: ClientId, id: SessionId, from: u64, count: u32) {
        let Some(s) = self.sessions.get_mut(&id).filter(|s| s.share.is_viewer(client)) else {
            return;
        };
        s.history_seq += 1;
        let ask = HistoryAsk { client, ask: s.history_seq, from, count };
        if let Some(engine) = s.share.engine() {
            engine.history(client, ask.ask, from, count);
        }
        match s.history_asks.iter_mut().find(|a| a.client == client) {
            Some(old) => *old = ask,
            None => s.history_asks.push(ask),
        }
    }

    /// The pty size of a version 3 session changes only here. The fd client's take applies only while no viewer
    /// owns the size. A take that cannot apply answers the sender with the size and owner as they stay.
    fn take_size(&mut self, client: ClientId, id: SessionId, size: WinSize) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        let to = if matches!(s.owner, Owner::Attached(c) if c == client) {
            Size::Window
        } else if s.share.is_viewer(client) {
            Size::Viewer(client)
        } else {
            return;
        };
        let applied = s.master().is_some_and(|master| {
                rustix::termios::tcsetwinsize(
                    master,
                    rustix::termios::Winsize {
                        ws_row: size.rows,
                        ws_col: size.cols,
                        ws_xpixel: size.xpixel,
                        ws_ypixel: size.ypixel,
                    },
                )
                .is_ok()
            });
        if !applied {
            self.send_size_to(client, id);
            return;
        }
        s.share.take_size(to);
        s.note_size();
        self.send_size(id);
    }

    /// Tells the fd client and every viewer the pty size and who sets it.
    fn send_size(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get(&id) else {
            return;
        };
        let mut to: Vec<ClientId> = s.share.viewers().collect();
        if let Owner::Attached(c) = s.owner {
            to.push(c);
        }
        for c in to {
            self.send_size_to(c, id);
        }
    }

    /// `SizeChanged` as `client` sees it, when its version knows the message.
    fn send_size_to(&mut self, client: ClientId, id: SessionId) {
        let Some(s) = self.sessions.get(&id) else {
            return;
        };
        if !self.clients.get(&client).is_some_and(|c| c.version >= 3) {
            return;
        }
        let msg = HolderMsg::SizeChanged {
            id,
            size: s.winsize(),
            owner: s.size_owner_for(client),
        };
        self.send(client, &msg, None);
    }

    /// Removes an exited session; its viewers hear `Exited` first.
    fn remove_exited(&mut self, id: SessionId) {
        if let Some(Life::Exited { status }) = self.sessions.get(&id).map(|s| &s.life) {
            self.end_viewers(id, *status);
        }
        self.sessions.remove(&id);
    }

    /// Sessions that rest: a snapshot that comes for one is packed on the next passes, one block of one session each, so
    /// input and output never wait for more.
    fn rest_sessions(&mut self, now: Instant) {
        let mut wanted = Vec::new();
        let mut packed = false;
        for (&id, s) in &mut self.sessions {
            if s.rest_at(&self.config).is_none_or(|at| at > now) {
                continue;
            }
            if let Owner::Attached(client) = s.owner
                && s.wants_rest_snapshot()
            {
                s.want_sent_at = s.read_offset();
                wanted.push((client, id));
            } else if !std::mem::replace(&mut packed, true) {
                s.snapshot.pack_block();
            }
        }
        for (client, id) in wanted {
            self.send(client, &HolderMsg::WantSnapshot { id }, None);
        }
    }

    fn maybe_want_snapshot(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        let threshold = self.config.snapshot_at as u64;
        match s.owner {
            Owner::Attached(client) => {
                if s.tail.len() as u64 >= threshold && s.read_offset() >= s.want_sent_at + threshold {
                    s.want_sent_at = s.read_offset();
                    self.send(client, &HolderMsg::WantSnapshot { id }, None);
                }
            }
            // No window keeps the state. At the tail cap the child would stop, so a viewer engine's snapshot
            // replaces the stored one (a window's has more scrollback and its images: keep it until then).
            Owner::Orphaned | Owner::Detached => {
                if s.tail.len() < self.config.tail_cap {
                    return;
                }
                if let Some(worker) = s.share.engine()
                    && worker.phase() == Phase::Ready
                {
                    worker.ask_snapshot();
                }
            }
            Owner::Closing { .. } | Owner::Closed => {}
        }
    }

    /// Returns the bytes read.
    fn read_master(&mut self, id: SessionId) -> usize {
        let cap = self.config.tail_cap;
        let Some(s) = self.sessions.get_mut(&id) else {
            return 0;
        };
        let Some(master) = s.master() else { return 0 };
        let room = match s.owner {
            Owner::Attached(_) => READ_CHUNK,
            _ => READ_CHUNK.min(cap.saturating_sub(s.tail.len())).max(1),
        };
        let mut buf = vec![0u8; room];
        match rustix::io::read(master, &mut buf) {
            Ok(0) | Err(rustix::io::Errno::IO) => {
                self.workspaces_dirty = true;
                s.on_hangup();
                self.finish_if_exited(id);
                0
            }
            Ok(n) => {
                let now = Instant::now();
                let rest = coalesce_rest(n, now - s.last_read, self.config.coalesce);
                s.last_read = now;
                s.pace = rest.map_or(ReadPace::Now, |d| ReadPace::After(now + d));
                buf.truncate(n);
                let mut queued = s.queued_input();
                let chunk_at = s.read_offset();
                let (command, record, input, log) = (&mut s.command, &mut s.status, &mut s.input, &mut s.commands);
                let prompt = &mut s.prompt;
                let (mut replied, mut status_changed) = (false, false);
                let (clients, dirty) = (&mut self.clients, &mut self.workspaces_dirty);
                let queue_cap = self.config.client_queue_cap;
                s.marks.feed(&buf, |index, mark| {
                    let mark = match mark {
                        Mark::Command(mark) => mark,
                        Mark::Status(status::Report::Query, term) => {
                            let reply = status::reply(term);
                            // A program that never reads its replies must not grow the input.
                            if queued + reply.len() <= MAX_INPUT {
                                queued += reply.len();
                                input.extend(reply);
                                replied = true;
                            }
                            return;
                        }
                        Mark::Status(report, _) => {
                            status_changed |= status::apply(record, report);
                            return;
                        }
                        Mark::Prompt => {
                            status_changed |= status::on_prompt(record);
                            *prompt = Some(chunk_at + index as u64);
                            return;
                        }
                        Mark::Reset => {
                            status_changed |= record.take().is_some();
                            return;
                        }
                    };
                    let typed_at = match mark {
                        LastCommand::Running => prompt.take(),
                        LastCommand::Done(_) | LastCommand::None => None,
                    };
                    let (next, done) = command.on_mark(mark, now, typed_at);
                    *dirty |= next != *command;
                    *command = next;
                    if let Some((exit, took, prompt)) = done {
                        let duration_ms = took.as_millis() as u64;
                        let n = log.back().map_or(1, |c| c.n + 1);
                        if log.len() == MAX_COMMANDS {
                            log.pop_front();
                        }
                        log.push_back(CommandEntry { n, prompt, exit, duration_ms });
                        let msg = HolderMsg::CommandDone { id, exit, duration_ms };
                        // The poll loop flushes the queue, and drops a client that fails or that it shut down here.
                        for c in clients.values_mut().filter(|c| c.watch && c.version >= 3) {
                            if c.queued >= queue_cap {
                                // A watcher that stops reading must not grow the queue: it reconnects for a new table.
                                let _ = c.stream.shutdown(std::net::Shutdown::Both);
                            } else {
                                c.send(&msg, None);
                            }
                        }
                    }
                });
                if replied {
                    s.write_input();
                }
                if let Some(last) = s.commands.back() {
                    s.share.set_newest(Log::Commands, last.n);
                }
                if status_changed && let StatusPublish::Quiet = self.status_publish {
                    self.status_publish = StatusPublish::Due(now.max(self.published_at + STATUS_INTERVAL));
                }
                // A command that prints nothing after it starts shows up at the check after the last output.
                if self.clients.values().any(|c| c.watch) && s.fg_due.is_none() {
                    match s.fg_checked {
                        Some(at) if now < at + FG_INTERVAL => {}
                        _ => self.workspaces_dirty |= s.refresh_fg(now),
                    }
                    s.fg_due = s.fg_checked.map(|at| at + FG_INTERVAL);
                }
                // The window sets the size on its own fd: each chunk checks it first.
                s.note_size();
                let mut engine_failed = false;
                let offset = s.read_offset();
                s.tail.extend_from_slice(&buf);
                let answerer = match s.owner {
                    Owner::Attached(_) => Answerer::Window,
                    Owner::Orphaned | Owner::Detached | Owner::Closing { .. } | Owner::Closed => Answerer::Engine,
                };
                if let Some(engine) = s.share.engine() {
                    engine.write(buf.clone(), answerer);
                }
                if s.share.engine_ref().is_some_and(Worker::full) {
                    let resizes = s.sizes.iter().map(|&(at, size)| ((at - s.snapshot_offset) as usize, size)).collect();
                    match Worker::start(s.snapshot.bytes(), s.base_size, s.tail.clone(), s.snapshot_offset, resizes) {
                        Some(w) => {
                            s.share.replace_engine(w);
                            s.resend_engine_work();
                        }
                        None => engine_failed = true,
                    }
                }
                // Cut in steps of a quarter cap: each cut moves the whole tail.
                if s.tail.len() > cap + cap / 4 {
                    // A reattach replays the tail on a fresh terminal with no snapshot: start it at an ESC or after
                    // a BEL (each ends a string sequence), else at a UTF-8 lead byte.
                    let min = s.tail.len() - cap;
                    let from = min.max(s.plain_to.saturating_sub(s.snapshot_offset) as usize);
                    let cut = match s.tail[from..].iter().position(|&b| b == 0x1b || b == 0x07) {
                        Some(i) => from + i + usize::from(s.tail[from + i] == 0x07),
                        None => {
                            s.plain_to = s.read_offset();
                            min + s.tail[min..]
                                .iter()
                                .position(|&b| b & 0xc0 != 0x80)
                                .unwrap_or(0)
                        }
                    };
                    s.tail.drain(..cut);
                    s.snapshot_offset += cut as u64;
                    s.trim_sizes();
                    s.snapshot = Snapshot::default();
                }
                if let Owner::Attached(client) = s.owner {
                    self.send(
                        client,
                        &HolderMsg::Output {
                            id,
                            offset,
                            bytes: buf,
                        },
                        None,
                    );
                    if let Some(c) = self.clients.get_mut(&client)
                        && !c.flush()
                    {
                        self.disconnect(client);
                    }
                }
                if engine_failed {
                    self.fail_viewers(id);
                }
                self.maybe_want_snapshot(id);
                n
            }
            Err(_) => 0,
        }
    }

    fn reap(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        if let Ok(Some(status)) = s.child.try_wait() {
            use std::os::unix::process::ExitStatusExt;
            if matches!(s.owner, Owner::Closing { .. } | Owner::Closed) {
                hang_up_session(s.child.id());
            }
            s.on_reaped(status.into_raw());
            self.workspaces_dirty = true;
            if self.end_child_gone(id) {
                self.finish_if_exited(id);
            }
        }
    }

    /// For an attached session whose child is reaped: returns false when the session went or changed meanwhile.
    fn end_child_gone(&mut self, id: SessionId) -> bool {
        let Some(s) = self.sessions.get_mut(&id) else {
            return false;
        };
        if matches!(s.owner, Owner::Attached(_)) && matches!(s.life, Life::ChildGone { .. }) {
            // A job the shell left in the background can hold the pty for good: send what the shell wrote, then
            // report the exit. FIONREAD misses bytes still in the pty's flip buffer, so read until the pty is
            // empty or hangs up; past the queued bytes plus one tail cap, a flooding job cannot stall the holder.
            let queued = s.master().and_then(|m| rustix::io::ioctl_fionread(m).ok()).unwrap_or(0);
            let limit = queued + self.config.tail_cap as u64;
            let mut sent = 0u64;
            while sent < limit {
                match self.read_master(id) {
                    0 => break,
                    n => sent += n as u64,
                }
            }
            match self.sessions.get_mut(&id) {
                Some(s) if matches!(s.owner, Owner::Attached(_)) && matches!(s.life, Life::ChildGone { .. }) => {
                    s.on_hangup();
                }
                _ => return false,
            }
        }
        true
    }

    fn finish_if_exited(&mut self, id: SessionId) {
        let Some(s) = self.sessions.get_mut(&id) else {
            return;
        };
        let Life::Exited { status } = s.life else {
            return;
        };
        self.end_viewers(id, status);
        let Some(s) = self.sessions.get(&id) else {
            return;
        };
        match s.owner {
            Owner::Attached(client) => {
                let cause = s.cause.clone();
                self.send(client, &HolderMsg::Exited { id, status, cause }, None);
            }
            Owner::Orphaned | Owner::Detached | Owner::Closing { .. } | Owner::Closed => {
                self.remove_exited(id);
            }
        }
    }

    fn drop_if_done(&mut self, id: SessionId) {
        if self
            .sessions
            .get(&id)
            .is_some_and(|s| matches!(s.life, Life::Exited { .. }))
        {
            self.remove_exited(id);
        }
    }

    fn disconnect(&mut self, client: ClientId) {
        // A failed write can come before the poll reports the client's last frames (a Close, then hang-up).
        self.read_client(client);
        self.clients.remove(&client);
        self.leave_endings(client, None);
        for s in self.sessions.values_mut() {
            s.chat.hang_up(client);
            s.share.set_newest(Log::Chat, s.chat.rev());
        }
        self.workspaces_dirty = true;
        let mut orphaned_running = false;
        let mut exited = Vec::new();
        for (id, s) in &mut self.sessions {
            if matches!(s.owner, Owner::Attached(c) if c == client) {
                s.owner = Owner::Orphaned;
                match s.life {
                    Life::Exited { .. } => exited.push(*id),
                    _ => orphaned_running = true,
                }
            }
        }
        for id in exited {
            self.remove_exited(id);
        }
        let size_back: Vec<(SessionId, (bool, Dropped))> = self
            .sessions
            .iter_mut()
            .map(|(id, s)| (*id, s.unview(client)))
            .collect();
        for (id, (back, dropped)) in size_back {
            self.send_dropped(id, dropped);
            if back {
                self.send_size(id);
            }
        }
        if orphaned_running && self.config.relaunch.is_some() && self.relaunch_at.is_none() {
            self.relaunch_at = Some(Instant::now() + self.config.relaunch_delay);
        }
    }

    fn relaunch(&mut self, now: Instant) {
        while self
            .relaunches
            .front()
            .is_some_and(|t| now.duration_since(*t) > RELAUNCH_WINDOW)
        {
            self.relaunches.pop_front();
        }
        let any_orphan = self
            .sessions
            .values()
            .any(|s| matches!(s.owner, Owner::Orphaned));
        let Some(argv) = self.config.relaunch.as_ref().filter(|_| any_orphan) else {
            return;
        };
        if self.relaunches.len() >= RELAUNCH_LIMIT {
            eprintln!(
                "andromeda-ptyd: {RELAUNCH_LIMIT} relaunches in a minute; orphaned sessions wait for a terminal"
            );
            return;
        }
        self.relaunches.push_back(now);
        match Command::new(&argv[0])
            .args(&argv[1..])
            .stdin(Stdio::null())
            .spawn()
        {
            Ok(mut child) => {
                std::thread::spawn(move || child.wait());
            }
            Err(e) => eprintln!("andromeda-ptyd: relaunch {:?} failed: {e}", argv[0]),
        }
    }
}

/// Bash forwards its SIGHUP to its jobs only when the signal wins a race with the hangup, so a closed session hangs
/// up what is left in it; nohup'd jobs ignore it, setsid'd ones are in another session.
fn hang_up_session(sid: u32) {
    for pid in os::session_processes(sid).into_iter().filter_map(Pid::from_raw) {
        let _ = rustix::process::kill_process(pid, Signal::HUP);
        let _ = rustix::process::kill_process(pid, Signal::CONT);
    }
}
