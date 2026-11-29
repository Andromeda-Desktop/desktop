//! A viewed session's engine on its own thread, so parsing never slows the holder loop or the window's output.
//! The holder queues output and resizes in order; the worker parses them and wakes the holder through a pipe
//! after it publishes a screen. A frame round reads the newest published screen and never waits for a parse.

use std::collections::VecDeque;
use std::os::fd::{AsFd, BorrowedFd, OwnedFd};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, PoisonError};
use std::time::{Duration, Instant};

use rustix::pipe::{PipeFlags, pipe_with};

use crate::engine::{Encoded, Engine, KeyEvent, MouseEvent};
use crate::frame::{Line, Screen};
use crate::proto::WinSize;
use crate::share::{ClientId, Screens};

/// A worker this far behind is replaced by a fresh one started from the snapshot and tail: the window never waits
/// for a viewer engine. A starting worker gets the length of its start tail on top, so a start that keeps up with the
/// output is not thrown away; a viewed session holds at most about twice tail plus this in queue and start.
pub const QUEUE_CAP: usize = 4 << 20;
/// During a flood the worker publishes a screen at most this often; it always publishes when its queue empties.
const PUBLISH_INTERVAL: Duration = Duration::from_millis(16);

/// Who answers the queries in a chunk of output.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Answerer {
    /// The window that got the chunk live answers it itself.
    Window,
    /// No window got it live: the engine's replies go to the pty as `Answer::Replies`.
    Engine,
}

enum Cmd {
    Write(Vec<u8>, Answerer),
    Resize(WinSize),
    /// The session ended: publish the screen after everything queued before as `Settled`.
    Settle,
    /// Encode the terminal after everything queued before; the blob comes back as `Answer::Snapshot`.
    Snapshot,
}

/// A viewer's request. It goes ahead of queued output: a key is encoded with the modes of the screen the engine
/// has parsed so far, which is the screen viewers see, and waits at most one output chunk.
enum Ask {
    Encode(u64, Input),
    /// `ask` numbers the client's reads; a newer one replaces a queued older one.
    History { client: ClientId, ask: u64, from: u64, count: u32 },
}

/// A viewer's input that needs the terminal's modes.
#[derive(Debug, Clone, PartialEq)]
pub enum Input {
    Key(KeyEvent),
    Mouse(MouseEvent),
    Paste { text: Vec<u8>, force: bool },
}

/// What the worker hands back to the holder, in the order of the asks.
#[derive(Debug, PartialEq)]
pub enum Answer {
    Encoded { seq: u64, result: Encoded },
    History { client: ClientId, ask: u64, from: u64, total: u64, lines: Vec<Line> },
    /// The terminal after every output byte before `offset`.
    Snapshot { offset: u64, blob: Vec<u8> },
    /// Query replies to output queued with `Answerer::Engine`, for the pty.
    Replies(Vec<u8>),
}

/// The worker's snapshot for a session that no window holds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SnapshotAsk {
    Idle,
    /// A `Cmd::Snapshot` waits in the queue or runs.
    Asked,
}

#[derive(Default)]
struct Queue {
    cmds: VecDeque<Cmd>,
    /// Bytes of output in `cmds`.
    bytes: usize,
    asks: VecDeque<Ask>,
}

/// What the worker published last. `Settled` and `Failed` are final.
enum Published {
    Starting,
    Ready(Screen),
    Settled(Screen),
    /// No terminal (libghostty could not allocate one), or the thread ended early.
    Failed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Phase {
    Starting,
    Ready,
    Settled,
    Failed,
}

struct Shared {
    queue: Mutex<Queue>,
    more: Condvar,
    /// Set under the queue lock, so a waiting worker sees it.
    quit: AtomicBool,
    published: Mutex<Published>,
    answers: Mutex<Vec<Answer>>,
}

impl Shared {
    fn published(&self) -> std::sync::MutexGuard<'_, Published> {
        self.published.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn queue(&self) -> std::sync::MutexGuard<'_, Queue> {
        self.queue.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

pub struct Worker {
    shared: Arc<Shared>,
    /// Readable after the worker published.
    wake: OwnedFd,
    /// Bytes of output the start parses before the queue.
    start_len: usize,
    /// The copy a frame round reads.
    screen: Screen,
    snapshot: SnapshotAsk,
}

impl Worker {
    /// Starts the engine from the stored output on a new thread (`Engine::start`); `phase` tells when it is ready or
    /// failed. `at` is the stream offset of the tail. None when no thread or pipe.
    pub fn start(snapshot: Vec<u8>, size: WinSize, tail: Vec<u8>, at: u64, resizes: Vec<(usize, WinSize)>) -> Option<Self> {
        let (wake, wake_tx) = pipe_with(PipeFlags::CLOEXEC | PipeFlags::NONBLOCK).ok()?;
        let shared = Arc::new(Shared {
            queue: Mutex::new(Queue::default()),
            more: Condvar::new(),
            quit: AtomicBool::new(false),
            published: Mutex::new(Published::Starting),
            answers: Mutex::new(Vec::new()),
        });
        let worker = Arc::clone(&shared);
        let start_len = tail.len();
        std::thread::Builder::new()
            .name("ptyd-engine".into())
            .spawn(move || run(&worker, &wake_tx, &snapshot, size, &tail, at, resizes))
            .ok()?;
        Some(Self { shared, wake, start_len, screen: Screen::default(), snapshot: SnapshotAsk::Idle })
    }

    pub fn write(&mut self, bytes: Vec<u8>, answerer: Answerer) {
        let mut q = self.shared.queue();
        q.bytes += bytes.len();
        q.cmds.push_back(Cmd::Write(bytes, answerer));
        self.shared.more.notify_one();
    }

    pub fn resize(&mut self, size: WinSize) {
        self.shared.queue().cmds.push_back(Cmd::Resize(size));
        self.shared.more.notify_one();
    }

    /// The session ended: the worker turns `Settled` after the output queued so far. Queue nothing after this.
    pub fn settle(&mut self) {
        self.shared.queue().cmds.push_back(Cmd::Settle);
        self.shared.more.notify_one();
    }

    /// Queues a snapshot after the output queued so far, unless one is asked. A failed encode fails the worker.
    pub fn ask_snapshot(&mut self) {
        match self.snapshot {
            SnapshotAsk::Asked => return,
            SnapshotAsk::Idle => {}
        }
        self.snapshot = SnapshotAsk::Asked;
        self.shared.queue().cmds.push_back(Cmd::Snapshot);
        self.shared.more.notify_one();
    }

    /// Queues input `seq`; its bytes come back as `Answer::Encoded`.
    pub fn encode(&mut self, seq: u64, input: Input) {
        self.shared.queue().asks.push_back(Ask::Encode(seq, input));
        self.shared.more.notify_one();
    }

    /// Queues a scrollback read; the rows come back as `Answer::History`. It replaces the client's read that waits
    /// in the queue, so each client has at most one queued and one running.
    pub fn history(&mut self, client: ClientId, ask: u64, from: u64, count: u32) {
        let mut q = self.shared.queue();
        let new = Ask::History { client, ask, from, count };
        match q.asks.iter_mut().find(|a| matches!(a, Ask::History { client: c, .. } if *c == client)) {
            Some(queued) => *queued = new,
            None => q.asks.push_back(new),
        }
        self.shared.more.notify_one();
    }

    /// The answers since the last call, in queue order.
    pub fn take_answers(&mut self) -> Vec<Answer> {
        let answers = std::mem::take(&mut *self.shared.answers.lock().unwrap_or_else(PoisonError::into_inner));
        if answers.iter().any(|a| matches!(a, Answer::Snapshot { .. })) {
            self.snapshot = SnapshotAsk::Idle;
        }
        answers
    }

    pub fn phase(&self) -> Phase {
        match *self.shared.published() {
            Published::Starting => Phase::Starting,
            Published::Ready(_) => Phase::Ready,
            Published::Settled(_) => Phase::Settled,
            Published::Failed => Phase::Failed,
        }
    }

    /// The final screen once `Settled`.
    pub fn settled(&self) -> Option<Screen> {
        match &*self.shared.published() {
            Published::Settled(screen) => Some(screen.clone()),
            Published::Starting | Published::Ready(_) | Published::Failed => None,
        }
    }

    /// True while the queued output is over its cap: replace this worker.
    pub fn full(&self) -> bool {
        let extra = match self.phase() {
            Phase::Starting => self.start_len,
            Phase::Ready | Phase::Settled | Phase::Failed => 0,
        };
        self.shared.queue().bytes >= QUEUE_CAP + extra
    }

    pub fn wake_fd(&self) -> BorrowedFd<'_> {
        self.wake.as_fd()
    }

    /// Empties the wake pipe.
    pub fn take_wake(&self) {
        let mut buf = [0u8; 64];
        while matches!(rustix::io::read(&self.wake, &mut buf), Ok(n) if n > 0) {}
    }
}

impl Screens for Worker {
    /// The newest published screen; None until the start finished.
    fn screen(&mut self) -> Option<&Screen> {
        match &*self.shared.published() {
            Published::Ready(s) | Published::Settled(s) => self.screen.clone_from(s),
            Published::Starting | Published::Failed => return None,
        }
        Some(&self.screen)
    }
}

impl Drop for Worker {
    /// The thread ends within one command or start step; the holder loop never waits for a parse.
    fn drop(&mut self) {
        let _q = self.shared.queue();
        self.shared.quit.store(true, Ordering::Relaxed);
        self.shared.more.notify_one();
    }
}

/// Marks the worker failed when its thread unwinds (release builds abort on a panic instead).
struct FailOnUnwind<'a> {
    shared: &'a Shared,
    wake: &'a OwnedFd,
}

impl Drop for FailOnUnwind<'_> {
    fn drop(&mut self) {
        if std::thread::panicking() {
            *self.shared.published() = Published::Failed;
            let _ = rustix::io::write(self.wake, &[1]);
        }
    }
}

fn run(
    shared: &Shared,
    wake: &OwnedFd,
    snapshot: &[u8],
    size: WinSize,
    tail: &[u8],
    at: u64,
    resizes: Vec<(usize, WinSize)>,
) {
    let _guard = FailOnUnwind { shared, wake };
    let quit = || shared.quit.load(Ordering::Relaxed);
    let publish = |p: Published| {
        let mut published = shared.published();
        // Settled is final: a late publish never replaces it.
        if !matches!(*published, Published::Settled(_)) {
            *published = p;
        }
        drop(published);
        // A full pipe already holds a wake.
        let _ = rustix::io::write(wake, &[1]);
        Instant::now()
    };
    // An answer wakes the holder at once: a keystroke does not wait for the next publish.
    let answer = |a: Answer| {
        shared.answers.lock().unwrap_or_else(PoisonError::into_inner).push(a);
        let _ = rustix::io::write(wake, &[1]);
    };
    // Under CPU contention the window and holder go first (the nice value is per thread on Linux).
    let _ = rustix::process::setpriority_process(Some(rustix::thread::gettid()), 10);
    let Some(mut engine) = Engine::start(snapshot, size, tail, resizes, at, quit) else {
        eprintln!("andromeda-ptyd: no viewer engine: libghostty could not allocate a terminal");
        publish(Published::Failed);
        return;
    };
    if quit() {
        return;
    }
    let mut published = {
        // Under the queue lock, so `full` never weighs the start's backlog against the cap without the start's room;
        // the count stays low until that backlog drains.
        let mut q = shared.queue();
        q.bytes = 0;
        publish(Published::Ready(engine.screen().clone()))
    };
    enum Next {
        Ask(Ask),
        Cmd(Cmd),
    }
    loop {
        let next = {
            let mut q = shared.queue();
            while q.cmds.is_empty() && q.asks.is_empty() && !quit() {
                q = shared.more.wait(q).unwrap_or_else(PoisonError::into_inner);
            }
            if quit() {
                return;
            }
            match q.asks.pop_front() {
                Some(ask) => Next::Ask(ask),
                None => {
                    let cmd = q.cmds.pop_front().expect("a command waits");
                    if let Cmd::Write(bytes, _) = &cmd {
                        q.bytes = q.bytes.saturating_sub(bytes.len());
                    }
                    Next::Cmd(cmd)
                }
            }
        };
        match next {
            Next::Cmd(Cmd::Write(bytes, answerer)) => {
                engine.write(&bytes);
                let replies = engine.take_replies();
                match answerer {
                    Answerer::Engine if !replies.is_empty() => answer(Answer::Replies(replies)),
                    Answerer::Engine | Answerer::Window => {}
                }
            }
            Next::Cmd(Cmd::Resize(size)) => engine.resize(size),
            Next::Cmd(Cmd::Settle) => published = publish(Published::Settled(engine.screen().clone())),
            Next::Cmd(Cmd::Snapshot) => {
                let (offset, blob) = engine.snapshot();
                let Some(blob) = blob else {
                    // A session at its tail cap waits for this snapshot: the viewers' next View starts a new engine.
                    eprintln!("andromeda-ptyd: viewer engine: libghostty could not encode a snapshot");
                    publish(Published::Failed);
                    return;
                };
                answer(Answer::Snapshot { offset, blob });
            }
            Next::Ask(Ask::Encode(seq, input)) => {
                let result = match &input {
                    Input::Key(ev) => engine.key(ev),
                    Input::Mouse(ev) => engine.mouse(ev),
                    Input::Paste { text, force } => engine.paste(text, *force),
                };
                answer(Answer::Encoded { seq, result });
            }
            Next::Ask(Ask::History { client, ask, from, count }) => {
                let (total, lines) = engine.history(from, count);
                answer(Answer::History { client, ask, from, total, lines });
            }
        }
        let idle = {
            let q = shared.queue();
            q.cmds.is_empty() && q.asks.is_empty()
        };
        if idle || published.elapsed() >= PUBLISH_INTERVAL {
            published = publish(Published::Ready(engine.screen().clone()));
        }
    }
}
