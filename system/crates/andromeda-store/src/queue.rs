//! The one line of installs and removals: what waits, what runs, how the last ones ended.

use std::collections::VecDeque;
use std::time::{Duration, Instant};

/// How the ids of Android apps start.
pub const ANDROID: &str = "apk/";
/// Finished jobs a window can still show.
const KEEP: usize = 20;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Install,
    /// `data`: also the app's own files under ~/.var/app.
    Remove {
        data: bool,
    },
    Update,
    /// To the version before.
    Back,
    /// The parts that apps share; its app id is empty.
    Shared,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Self::Install => "install",
            Self::Remove { .. } => "remove",
            Self::Update => "update",
            Self::Back => "back",
            Self::Shared => "shared",
        }
    }
}

/// Where an app comes from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Source {
    Flathub,
    /// The distribution's own packages.
    System,
    Snap,
    /// Android apps. Its installs only: one that is here is removed as `File`, wherever it came from.
    FDroid,
    /// A downloaded `AppImage`, Debian package or Android app.
    File,
}

impl Source {
    pub fn name(self) -> &'static str {
        match self {
            Self::Flathub => "flathub",
            Self::System => "system",
            Self::Snap => "snap",
            Self::FDroid => "f-droid",
            Self::File => "file",
        }
    }

    pub fn from_name(name: &str) -> Option<Self> {
        [Self::Flathub, Self::System, Self::Snap, Self::FDroid].into_iter().find(|s| s.name() == name)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum State {
    Waiting,
    Running,
    Done,
    /// (reason word, the tool's own message)
    Failed(&'static str, String),
    Cancelled,
}

impl State {
    pub fn name(&self) -> &'static str {
        match self {
            Self::Waiting => "waiting",
            Self::Running => "running",
            Self::Done => "done",
            Self::Failed(..) => "failed",
            Self::Cancelled => "cancelled",
        }
    }

    pub fn ended(&self) -> bool {
        !matches!(self, Self::Waiting | Self::Running)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Job {
    pub number: u32,
    pub kind: Kind,
    pub source: Source,
    pub app: String,
    /// What the source calls the app: "app/<id>/<arch>/<branch>" for an install from Flathub, the name of a snap, the
    /// path of a file. Empty where the id is enough.
    pub reference: String,
    /// The permission words the person said yes to; an update brings nothing that reaches further. For a Debian package
    /// what goes for it.
    pub accepted: Vec<String>,
    /// A removal that the end of a trial asked for, not a person: it looks again before anything goes.
    pub trial: bool,
    pub state: State,
    /// It waits until then even when nothing else runs, so that it can be taken back.
    pub after: Option<Instant>,
    pub done: u64,
    /// Bytes to download; 0 until it is known, and for a removal.
    pub total: u64,
}

/// (number, kind, app id, state, bytes done, bytes to download, reason of a failure, the tool's own message, source)
pub type Row = (u32, String, String, String, u64, u64, String, String, String);

impl Job {
    /// The system's package manager finishes what it began. It takes back only the install of a downloaded file. An
    /// Android app is installed in place of its version before, so stopping halfway would leave neither; only its
    /// download can be stopped.
    fn cannot_stop(&self) -> bool {
        self.source == Source::System
            || (self.source == Source::FDroid && self.total > 0 && self.done >= self.total)
            || (self.source == Source::File
                && (matches!(self.kind, Kind::Remove { .. }) || self.app.starts_with(ANDROID)))
    }
}

impl From<&Job> for Row {
    fn from(job: &Job) -> Self {
        let (reason, message) = match &job.state {
            State::Failed(reason, message) => ((*reason).to_owned(), message.clone()),
            _ => Default::default(),
        };
        let (kind, state) = (job.kind.name().to_owned(), job.state.name().to_owned());
        (job.number, kind, job.app.clone(), state, job.done, job.total, reason, message, job.source.name().to_owned())
    }
}

/// What `cancel` found.
#[derive(Debug, PartialEq, Eq)]
pub enum Cancel {
    /// It waited and is out of the line.
    Dropped,
    /// It runs: the caller stops the work, which then ends the job.
    Stop,
    /// It runs and nothing can stop it: the system's package manager finishes what it began.
    Refused,
    /// It ended before, or there is no such job.
    Nothing,
}

#[derive(Debug, Default)]
pub struct Queue {
    jobs: VecDeque<Job>,
    last: u32,
}

impl Queue {
    /// Puts a job in line and returns its number. The same job already in line stays one job; the opposite job for the
    /// same app that still waits is dropped, so the last wish counts.
    pub fn add(&mut self, kind: Kind, app: &str, reference: &str) -> u32 {
        self.add_from(Source::Flathub, kind, app, reference)
    }

    pub fn add_from(&mut self, source: Source, kind: Kind, app: &str, reference: &str) -> u32 {
        if let Some(last) = self.jobs.iter_mut().rev().find(|j| j.app == app && !j.state.ended()) {
            if last.kind == kind && last.source == source {
                // A person asks for it now, also where the end of a trial had.
                last.trial = false;
                return last.number;
            }
            if last.state == State::Waiting {
                let number = last.number;
                self.end(number, State::Cancelled);
            }
        }
        self.last += 1;
        self.jobs.push_back(Job {
            number: self.last,
            kind,
            source,
            app: app.to_owned(),
            reference: reference.to_owned(),
            accepted: Vec::new(),
            trial: false,
            state: State::Waiting,
            after: None,
            done: 0,
            total: 0,
        });
        self.last
    }

    /// What the person said yes to for a job that waits; the last wish counts.
    pub fn accept(&mut self, number: u32, words: Vec<String>) {
        if let Some(job) = self.jobs.iter_mut().find(|j| j.number == number && j.state == State::Waiting) {
            job.accepted = words;
        }
    }

    /// Puts the removal at the end of a trial in line. `None` while a removal or an install of the app is in line: a
    /// trial never takes the place of what a person asked for.
    pub fn add_trial_removal(&mut self, app: &str, data: bool) -> Option<u32> {
        let asked = |j: &Job| j.app == app && !j.state.ended() && matches!(j.kind, Kind::Remove { .. } | Kind::Install);
        if self.jobs.iter().any(asked) {
            return None;
        }
        let number = self.add(Kind::Remove { data }, app, "");
        if let Some(job) = self.jobs.iter_mut().find(|j| j.number == number) {
            job.trial = true;
        }
        Some(number)
    }

    /// The app stays: the removal of its trial that still waits is dropped.
    pub fn drop_trial_removal(&mut self, app: &str) {
        let waits = |j: &&Job| j.trial && j.app == app && j.state == State::Waiting;
        let numbers: Vec<u32> = self.jobs.iter().filter(waits).map(|j| j.number).collect();
        for number in numbers {
            self.end(number, State::Cancelled);
        }
    }

    /// Whether the running removal goes ahead: a person's always, a trial's only while `due`. Otherwise it ends here,
    /// cancelled, so that a person who asks next gets a job of their own.
    pub fn proceed(&mut self, number: u32, due: bool) -> bool {
        let goes = due || !self.jobs.iter().any(|j| j.number == number && j.trial);
        if !goes {
            self.end(number, State::Cancelled);
        }
        goes
    }

    /// Lets a job that waits start no sooner than in `wait`. Once it is due it stays so.
    pub fn hold(&mut self, number: u32, wait: Duration) {
        if let Some(job) = self.jobs.iter_mut().find(|j| j.number == number && j.state == State::Waiting) {
            job.after = Some(Instant::now() + wait);
        }
    }

    /// When the next held job is due, if nothing else can start before.
    pub fn due(&self) -> Option<Instant> {
        if self.jobs.iter().any(|j| j.state == State::Running) {
            return None;
        }
        self.jobs.iter().filter(|j| j.state == State::Waiting).filter_map(|j| j.after).min()
    }

    /// The first waiting job that is due, now running; `None` while another one runs.
    pub fn start(&mut self) -> Option<Job> {
        if self.jobs.iter().any(|j| j.state == State::Running) {
            return None;
        }
        let now = Instant::now();
        let ready = |j: &Job| j.state == State::Waiting && j.after.is_none_or(|after| after <= now);
        let job = self.jobs.iter_mut().find(|j| ready(j))?;
        job.state = State::Running;
        Some(job.clone())
    }

    /// The running job turned out to be about `app`.
    pub fn rename(&mut self, number: u32, app: &str) {
        if let Some(job) = self.jobs.iter_mut().find(|j| j.number == number) {
            app.clone_into(&mut job.app);
        }
    }

    /// A job for `app` waits or runs.
    pub fn works_on(&self, app: &str) -> bool {
        self.jobs.iter().any(|j| j.app == app && !j.state.ended())
    }

    /// False when nothing changed. Progress never runs backwards.
    pub fn progress(&mut self, number: u32, done: u64, total: u64) -> bool {
        let Some(job) = self.jobs.iter_mut().find(|j| j.number == number && j.state == State::Running) else {
            return false;
        };
        let done = done.max(job.done).min(total);
        let changed = (job.done, job.total) != (done, total);
        (job.done, job.total) = (done, total);
        changed
    }

    pub fn end(&mut self, number: u32, state: State) {
        if let Some(job) = self.jobs.iter_mut().find(|j| j.number == number && !j.state.ended()) {
            if state == State::Done {
                job.done = job.total;
            }
            job.state = state;
        }
        let mut extra = self.jobs.iter().filter(|j| j.state.ended()).count().saturating_sub(KEEP);
        self.jobs.retain(|j| {
            let drop = extra > 0 && j.state.ended();
            extra -= usize::from(drop);
            !drop
        });
    }

    pub fn cancel(&mut self, number: u32) -> Cancel {
        let job = self.jobs.iter().find(|j| j.number == number);
        match job.map(|j| &j.state) {
            Some(State::Waiting) => {
                self.end(number, State::Cancelled);
                Cancel::Dropped
            }
            Some(State::Running) if job.is_some_and(Job::cannot_stop) => Cancel::Refused,
            Some(State::Running) => Cancel::Stop,
            _ => Cancel::Nothing,
        }
    }

    /// Forgets the jobs that ended.
    pub fn clear(&mut self) {
        self.jobs.retain(|j| !j.state.ended());
    }

    pub fn busy(&self) -> bool {
        self.jobs.iter().any(|j| !j.state.ended())
    }

    pub fn rows(&self) -> Vec<Row> {
        self.jobs.iter().map(Row::from).collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn states(queue: &Queue) -> Vec<(u32, &'static str)> {
        queue.jobs.iter().map(|j| (j.number, j.state.name())).collect()
    }

    #[test]
    fn one_job_runs_at_a_time_in_order() {
        let mut queue = Queue::default();
        let (a, b) = (queue.add(Kind::Install, "org.a.A", "r"), queue.add(Kind::Install, "org.b.B", "r"));
        assert_eq!(queue.start().map(|j| j.number), Some(a));
        assert!(queue.start().is_none(), "one at a time");
        assert!(queue.works_on("org.a.A") && queue.works_on("org.b.B") && !queue.works_on("org.c.C"));
        queue.end(a, State::Failed("network", "no".into()));
        assert!(!queue.works_on("org.a.A"));
        assert_eq!(queue.start().map(|j| j.number), Some(b), "a failure never stops the next one");
        queue.end(b, State::Done);
        assert!(!queue.busy());
    }

    #[test]
    fn asking_twice_is_one_job_and_the_last_wish_counts() {
        let mut queue = Queue::default();
        let running = queue.add(Kind::Install, "org.a.A", "r");
        queue.start();
        assert_eq!(queue.add(Kind::Install, "org.a.A", "r"), running);
        let first = queue.add(Kind::Install, "org.b.B", "r");
        assert_eq!(queue.add(Kind::Install, "org.b.B", "r"), first);
        let remove = queue.add(Kind::Remove { data: false }, "org.b.B", "");
        assert_eq!(states(&queue), [(running, "running"), (first, "cancelled"), (remove, "waiting")]);
        let after = queue.add(Kind::Remove { data: false }, "org.a.A", "");
        assert_ne!(after, running, "a running install ends first, then the removal runs");
        let flathub = queue.add(Kind::Install, "org.c.C", "r");
        let system = queue.add_from(Source::System, Kind::Install, "org.c.C", "");
        assert_eq!(states(&queue)[4..], [(flathub, "cancelled"), (system, "waiting")], "from one place only");
    }

    #[test]
    fn a_held_job_can_be_taken_back_and_never_blocks_the_line() {
        let mut queue = Queue::default();
        let gone = queue.add(Kind::Remove { data: false }, "org.a.A", "");
        queue.hold(gone, Duration::from_secs(60));
        assert!(queue.start().is_none() && queue.due().is_some());
        let install = queue.add(Kind::Install, "org.b.B", "r");
        assert_eq!(queue.start().map(|j| j.number), Some(install), "the next one goes first");
        assert!(queue.due().is_none(), "nothing can start now");
        queue.end(install, State::Done);
        assert_eq!(queue.cancel(gone), Cancel::Dropped);
        assert!(queue.due().is_none() && !queue.busy());
        let soon = queue.add(Kind::Remove { data: false }, "org.a.A", "");
        queue.hold(soon, Duration::ZERO);
        assert_eq!(queue.start().map(|j| j.number), Some(soon));
    }

    #[test]
    fn a_trial_never_takes_the_place_of_a_person_and_looks_again_before_it_goes() {
        let mut queue = Queue::default();
        let other = queue.add(Kind::Install, "org.z.Z", "r");
        queue.start();
        let kept = queue.add_trial_removal("org.a.A", true).unwrap();
        assert_eq!(queue.add_trial_removal("org.a.A", true), None, "it is in line");
        queue.drop_trial_removal("org.a.A");
        assert_eq!(states(&queue), [(other, "running"), (kept, "cancelled")], "kept while it waited");

        let mine = queue.add(Kind::Remove { data: false }, "org.a.A", "");
        assert_eq!(queue.add_trial_removal("org.a.A", true), None, "what the person asked for stays as asked");
        queue.drop_trial_removal("org.a.A");
        queue.end(other, State::Done);
        assert_eq!(queue.start().map(|j| j.number), Some(mine));
        assert!(queue.proceed(mine, false), "a person's removal never looks at the trial");
        queue.end(mine, State::Done);

        let open = queue.add_trial_removal("org.b.B", true).unwrap();
        queue.start();
        assert!(!queue.proceed(open, false));
        assert_ne!(queue.add(Kind::Remove { data: true }, "org.b.B", ""), open, "it ended where it looked");
        queue.drop_trial_removal("org.b.B");
        let asked = queue.start().unwrap().number;
        queue.end(asked, State::Done);

        let both = queue.add_trial_removal("org.c.C", true).unwrap();
        queue.start();
        assert_eq!(queue.add(Kind::Remove { data: true }, "org.c.C", ""), both);
        assert!(queue.proceed(both, false), "the person asked while it ran");
    }

    #[test]
    fn cancel_tells_what_to_stop() {
        let mut queue = Queue::default();
        let (a, b) = (queue.add(Kind::Install, "org.a.A", "r"), queue.add(Kind::Install, "org.b.B", "r"));
        queue.start();
        assert_eq!(queue.cancel(a), Cancel::Stop);
        assert_eq!(queue.cancel(b), Cancel::Dropped);
        assert_eq!(queue.cancel(b), Cancel::Nothing);
        assert_eq!(queue.cancel(99), Cancel::Nothing);
        queue.end(a, State::Cancelled);
        let system = queue.add_from(Source::System, Kind::Install, "org.a.A", "");
        assert_eq!(queue.start().map(|j| j.number), Some(system));
        assert_eq!(queue.cancel(system), Cancel::Refused);
        let waits = queue.add_from(Source::System, Kind::Install, "org.b.B", "");
        assert_eq!(queue.cancel(waits), Cancel::Dropped);
        queue.end(system, State::Done);
        for (id, found) in [("appimage/a", Cancel::Stop), ("apk/org.a.A", Cancel::Refused)] {
            let file = queue.add_from(Source::File, Kind::Install, id, "/a");
            assert_eq!(queue.start().map(|j| j.number), Some(file));
            assert_eq!(queue.cancel(file), found, "{id}");
            queue.end(file, State::Done);
        }
        let android = queue.add_from(Source::FDroid, Kind::Install, "apk/org.b.B", "");
        assert_eq!(queue.start().map(|j| j.number), Some(android));
        queue.progress(android, 5, 10);
        assert_eq!(queue.cancel(android), Cancel::Stop, "while it is fetched");
        queue.progress(android, 10, 10);
        assert_eq!(queue.cancel(android), Cancel::Refused, "while it is put in place");
        queue.end(android, State::Done);
    }

    #[test]
    fn progress_never_runs_backwards() {
        let mut queue = Queue::default();
        let a = queue.add(Kind::Install, "org.a.A", "r");
        assert!(!queue.progress(a, 1, 10), "it does not run yet");
        queue.start();
        assert!(queue.progress(a, 5, 10));
        assert!(!queue.progress(a, 3, 10));
        assert!(queue.progress(a, 50, 10));
        assert_eq!((queue.jobs[0].done, queue.jobs[0].total), (10, 10));
    }

    #[test]
    fn old_jobs_are_forgotten_and_open_ones_kept() {
        let mut queue = Queue::default();
        for n in 0..30 {
            let number = queue.add(Kind::Install, &format!("org.a.A{n}"), "r");
            queue.start();
            queue.end(number, State::Done);
        }
        let waiting = queue.add(Kind::Install, "org.b.B", "r");
        assert_eq!(queue.jobs.len(), KEEP + 1);
        queue.clear();
        assert_eq!(states(&queue), [(waiting, "waiting")]);
    }
}
