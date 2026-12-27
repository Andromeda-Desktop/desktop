//! Memory job guard: before systemd-oomd would kill a whole cgroup (a Terminal tab with its shell), pause the largest
//! job that is not the tab or app itself, then stop it if memory keeps rising, or resume it once memory is calm
//! (.agent/memory-guard/1-job-guard.md).
//! Pure: the caller scans units, reads pressure, passes the time and carries out the actions.

pub type Ms = u64;

/// oomd kills at more than 90 % RAM and 90 % swap used; the guard acts below that.
pub const PAUSE_LINE: f64 = 0.85;
/// From here the caller looks at the pressure each second, so the pause line is never crossed unseen.
pub const WATCH_LINE: f64 = 0.80;
pub const STOP_LINE: f64 = 0.88;
pub const CRITICAL_PAUSE_MS: Ms = 10_000;
pub const CRITICAL_STOP_MS: Ms = 30_000;
/// oomd also kills a whole cgroup of `app.slice` once the slice's `full avg10` stays over its limit (60 % by default,
/// 80 % on `CachyOS`) for 30 s, however much RAM is free: pause and stop both come before the default limit's 30 s end.
pub const STALL_LINE: f64 = 50.0;
/// From here the caller looks each second.
pub const STALL_WATCH_LINE: f64 = 20.0;
pub const STALL_PAUSE_MS: Ms = 5_000;
pub const STALL_STOP_MS: Ms = 15_000;
/// Memory counts as full for good (`Full`) from here: with swap this full nothing of an app can move out any more, and
/// the kernel still counts the program files it keeps dropping as available.
pub const FULL_SWAP_LINE: f64 = 0.95;
/// Or once compressed swap takes this share of RAM itself: more would leave the apps too little to run in.
pub const FULL_PACKED_LINE: f64 = 0.5;
pub const REREAD_LINE: f64 = 50.0;
/// Full memory and swap with programs waiting on them, this long without a break: one process of the apps ends.
pub const FULL_MS: Ms = 8_000;
pub const SETTLE_MS: Ms = 5_000;
pub const GRACE_MS: Ms = 120_000;
/// A paused job continues after this long without pressure. Each time it must be paused again the wait doubles, so a
/// job that fills memory whenever it runs gets ever smaller shares of the time instead of flapping.
pub const CALM_RESUME_MS: Ms = 30_000;
pub const CALM_RESUME_MAX_MS: Ms = 480_000;
pub const MIN_UNIT_BYTES: u64 = 100 << 20;
/// The foreground job of a tab is taken only when no other unit is at least this big.
pub const FOREGROUND_AFTER_BYTES: u64 = 500 << 20;

/// A unit's identity across scans: the start time keeps a reused pid from matching.
#[derive(Clone, PartialEq, Eq, Hash, Debug)]
pub struct UnitKey {
    pub cgroup: String,
    pub pid: u32,
    pub start_ticks: u64,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    /// Another session inside the cgroup (an agent tool, a leaked test session with its orphans).
    ForeignSession,
    /// A child subtree of a process in the root's session that is not the root (clangd, a compiler under make).
    Subtree,
    /// The foreground group of a tab, or an unfocused app's main process with its group.
    Foreground,
    /// The tab's shell or the focused app: never signalled.
    Protected,
}

#[derive(Clone, PartialEq, Debug)]
pub struct Unit {
    pub key: UnitKey,
    pub kind: Kind,
    pub bytes: u64,
    /// Its cgroup's own `full avg10` is over the watch line: it takes part in a stall of the slice, which adds up the
    /// stalls of its cgroups (a build at its memory cap, a tab that thrashes).
    pub stalled: bool,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Pressure {
    /// Used share of RAM and of swap, 0..=1, as oomd counts them; no swap counts as full.
    pub ram_used: f64,
    pub swap_used: f64,
    pub critical: bool,
    /// `full avg10` of `app.slice`, 0..=100.
    pub stall: f64,
    /// The apps' `io full avg10`, 0..=100, while the disk reads files again that memory just dropped; else 0. The
    /// kernel's memory pressure leaves this wait out.
    pub reread: f64,
    /// The share of RAM that zram fills with what was swapped out, 0..=1.
    pub packed: f64,
}

impl Pressure {
    pub fn above(self, line: f64) -> bool {
        self.ram_used >= line && self.swap_used >= line
    }

    pub fn stalled(self) -> bool {
        self.stall >= STALL_LINE
    }

    /// Below every line from which the guard watches closely.
    fn calm(self) -> bool {
        !self.critical && !self.above(WATCH_LINE) && self.stall < STALL_WATCH_LINE
    }
}

/// Since when each condition holds without a break; a pause, a resume and a stop start all again.
#[derive(Clone, Copy, PartialEq, Debug, Default)]
struct Since {
    critical: Option<Ms>,
    stalled: Option<Ms>,
    calm: Option<Ms>,
}

impl Since {
    fn step(self, now: Ms, pressure: Pressure) -> Self {
        Self {
            critical: pressure.critical.then(|| self.critical.unwrap_or(now)),
            stalled: pressure.stalled().then(|| self.stalled.unwrap_or(now)),
            calm: pressure.calm().then(|| self.calm.unwrap_or(now)),
        }
    }

    fn critical_for(self, now: Ms, ms: Ms) -> bool {
        self.critical.is_some_and(|since| now - since >= ms)
    }

    fn stalled_for(self, now: Ms, ms: Ms) -> bool {
        self.stalled.is_some_and(|since| now - since >= ms)
    }

    fn calm_for(self, now: Ms, ms: Ms) -> bool {
        self.calm.is_some_and(|since| now - since >= ms)
    }
}

/// The units a tick decides on. Listing them reads `/proc` of every app process, so a tick that needs none gets none.
#[derive(Clone, PartialEq, Eq, Debug)]
pub enum Look {
    Nothing,
    /// The units of the paused job's cgroup.
    Paused(String),
    /// Every unit: a job has to be chosen.
    All,
}

/// What memory asks of a guard that holds no job.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Need {
    None,
    Pause,
    /// Pause a job even when the user resumed it a moment ago.
    PauseAny,
}

impl Need {
    /// For RAM that runs short.
    fn for_room(now: Ms, since: Since, pressure: Pressure) -> Self {
        if pressure.above(STOP_LINE) {
            Self::PauseAny
        } else if pressure.above(PAUSE_LINE) || since.critical_for(now, CRITICAL_PAUSE_MS) {
            Self::Pause
        } else {
            Self::None
        }
    }

    /// For programs that wait on memory while there is RAM to spare.
    fn for_stall(now: Ms, since: Since) -> Self {
        if since.stalled_for(now, STALL_STOP_MS) {
            Self::PauseAny
        } else if since.stalled_for(now, STALL_PAUSE_MS) {
            Self::Pause
        } else {
            Self::None
        }
    }
}

#[derive(Clone, PartialEq, Debug)]
pub enum Action {
    Pause(Unit),
    Resume(UnitKey),
    Stop(UnitKey),
}

#[derive(Clone, PartialEq, Debug)]
enum Mode {
    Watching {
        since: Since,
        settle_until: Ms,
    },
    /// `since`: no earlier than the pause.
    Paused {
        unit: Unit,
        since: Since,
    },
}

#[derive(Debug)]
pub struct Guard {
    mode: Mode,
    /// Units the user resumed and until when the guard leaves them alone below the stop line.
    grace: Vec<(UnitKey, Ms)>,
    /// Units that continued by themselves, and the calm time each needs the next time.
    waits: Vec<(UnitKey, Ms)>,
}

impl Guard {
    /// A guard holds nothing at start: the caller resumes every paused cgroup it finds that the guard does not hold,
    /// so a restart leaves no job frozen.
    pub fn new() -> Self {
        Self { mode: Self::watching(0), grace: Vec::new(), waits: Vec::new() }
    }

    fn watching(settle_until: Ms) -> Mode {
        Mode::Watching { since: Since::default(), settle_until }
    }

    /// The unit the guard holds paused.
    pub fn paused(&self) -> Option<&Unit> {
        match &self.mode {
            Mode::Watching { .. } => None,
            Mode::Paused { unit, .. } => Some(unit),
        }
    }

    /// The units the `tick` of the same time and pressure needs.
    pub fn look(&self, now: Ms, pressure: Pressure) -> Look {
        match &self.mode {
            Mode::Paused { unit, .. } => Look::Paused(unit.key.cgroup.clone()),
            Mode::Watching { settle_until, .. } if now < *settle_until => Look::Nothing,
            Mode::Watching { since, .. } => {
                let since = since.step(now, pressure);
                match (Need::for_room(now, since, pressure), Need::for_stall(now, since)) {
                    (Need::None, Need::None) => Look::Nothing,
                    _ => Look::All,
                }
            }
        }
    }

    pub fn tick(&mut self, now: Ms, pressure: Pressure, units: &[Unit]) -> Vec<Action> {
        self.grace.retain(|(_, until)| *until > now);
        match self.mode.clone() {
            Mode::Paused { unit, since } => {
                let Some(current) = units.iter().find(|u| u.key == unit.key) else {
                    self.mode = Self::watching(now);
                    return Vec::new();
                };
                // The user focused its window: they came to use it.
                if current.kind == Kind::Protected {
                    return self.user_resume(now, &unit.key);
                }
                let since = since.step(now, pressure);
                if pressure.above(STOP_LINE)
                    || since.critical_for(now, CRITICAL_STOP_MS)
                    || (unit.stalled && since.stalled_for(now, STALL_STOP_MS))
                {
                    self.mode = Self::watching(now + SETTLE_MS);
                    return vec![Action::Stop(unit.key)];
                }
                if since.calm_for(now, self.calm_wait(&unit.key)) {
                    return self.calm_resume(now, unit.key);
                }
                self.mode = Mode::Paused { unit, since };
                Vec::new()
            }
            Mode::Watching { since, settle_until } => {
                let since = since.step(now, pressure);
                self.mode = Mode::Watching { since, settle_until };
                if now < settle_until {
                    return Vec::new();
                }
                let (room, stall) = (Need::for_room(now, since, pressure), Need::for_stall(now, since));
                let full = room == Need::PauseAny;
                // A stall with RAM to spare is ended only by a job that takes part in it; short RAM by any.
                let in_stall = match stall {
                    Need::None => None,
                    Need::Pause | Need::PauseAny => self.choose(units, full || stall == Need::PauseAny, true),
                };
                let unit = in_stall.or_else(|| match room {
                    Need::None => None,
                    Need::Pause | Need::PauseAny => self.choose(units, full, false),
                });
                let Some(unit) = unit else { return Vec::new() };
                self.waits.retain(|(key, _)| units.iter().any(|u| u.key == *key));
                self.mode = Mode::Paused { unit: unit.clone(), since: Since::default().step(now, pressure) };
                vec![Action::Pause(unit)]
            }
        }
    }

    fn calm_wait(&self, key: &UnitKey) -> Ms {
        self.waits.iter().find(|(k, _)| k == key).map_or(CALM_RESUME_MS, |(_, wait)| *wait)
    }

    /// Unlike the user's resume it gives no grace: the job is paused again as soon as memory is short.
    fn calm_resume(&mut self, now: Ms, key: UnitKey) -> Vec<Action> {
        let next = (self.calm_wait(&key) * 2).min(CALM_RESUME_MAX_MS);
        self.waits.retain(|(k, _)| *k != key);
        self.waits.push((key.clone(), next));
        self.mode = Self::watching(now);
        vec![Action::Resume(key)]
    }

    pub fn user_resume(&mut self, now: Ms, key: &UnitKey) -> Vec<Action> {
        match &self.mode {
            Mode::Paused { unit, .. } if unit.key == *key => {
                self.mode = Self::watching(now);
                self.grace.push((key.clone(), now + GRACE_MS));
                vec![Action::Resume(key.clone())]
            }
            Mode::Paused { .. } | Mode::Watching { .. } => Vec::new(),
        }
    }

    pub fn user_stop(&mut self, now: Ms, key: &UnitKey) -> Vec<Action> {
        match &self.mode {
            Mode::Paused { unit, .. } if unit.key == *key => {
                self.mode = Self::watching(now + SETTLE_MS);
                vec![Action::Stop(key.clone())]
            }
            Mode::Paused { .. } | Mode::Watching { .. } => Vec::new(),
        }
    }

    /// The largest unit of the first kind that has one big enough; a resumed unit only when `urgent`, and with
    /// `in_stall` only units that take part in the stall.
    fn choose(&self, units: &[Unit], urgent: bool, in_stall: bool) -> Option<Unit> {
        let eligible = |u: &&Unit| {
            u.bytes >= MIN_UNIT_BYTES
                && (!in_stall || u.stalled)
                && (urgent || !self.grace.iter().any(|(k, _)| *k == u.key))
        };
        let largest = |kinds: &[Kind]| {
            units.iter().filter(|u| kinds.contains(&u.kind)).filter(eligible).max_by_key(|u| u.bytes).cloned()
        };
        let jobs = largest(&[Kind::ForeignSession, Kind::Subtree]);
        match jobs {
            Some(unit) if unit.bytes >= FOREGROUND_AFTER_BYTES => Some(unit),
            jobs => largest(&[Kind::Foreground]).or(jobs),
        }
    }
}

/// What is left when no job may be paused: the user's apps themselves fill the memory. With swap full too, the kernel
/// keeps reading program files back from the disk instead of giving up, for minutes on a slow one; with room in swap,
/// oomd ends a whole browser after 30 s of stall. One process goes before that, the one the kernel would take: a page,
/// when a browser fills it.
#[derive(Debug, Default)]
pub struct Full {
    no_room: Option<Ms>,
    stalled: Option<Ms>,
    settle_until: Ms,
}

impl Full {
    /// Whether to end one process now. `busy`: the guard holds a job, or just acted on one.
    pub fn step(&mut self, now: Ms, pressure: Pressure, busy: bool) -> bool {
        let watched = !busy && now >= self.settle_until && pressure.ram_used >= WATCH_LINE;
        let no_room = pressure.swap_used >= FULL_SWAP_LINE || pressure.packed >= FULL_PACKED_LINE;
        let waiting = pressure.critical || pressure.stall >= STALL_WATCH_LINE || pressure.reread >= REREAD_LINE;
        let held = |since: &mut Option<Ms>, holds: bool, ms: Ms| {
            *since = holds.then(|| since.unwrap_or(now));
            since.is_some_and(|since| now - since >= ms)
        };
        let full = held(&mut self.no_room, watched && no_room && waiting, FULL_MS);
        let stalled = held(&mut self.stalled, watched && pressure.stalled(), STALL_STOP_MS);
        if full || stalled {
            *self = Self { settle_until: now + SETTLE_MS, ..Self::default() };
        }
        full || stalled
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Rng(u64);

    impl Rng {
        fn below(&mut self, n: u64) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0 % n
        }
    }

    const KINDS: [Kind; 4] = [Kind::ForeignSession, Kind::Subtree, Kind::Foreground, Kind::Protected];
    const SIZES: [u64; 5] = [10 << 20, 150 << 20, 400 << 20, 600 << 20, 4 << 30];

    fn key(pid: u32) -> UnitKey {
        UnitKey { cgroup: format!("app.slice/tab-{}.scope", pid % 3), pid, start_ticks: u64::from(pid) * 7 }
    }

    fn random_units(rng: &mut Rng) -> Vec<Unit> {
        let mut units = Vec::new();
        for pid in 1..=6u32 {
            if rng.below(5) == 0 {
                continue;
            }
            let kind = KINDS[usize::try_from(rng.below(4)).unwrap_or_default()];
            let bytes = SIZES[usize::try_from(rng.below(5)).unwrap_or_default()];
            units.push(Unit { key: key(pid), kind, bytes, stalled: rng.below(3) == 0 });
        }
        units
    }

    /// The level and the stall come in stretches of about ten ticks and the calm in longer ones, so the times that
    /// count them are reached and missed.
    fn random_pressure(rng: &mut Rng, critical: &mut bool, stalled: &mut bool, calm: &mut bool) -> Pressure {
        if rng.below(if *calm { 40 } else { 12 }) == 0 {
            *calm = !*calm;
        }
        if *calm {
            return Pressure { ram_used: 0.95, swap_used: 0.5, critical: false, stall: 19.0, reread: 0.0, packed: 0.0 };
        }
        let level = [0.5, 0.84, 0.86, 0.89, 0.95];
        let ram_used = level[usize::try_from(rng.below(5)).unwrap_or_default()];
        let swap_used = level[usize::try_from(rng.below(5)).unwrap_or_default()];
        if rng.below(10) == 0 {
            *critical = !*critical;
        }
        if rng.below(10) == 0 {
            *stalled = !*stalled;
        }
        Pressure {
            ram_used,
            swap_used,
            critical: *critical,
            stall: if *stalled { 85.0 } else { 49.0 },
            reread: 0.0,
            packed: 0.0,
        }
    }

    /// The unit the spec picks: largest job (foreign session or subtree) of at least 500 MB; else the largest
    /// foreground unit; else the largest job; each at least 100 MB and, unless urgent, not in grace. With `in_stall`,
    /// only units that take part in the stall.
    fn expected_choice<'a>(
        units: &'a [Unit],
        grace: &[(UnitKey, Ms)],
        urgent: bool,
        in_stall: bool,
    ) -> Option<&'a Unit> {
        let free = |u: &Unit| u.bytes >= MIN_UNIT_BYTES && (urgent || !grace.iter().any(|(k, _)| *k == u.key));
        let ok = |u: &&Unit| free(u) && (u.stalled || !in_stall);
        let jobs = units.iter().filter(|u| matches!(u.kind, Kind::ForeignSession | Kind::Subtree)).filter(ok);
        let job = jobs.max_by_key(|u| u.bytes);
        if job.is_some_and(|u| u.bytes >= FOREGROUND_AFTER_BYTES) {
            return job;
        }
        units.iter().filter(|u| u.kind == Kind::Foreground).filter(ok).max_by_key(|u| u.bytes).or(job)
    }

    /// What the spec says the guard holds, stepped beside it.
    #[derive(Default)]
    struct Model {
        seed: u64,
        paused: Option<Unit>,
        resumed_at: Vec<(UnitKey, Ms)>,
        stopped: Vec<UnitKey>,
        settle_until: Ms,
        critical_since: Option<Ms>,
        stalled_since: Option<Ms>,
        calm_since: Option<Ms>,
        /// How often each unit continued by itself since it was first seen.
        continued: Vec<UnitKey>,
    }

    impl Model {
        fn release(&mut self, settle_until: Ms) {
            self.paused = None;
            self.settle_until = settle_until;
            self.critical_since = None;
            self.stalled_since = None;
            self.calm_since = None;
        }

        fn user(&mut self, now: Ms, target: &UnitKey, stop: bool, out: &[Action]) {
            let seed = self.seed;
            if !self.paused.as_ref().is_some_and(|u| u.key == *target) {
                assert!(out.is_empty(), "seed {seed}: user action on a unit the guard does not hold");
                return;
            }
            if stop {
                assert_eq!(out, [Action::Stop(target.clone())], "seed {seed}");
                self.stopped.push(target.clone());
                self.release(now + SETTLE_MS);
            } else {
                assert_eq!(out, [Action::Resume(target.clone())], "seed {seed}");
                self.resumed_at.push((target.clone(), now));
                self.release(now);
            }
        }

        fn tick(&mut self, now: Ms, pressure: Pressure, units: &[Unit], out: &[Action]) {
            let seed = self.seed;
            let grace: Vec<(UnitKey, Ms)> = self
                .resumed_at
                .iter()
                .filter(|(_, at)| at + GRACE_MS > now)
                .map(|(k, at)| (k.clone(), at + GRACE_MS))
                .collect();
            self.critical_since = pressure.critical.then(|| self.critical_since.unwrap_or(now));
            self.stalled_since = (pressure.stall >= STALL_LINE).then(|| self.stalled_since.unwrap_or(now));
            let calm = !pressure.critical && !pressure.above(WATCH_LINE) && pressure.stall < STALL_WATCH_LINE;
            self.calm_since = calm.then(|| self.calm_since.unwrap_or(now));
            let stalled_for = |ms: Ms| self.stalled_since.is_some_and(|s| now - s >= ms);
            let Some(unit) = self.paused.clone() else {
                let full = pressure.above(STOP_LINE);
                let short =
                    pressure.above(PAUSE_LINE) || self.critical_since.is_some_and(|s| now - s >= CRITICAL_PAUSE_MS);
                let mut expect = None;
                if now >= self.settle_until && stalled_for(STALL_PAUSE_MS) {
                    expect = expected_choice(units, &grace, full || stalled_for(STALL_STOP_MS), true);
                }
                if now >= self.settle_until && short && expect.is_none() {
                    expect = expected_choice(units, &grace, full, false);
                }
                match (out, expect) {
                    ([Action::Pause(unit)], Some(want)) => {
                        assert_eq!(unit, want, "seed {seed}: wrong unit");
                        assert!(short || unit.stalled, "seed {seed}: paused a job outside the stall");
                        assert!(
                            full || (unit.stalled && stalled_for(STALL_STOP_MS))
                                || !grace.iter().any(|(k, _)| *k == unit.key),
                            "seed {seed}: resumed unit paused again below the stop line"
                        );
                        self.paused = Some(unit.clone());
                        self.critical_since = pressure.critical.then_some(now);
                        self.stalled_since = self.stalled_since.map(|_| now);
                        self.calm_since = calm.then_some(now);
                        self.continued.retain(|k| units.iter().any(|u| u.key == *k));
                    }
                    ([], None) => {}
                    (out, want) => panic!("seed {seed}: got {out:?}, want pause of {want:?}"),
                }
                return;
            };
            // Critical for 30 s, or for a job of the stall 15 s of it on end, counted from the pause at the earliest.
            let long = self.critical_since.is_some_and(|s| now - s >= CRITICAL_STOP_MS)
                || (unit.stalled && stalled_for(STALL_STOP_MS));
            match units.iter().find(|u| u.key == unit.key) {
                None => {
                    assert!(out.is_empty(), "seed {seed}: acted on a unit that exited: {out:?}");
                    self.release(now);
                }
                Some(current) if current.kind == Kind::Protected => {
                    assert_eq!(out, [Action::Resume(unit.key.clone())], "seed {seed}: focused");
                    self.resumed_at.push((unit.key, now));
                    self.release(now);
                }
                Some(_) if pressure.above(STOP_LINE) || long => {
                    assert_eq!(out, [Action::Stop(unit.key.clone())], "seed {seed}");
                    self.stopped.push(unit.key);
                    self.release(now + SETTLE_MS);
                }
                Some(_) => {
                    let times = self.continued.iter().filter(|k| **k == unit.key).count();
                    let wait = [30_000, 60_000, 120_000, 240_000, 480_000][times.min(4)];
                    if self.calm_since.is_some_and(|s| now - s >= wait) {
                        assert_eq!(out, [Action::Resume(unit.key.clone())], "seed {seed}: calm");
                        self.continued.push(unit.key);
                        self.release(now);
                    } else {
                        assert!(out.is_empty(), "seed {seed}: {out:?} while one unit is paused");
                    }
                }
            }
        }
    }

    #[test]
    fn random_runs_keep_the_guard_invariants() {
        for seed in 1..=3000u64 {
            let mut rng = Rng(seed.wrapping_mul(0x9E37_79B9_7F4A_7C15) | 1);
            let mut guard = Guard::new();
            let mut model = Model { seed, ..Model::default() };
            let mut now: Ms = 0;
            let mut units = random_units(&mut rng);
            let (mut critical, mut stalled, mut calm) = (false, false, false);
            for _ in 0..120 {
                now += 500 + 500 * rng.below(8);
                if rng.below(4) == 0 {
                    units = random_units(&mut rng);
                }
                let held = model.paused.as_ref().map(|u| u.key.clone());
                let event = rng.below(10);
                let actions = if event < 2 {
                    let stop = event == 1;
                    let target = held.unwrap_or_else(|| key(1 + u32::from(stop)));
                    let out = if stop { guard.user_stop(now, &target) } else { guard.user_resume(now, &target) };
                    model.user(now, &target, stop, &out);
                    out
                } else {
                    let pressure = random_pressure(&mut rng, &mut critical, &mut stalled, &mut calm);
                    let seen: Vec<Unit> = match guard.look(now, pressure) {
                        Look::Nothing => Vec::new(),
                        Look::Paused(cgroup) => {
                            assert_eq!(Some(&cgroup), held.as_ref().map(|k| &k.cgroup), "seed {seed}");
                            units.iter().filter(|u| u.key.cgroup == cgroup).cloned().collect()
                        }
                        Look::All => units.clone(),
                    };
                    let out = guard.tick(now, pressure, &seen);
                    model.tick(now, pressure, &units, &out);
                    out
                };
                for action in &actions {
                    match action {
                        Action::Pause(u) => assert_ne!(u.kind, Kind::Protected, "seed {seed}: protected unit"),
                        Action::Stop(k) => assert!(model.stopped.contains(k), "seed {seed}: stop without pause first"),
                        Action::Resume(_) => {}
                    }
                }
                assert_eq!(guard.paused(), model.paused.as_ref(), "seed {seed}: guard and model disagree");
            }
        }
    }

    #[test]
    fn a_build_in_a_tab_is_paused_then_stopped_and_the_shell_never() {
        let shell = Unit { key: key(1), kind: Kind::Protected, bytes: 8 << 30, stalled: false };
        let agent = Unit { key: key(2), kind: Kind::Foreground, bytes: 300 << 20, stalled: false };
        let build = Unit { key: key(3), kind: Kind::ForeignSession, bytes: 12 << 30, stalled: false };
        let units = [shell, agent, build.clone()];
        let mut guard = Guard::new();
        let calm = Pressure { ram_used: 0.6, swap_used: 0.3, critical: false, stall: 0.0, reread: 0.0, packed: 0.0 };
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, ..calm };
        let full = Pressure { ram_used: 0.89, swap_used: 0.89, ..calm };
        assert!(guard.tick(1_000, calm, &units).is_empty());
        assert_eq!(guard.tick(2_000, tight, &units), vec![Action::Pause(build.clone())]);
        assert!(guard.tick(3_000, tight, &units).is_empty());
        assert_eq!(guard.tick(4_000, full, &units), vec![Action::Stop(build.key)]);
    }

    /// A job that nobody answers for continues once memory is calm, sooner than one that fills it each time.
    #[test]
    fn a_paused_job_continues_when_memory_is_calm_again() {
        let build = Unit { key: key(3), kind: Kind::ForeignSession, bytes: 12 << 30, stalled: false };
        let units = [build.clone()];
        let mut guard = Guard::new();
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, critical: false, stall: 0.0, reread: 0.0, packed: 0.0 };
        let calm = Pressure { ram_used: 0.6, swap_used: 0.86, ..tight };
        let mut now = 0;
        for wait in [30, 60, 120, 240, 480, 480] {
            assert_eq!(guard.tick(now, tight, &units), vec![Action::Pause(build.clone())]);
            let paused = now;
            let acted = loop {
                now += 1_000;
                let out = guard.tick(now, calm, &units);
                if !out.is_empty() {
                    break out;
                }
            };
            assert_eq!(acted, vec![Action::Resume(build.key.clone())]);
            assert_eq!(now - paused, (wait + 1) * 1_000, "calm counts from the first calm look");
            now += 1_000;
        }
    }

    /// A job left paused for minutes is not stopped by one critical moment: critical must last 30 s.
    #[test]
    fn a_long_paused_job_is_stopped_only_after_30_s_of_critical() {
        let build = Unit { key: key(3), kind: Kind::ForeignSession, bytes: 12 << 30, stalled: false };
        let units = [build.clone()];
        let mut guard = Guard::new();
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, critical: false, stall: 0.0, reread: 0.0, packed: 0.0 };
        let critical = Pressure { critical: true, ..tight };
        assert_eq!(guard.tick(0, tight, &units), vec![Action::Pause(build.clone())]);
        assert!(guard.tick(600_000, critical, &units).is_empty());
        assert!(guard.tick(601_000, tight, &units).is_empty());
        assert!(guard.tick(602_000, critical, &units).is_empty());
        assert!(guard.tick(631_000, critical, &units).is_empty());
        assert_eq!(guard.tick(632_000, critical, &units), vec![Action::Stop(build.key)]);
    }

    /// The focused app stalls alone: no other job is paused for it, and one paused for RAM is not stopped for it.
    #[test]
    fn a_stall_never_costs_a_job_outside_it() {
        let app = Unit { key: key(1), kind: Kind::Protected, bytes: 8 << 30, stalled: true };
        let build = Unit { key: key(2), kind: Kind::ForeignSession, bytes: 9 << 30, stalled: false };
        let units = [app, build.clone()];
        let stall = Pressure { ram_used: 0.6, swap_used: 0.3, critical: false, stall: 70.0, reread: 0.0, packed: 0.0 };
        let mut guard = Guard::new();
        for second in 0..60 {
            assert!(guard.tick(second * 1_000, stall, &units).is_empty());
        }
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, ..stall };
        assert_eq!(guard.tick(60_000, tight, &units), vec![Action::Pause(build)]);
        for second in 61..120 {
            assert!(guard.tick(second * 1_000, stall, &units).is_empty());
        }
    }

    /// Apps stall while RAM looks free: the stalled job goes, not a larger one elsewhere, before oomd's 30 s are over.
    #[test]
    fn a_stall_with_ram_to_spare_takes_the_stalled_job_before_oomd_does() {
        let agent = Unit { key: key(1), kind: Kind::ForeignSession, bytes: 14 << 30, stalled: false };
        let build = Unit { key: key(2), kind: Kind::ForeignSession, bytes: 9 << 30, stalled: true };
        let units = [agent, build.clone()];
        let mut guard = Guard::new();
        let stall = Pressure { ram_used: 0.6, swap_used: 0.3, critical: false, stall: 85.6, reread: 0.0, packed: 0.0 };
        let mut acted = Vec::new();
        for second in 0..30 {
            acted.extend(guard.tick(second * 1_000, stall, &units).into_iter().map(|a| (second, a)));
            if acted.len() == 2 {
                break;
            }
        }
        assert_eq!(acted, vec![(5, Action::Pause(build.clone())), (20, Action::Stop(build.key))]);
    }

    #[test]
    fn one_process_ends_once_all_is_full_and_stuck() {
        let full = Pressure { ram_used: 0.9, swap_used: 0.99, critical: true, stall: 0.0, reread: 0.0, packed: 0.0 };
        let mut last = Full::default();
        assert!(!last.step(0, full, false));
        assert!(!last.step(FULL_MS - 1, full, false));
        assert!(last.step(FULL_MS, full, false));
        // The next one waits until the first has gone and the computer is stuck again.
        assert!(!last.step(FULL_MS + 1_000, full, false));
        let again = FULL_MS + SETTLE_MS;
        assert!(!last.step(again, full, false));
        assert!(last.step(again + FULL_MS, full, false));
    }

    #[test]
    fn nothing_ends_while_swap_has_room_or_the_guard_has_a_job() {
        let ends = |pressure: Pressure, busy: bool| {
            let mut last = Full::default();
            (0..60).any(|s| last.step(s * 1_000, pressure, busy))
        };
        let full = Pressure { ram_used: 0.95, swap_used: 0.95, critical: true, stall: 60.0, reread: 0.0, packed: 0.0 };
        assert!(ends(full, false));
        assert!(!ends(full, true));
        assert!(!ends(Pressure { swap_used: 0.9, stall: 45.0, ..full }, false));
        assert!(!ends(Pressure { ram_used: 0.75, ..full }, false));
        // Full, and yet every program goes on.
        assert!(!ends(Pressure { critical: false, stall: 0.0, ..full }, false));
        assert!(ends(Pressure { swap_used: 0.7, packed: 0.55, stall: 45.0, ..full }, false));
        // Swap has room, but the apps stand still: before oomd's 30 s are over.
        let mut last = Full::default();
        let stall = Pressure { swap_used: 0.6, stall: 70.0, ..full };
        assert_eq!((0..60).find(|s| last.step(s * 1_000, stall, false)), Some(15));
        // Only the disk shows it: the same program files are read again and again.
        assert!(ends(Pressure { ram_used: 0.87, critical: false, stall: 0.0, reread: 90.0, ..full }, false));
        // A gap starts the wait again.
        let mut last = Full::default();
        let calm = Pressure { critical: false, stall: 0.0, ..full };
        assert!(!(0..60).any(|s| last.step(s * 1_000, if s % 5 == 4 { calm } else { full }, false)));
    }
}
