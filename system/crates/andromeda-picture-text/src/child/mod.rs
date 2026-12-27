//! `andromeda-picture-text child <shipped folder> <downloads folder>`: the part that holds the models and sees the
//! pixels. It runs sandboxed, without network, home or bus, and talks to the service over stdin and stdout.

mod engine;

use crate::geom::Quad;
use crate::picture::Picture;
use crate::proto::{Reader, Reply, Request};
use andromeda_service::frame;
use anyhow::{Context, Result, ensure};
use engine::Engine;
use rten::ThreadPool;
use std::collections::{HashMap, VecDeque};
use std::io::Stdout;
use std::path::Path;
use std::sync::{Arc, Condvar, Mutex, MutexGuard, OnceLock, PoisonError, RwLock};

/// Lines read at once, and the threads of one detection.
pub const THREADS: usize = 4;
const NICE: i32 = 10;

struct Job {
    picture: Picture,
    /// The quads of the lines, once detected.
    lines: OnceLock<Vec<Quad>>,
}

enum Task {
    Detect(u32),
    Read(u32, u32, Reader),
}

struct Work {
    engine: Engine,
    jobs: Mutex<HashMap<u32, Arc<Job>>>,
    tasks: Mutex<VecDeque<Task>>,
    waiting: Condvar,
    /// Lines are read together; a detection runs alone, on all the threads.
    gate: RwLock<()>,
    out: Mutex<Stdout>,
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

impl Work {
    fn send(&self, reply: &Reply) {
        // Without the service there is nobody to work for.
        if frame::write_frame(&mut *lock(&self.out), &reply.encode()).is_err() {
            std::process::exit(1);
        }
    }

    fn push(&self, task: Task) {
        lock(&self.tasks).push_back(task);
        self.waiting.notify_one();
    }

    fn next(&self) -> Task {
        let mut tasks = lock(&self.tasks);
        loop {
            if let Some(task) = tasks.pop_front() {
                return task;
            }
            tasks = self.waiting.wait(tasks).unwrap_or_else(PoisonError::into_inner);
        }
    }

    fn job(&self, id: u32) -> Option<Arc<Job>> {
        lock(&self.jobs).get(&id).cloned()
    }

    fn detect(&self, id: u32, all: &Arc<ThreadPool>) -> Result<()> {
        let _alone = self.gate.write().unwrap_or_else(PoisonError::into_inner);
        let Some(job) = self.job(id) else { return Ok(()) };
        let lines = self.engine.detect(&job.picture, all)?;
        // A job is detected once.
        let _ = job.lines.set(lines.iter().map(|&(_, quad)| quad).collect());
        self.send(&Reply::Found { job: id, lines });
        Ok(())
    }

    fn read(&self, id: u32, line: u32, reader: Reader, one: &Arc<ThreadPool>) -> Result<()> {
        let _beside = self.gate.read().unwrap_or_else(PoisonError::into_inner);
        let Some(job) = self.job(id) else { return Ok(()) };
        let quad = job.lines.get().and_then(|lines| lines.get(line as usize)).context("no such line")?;
        let reading = self.engine.read(&job.picture, quad, reader, one)?;
        self.send(&Reply::Read { job: id, line, reader, reading });
        Ok(())
    }

    fn worker(&self, all: &Arc<ThreadPool>) {
        let one = Arc::new(ThreadPool::with_num_threads(1));
        loop {
            let (id, done) = match self.next() {
                Task::Detect(id) => (id, self.detect(id, all)),
                Task::Read(id, line, reader) => (id, self.read(id, line, reader, &one)),
            };
            if let Err(error) = done {
                log::warn!("a picture: {error:#}");
                self.send(&Reply::Failed { job: id });
            }
        }
    }
}

/// Takes the pixels of pictures as they come.
struct Incoming {
    width: usize,
    height: usize,
    data: Vec<u8>,
}

impl Incoming {
    fn whole(&self) -> usize {
        self.width * self.height * 3
    }
}

/// Serves the requests until the service closes the pipe.
fn serve(work: &Arc<Work>) -> Result<()> {
    let mut input = std::io::stdin().lock();
    let mut incoming: HashMap<u32, Incoming> = HashMap::new();
    work.send(&Reply::Ready);
    while let Some(body) = frame::read_frame(&mut input)? {
        match Request::decode(&body)? {
            Request::Open { job, width, height } => {
                let (width, height) = (width as usize, height as usize);
                let data = Vec::with_capacity(width * height * 3);
                incoming.insert(job, Incoming { width, height, data });
            }
            Request::Rows { job, data } => {
                // The rows of a picture that was closed meanwhile.
                let Some(picture) = incoming.get_mut(&job) else { continue };
                picture.data.extend_from_slice(&data);
                ensure!(picture.data.len() <= picture.whole(), "more pixels than the picture has");
                if picture.data.len() == picture.whole()
                    && let Some(Incoming { width, height, data }) = incoming.remove(&job)
                {
                    let picture = Picture { width, height, data };
                    lock(&work.jobs).insert(job, Arc::new(Job { picture, lines: OnceLock::new() }));
                }
            }
            Request::Detect { job } => work.push(Task::Detect(job)),
            Request::Read { job, line, reader } => work.push(Task::Read(job, line, reader)),
            Request::Close { job } => {
                incoming.remove(&job);
                lock(&work.jobs).remove(&job);
            }
        }
    }
    Ok(())
}

pub fn run(shipped: &Path, data: &Path) -> Result<()> {
    let folder = |path: &Path| path.canonicalize().with_context(|| format!("model folder {}", path.display()));
    let (shipped, data) = (folder(shipped)?, folder(data)?);
    rustix::process::nice(NICE).context("nice")?;
    // Before any thread: they inherit the sandbox.
    andromeda_sandbox::enter_reading(andromeda_sandbox::Profile::Model, &[&shipped, &data])?;
    let threads = std::thread::available_parallelism().map_or(1, usize::from).min(THREADS);
    let work = Arc::new(Work {
        engine: Engine::new(shipped, data),
        jobs: Mutex::new(HashMap::new()),
        tasks: Mutex::new(VecDeque::new()),
        waiting: Condvar::new(),
        gate: RwLock::new(()),
        out: Mutex::new(std::io::stdout()),
    });
    let all = Arc::new(ThreadPool::with_num_threads(threads));
    for _ in 0..threads {
        let (work, all) = (work.clone(), all.clone());
        std::thread::Builder::new().spawn(move || work.worker(&all)).context("start a worker")?;
    }
    serve(&work)
}
