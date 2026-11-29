//! A viewed session's engine on its own thread, so parsing never slows the holder loop or the window's output.
//! The holder queues output and resizes in order; the worker parses them and wakes the holder through a pipe
//! after it publishes a screen. A frame round reads the newest published screen and never waits for a parse.

use std::collections::VecDeque;
use std::os::fd::{AsFd, BorrowedFd, OwnedFd};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use rustix::pipe::{PipeFlags, pipe_with};

use crate::engine::Engine;
use crate::frame::Screen;
use crate::proto::WinSize;
use crate::share::Screens;

/// A worker this far behind is replaced by a fresh one started from the snapshot and tail: the window never waits
/// for a viewer engine, and a viewed session holds at most about twice this in queue and batch.
pub const QUEUE_CAP: usize = 4 << 20;
/// During a flood the worker publishes a screen at most this often; it always publishes when its queue empties.
const PUBLISH_INTERVAL: Duration = Duration::from_millis(16);

enum Cmd {
    Write(Vec<u8>),
    Resize(WinSize),
    /// Publish now, then answer: everything queued before is in the screen.
    Sync(std::sync::mpsc::SyncSender<()>),
}

#[derive(Default)]
struct Queue {
    cmds: VecDeque<Cmd>,
    /// Bytes of output in `cmds`.
    bytes: usize,
    quit: bool,
}

struct Shared {
    queue: Mutex<Queue>,
    more: Condvar,
    /// The screen the worker last published.
    latest: Mutex<Screen>,
}

pub struct Worker {
    shared: Arc<Shared>,
    /// Readable after the worker parsed a batch.
    wake: OwnedFd,
    /// The copy a frame round reads.
    screen: Screen,
}

impl Worker {
    /// Starts the engine from the stored output on a new thread (`Engine::start`). None when no thread or pipe.
    pub fn start(snapshot: Vec<u8>, size: WinSize, tail: Vec<u8>, resizes: Vec<(usize, WinSize)>) -> Option<Self> {
        let (wake, wake_tx) = pipe_with(PipeFlags::CLOEXEC | PipeFlags::NONBLOCK).ok()?;
        let shared = Arc::new(Shared {
            queue: Mutex::new(Queue::default()),
            more: Condvar::new(),
            latest: Mutex::new(Screen::default()),
        });
        let worker = Arc::clone(&shared);
        std::thread::Builder::new()
            .name("ptyd-engine".into())
            .spawn(move || run(&worker, &wake_tx, &snapshot, size, &tail, resizes))
            .ok()?;
        Some(Self { shared, wake, screen: Screen::default() })
    }

    pub fn write(&mut self, bytes: Vec<u8>) {
        let mut q = self.shared.queue.lock().expect("engine queue");
        q.bytes += bytes.len();
        q.cmds.push_back(Cmd::Write(bytes));
        self.shared.more.notify_one();
    }

    pub fn resize(&mut self, size: WinSize) {
        self.shared.queue.lock().expect("engine queue").cmds.push_back(Cmd::Resize(size));
        self.shared.more.notify_one();
    }

    /// True while the queued output is over `QUEUE_CAP`: replace this worker.
    pub fn full(&self) -> bool {
        self.shared.queue.lock().expect("engine queue").bytes >= QUEUE_CAP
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
    /// The newest published screen; empty (no rows) until the start finished.
    fn screen(&mut self) -> &Screen {
        self.screen.clone_from(&self.shared.latest.lock().expect("engine screen"));
        &self.screen
    }

    /// Waits for the worker to parse everything queued (a session's end: at most about 2 * QUEUE_CAP of output).
    fn settled(&mut self) -> &Screen {
        let (tx, rx) = std::sync::mpsc::sync_channel(1);
        self.shared.queue.lock().expect("engine queue").cmds.push_back(Cmd::Sync(tx));
        self.shared.more.notify_one();
        let _ = rx.recv();
        self.screen()
    }
}

impl Drop for Worker {
    /// The thread ends after its batch on its own; the holder loop never waits for a parse.
    fn drop(&mut self) {
        self.shared.queue.lock().expect("engine queue").quit = true;
        self.shared.more.notify_one();
    }
}

fn run(shared: &Shared, wake: &OwnedFd, snapshot: &[u8], size: WinSize, tail: &[u8], resizes: Vec<(usize, WinSize)>) {
    // Under CPU contention the window and holder go first (the nice value is per thread on Linux).
    let _ = rustix::process::setpriority_process(Some(rustix::thread::gettid()), 10);
    // Without an engine the worker still drains its queue, so a Sync gets its answer.
    let mut engine = Engine::start(snapshot, size, tail, resizes);
    if engine.is_none() {
        eprintln!("andromeda-ptyd: no viewer engine: libghostty could not allocate a terminal");
    }
    let publish = |engine: &mut Option<Engine>| {
        if let Some(engine) = engine {
            shared.latest.lock().expect("engine screen").clone_from(engine.screen());
        }
        // A full pipe already holds a wake.
        let _ = rustix::io::write(wake, &[1]);
        Instant::now()
    };
    let mut published = publish(&mut engine);
    loop {
        let batch: Vec<Cmd> = {
            let mut q = shared.queue.lock().expect("engine queue");
            while q.cmds.is_empty() && !q.quit {
                q = shared.more.wait(q).expect("engine queue");
            }
            if q.quit {
                return;
            }
            q.bytes = 0;
            q.cmds.drain(..).collect()
        };
        for cmd in batch {
            match (cmd, engine.as_mut()) {
                (Cmd::Write(bytes), Some(e)) => e.write(&bytes),
                (Cmd::Resize(size), Some(e)) => e.resize(size),
                (Cmd::Write(_) | Cmd::Resize(_), None) => {}
                (Cmd::Sync(done), _) => {
                    published = publish(&mut engine);
                    let _ = done.send(());
                }
            }
        }
        let idle = shared.queue.lock().expect("engine queue").cmds.is_empty();
        if idle || published.elapsed() >= PUBLISH_INTERVAL {
            published = publish(&mut engine);
        }
    }
}
