//! Memory job guard: before systemd-oomd would kill a whole cgroup (a Terminal tab with its shell), pause the largest
//! job that is not the tab or app itself, then stop it if memory keeps rising (.agent/memory-guard/1-job-guard.md).
//! Pure: the caller scans units, reads pressure, passes the time and carries out the actions.

pub type Ms = u64;

/// oomd kills at more than 90 % RAM and 90 % swap used; the guard acts below that.
pub const PAUSE_LINE: f64 = 0.85;
/// From here (RAM) the caller looks each second, and scans the jobs once swap passes it too, so the pause line is
/// never crossed unseen.
pub const WATCH_LINE: f64 = 0.80;
pub const STOP_LINE: f64 = 0.88;
pub const CRITICAL_PAUSE_MS: Ms = 10_000;
pub const CRITICAL_STOP_MS: Ms = 30_000;
pub const SETTLE_MS: Ms = 5_000;
pub const GRACE_MS: Ms = 120_000;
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
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Pressure {
    /// Used share of RAM and of swap, 0..=1, as oomd counts them; no swap counts as full.
    pub ram_used: f64,
    pub swap_used: f64,
    pub critical: bool,
}

impl Pressure {
    pub fn above(self, line: f64) -> bool {
        self.ram_used >= line && self.swap_used >= line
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
        critical_since: Option<Ms>,
        settle_until: Ms,
    },
    /// `critical_since`: the start of the critical stretch that runs now, no earlier than the pause.
    Paused {
        unit: Unit,
        critical_since: Option<Ms>,
    },
}

#[derive(Debug)]
pub struct Guard {
    mode: Mode,
    /// Units the user resumed and until when the guard leaves them alone below the stop line.
    grace: Vec<(UnitKey, Ms)>,
}

impl Guard {
    /// A guard holds nothing at start: the caller resumes every paused cgroup it finds that the guard does not hold,
    /// so a restart leaves no job frozen.
    pub fn new() -> Self {
        Self { mode: Mode::Watching { critical_since: None, settle_until: 0 }, grace: Vec::new() }
    }

    /// The unit the guard holds paused.
    pub fn paused(&self) -> Option<&Unit> {
        match &self.mode {
            Mode::Watching { .. } => None,
            Mode::Paused { unit, .. } => Some(unit),
        }
    }

    pub fn tick(&mut self, now: Ms, pressure: Pressure, units: &[Unit]) -> Vec<Action> {
        self.grace.retain(|(_, until)| *until > now);
        match self.mode.clone() {
            Mode::Paused { unit, critical_since } => {
                let Some(current) = units.iter().find(|u| u.key == unit.key) else {
                    self.mode = Mode::Watching { critical_since: None, settle_until: now };
                    return Vec::new();
                };
                // The user focused its window: they came to use it.
                if current.kind == Kind::Protected {
                    return self.user_resume(now, &unit.key);
                }
                let critical_since = if pressure.critical { Some(critical_since.unwrap_or(now)) } else { None };
                let critical_long = critical_since.is_some_and(|since| now - since >= CRITICAL_STOP_MS);
                if pressure.above(STOP_LINE) || critical_long {
                    self.mode = Mode::Watching { critical_since: None, settle_until: now + SETTLE_MS };
                    return vec![Action::Stop(unit.key)];
                }
                self.mode = Mode::Paused { unit, critical_since };
                Vec::new()
            }
            Mode::Watching { critical_since, settle_until } => {
                let critical_since = if pressure.critical { Some(critical_since.unwrap_or(now)) } else { None };
                self.mode = Mode::Watching { critical_since, settle_until };
                let critical_long = critical_since.is_some_and(|since| now - since >= CRITICAL_PAUSE_MS);
                let urgent = pressure.above(STOP_LINE);
                if now < settle_until || !(urgent || pressure.above(PAUSE_LINE) || critical_long) {
                    return Vec::new();
                }
                let Some(unit) = self.choose(units, urgent) else { return Vec::new() };
                self.mode = Mode::Paused { unit: unit.clone(), critical_since: pressure.critical.then_some(now) };
                vec![Action::Pause(unit)]
            }
        }
    }

    pub fn user_resume(&mut self, now: Ms, key: &UnitKey) -> Vec<Action> {
        match &self.mode {
            Mode::Paused { unit, .. } if unit.key == *key => {
                self.mode = Mode::Watching { critical_since: None, settle_until: now };
                self.grace.push((key.clone(), now + GRACE_MS));
                vec![Action::Resume(key.clone())]
            }
            Mode::Paused { .. } | Mode::Watching { .. } => Vec::new(),
        }
    }

    pub fn user_stop(&mut self, now: Ms, key: &UnitKey) -> Vec<Action> {
        match &self.mode {
            Mode::Paused { unit, .. } if unit.key == *key => {
                self.mode = Mode::Watching { critical_since: None, settle_until: now + SETTLE_MS };
                vec![Action::Stop(key.clone())]
            }
            Mode::Paused { .. } | Mode::Watching { .. } => Vec::new(),
        }
    }

    /// The largest unit of the first kind that has one big enough; a resumed unit only past the stop line.
    fn choose(&self, units: &[Unit], urgent: bool) -> Option<Unit> {
        let eligible =
            |u: &&Unit| u.bytes >= MIN_UNIT_BYTES && (urgent || !self.grace.iter().any(|(k, _)| *k == u.key));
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
        UnitKey { cgroup: "app.slice/tab.scope".to_owned(), pid, start_ticks: u64::from(pid) * 7 }
    }

    fn random_units(rng: &mut Rng) -> Vec<Unit> {
        let mut units = Vec::new();
        for pid in 1..=6u32 {
            if rng.below(5) == 0 {
                continue;
            }
            let kind = KINDS[usize::try_from(rng.below(4)).unwrap_or_default()];
            let bytes = SIZES[usize::try_from(rng.below(5)).unwrap_or_default()];
            units.push(Unit { key: key(pid), kind, bytes });
        }
        units
    }

    /// The level comes in stretches of about ten ticks, so the 10 s and 30 s critical lines are reached and missed.
    fn random_pressure(rng: &mut Rng, critical: &mut bool) -> Pressure {
        let level = [0.5, 0.84, 0.86, 0.89, 0.95];
        let ram_used = level[usize::try_from(rng.below(5)).unwrap_or_default()];
        let swap_used = level[usize::try_from(rng.below(5)).unwrap_or_default()];
        if rng.below(10) == 0 {
            *critical = !*critical;
        }
        Pressure { ram_used, swap_used, critical: *critical }
    }

    /// The unit the spec picks: largest job (foreign session or subtree) of at least 500 MB; else the largest
    /// foreground unit; else the largest job; each at least 100 MB and, below the stop line, not in grace.
    fn expected_choice<'a>(units: &'a [Unit], grace: &[(UnitKey, Ms)], urgent: bool) -> Option<&'a Unit> {
        let ok = |u: &&Unit| u.bytes >= MIN_UNIT_BYTES && (urgent || !grace.iter().any(|(k, _)| *k == u.key));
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
    }

    impl Model {
        fn release(&mut self, settle_until: Ms) {
            self.paused = None;
            self.settle_until = settle_until;
            self.critical_since = None;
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
            let Some(unit) = self.paused.clone() else {
                self.critical_since = pressure.critical.then(|| self.critical_since.unwrap_or(now));
                let urgent = pressure.above(STOP_LINE);
                let due = urgent
                    || pressure.above(PAUSE_LINE)
                    || self.critical_since.is_some_and(|s| now - s >= CRITICAL_PAUSE_MS);
                let expect =
                    (now >= self.settle_until && due).then(|| expected_choice(units, &grace, urgent)).flatten();
                match (out, expect) {
                    ([Action::Pause(unit)], Some(want)) => {
                        assert_eq!(unit, want, "seed {seed}: wrong unit");
                        assert!(
                            urgent || !grace.iter().any(|(k, _)| *k == unit.key),
                            "seed {seed}: resumed unit paused again below the stop line"
                        );
                        self.paused = Some(unit.clone());
                        self.critical_since = pressure.critical.then_some(now);
                    }
                    ([], None) => {}
                    (out, want) => panic!("seed {seed}: got {out:?}, want pause of {want:?}"),
                }
                return;
            };
            // Critical for 30 s on end, counted from the pause at the earliest.
            self.critical_since = pressure.critical.then(|| self.critical_since.unwrap_or(now));
            let critical_long = self.critical_since.is_some_and(|s| now - s >= CRITICAL_STOP_MS);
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
                Some(_) if pressure.above(STOP_LINE) || critical_long => {
                    assert_eq!(out, [Action::Stop(unit.key.clone())], "seed {seed}");
                    self.stopped.push(unit.key);
                    self.release(now + SETTLE_MS);
                }
                Some(_) => assert!(out.is_empty(), "seed {seed}: {out:?} while one unit is paused"),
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
            let mut critical = false;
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
                    let pressure = random_pressure(&mut rng, &mut critical);
                    let out = guard.tick(now, pressure, &units);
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
        let shell = Unit { key: key(1), kind: Kind::Protected, bytes: 8 << 30 };
        let agent = Unit { key: key(2), kind: Kind::Foreground, bytes: 300 << 20 };
        let build = Unit { key: key(3), kind: Kind::ForeignSession, bytes: 12 << 30 };
        let units = [shell, agent, build.clone()];
        let mut guard = Guard::new();
        let calm = Pressure { ram_used: 0.6, swap_used: 0.3, critical: false };
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, critical: false };
        let full = Pressure { ram_used: 0.89, swap_used: 0.89, critical: false };
        assert!(guard.tick(1_000, calm, &units).is_empty());
        assert_eq!(guard.tick(2_000, tight, &units), vec![Action::Pause(build.clone())]);
        assert!(guard.tick(3_000, tight, &units).is_empty());
        assert_eq!(guard.tick(4_000, full, &units), vec![Action::Stop(build.key)]);
    }

    /// A job left paused for minutes is not stopped by one critical moment: critical must last 30 s.
    #[test]
    fn a_long_paused_job_is_stopped_only_after_30_s_of_critical() {
        let build = Unit { key: key(3), kind: Kind::ForeignSession, bytes: 12 << 30 };
        let units = [build.clone()];
        let mut guard = Guard::new();
        let tight = Pressure { ram_used: 0.86, swap_used: 0.86, critical: false };
        let critical = Pressure { critical: true, ..tight };
        assert_eq!(guard.tick(0, tight, &units), vec![Action::Pause(build.clone())]);
        assert!(guard.tick(600_000, critical, &units).is_empty());
        assert!(guard.tick(601_000, tight, &units).is_empty());
        assert!(guard.tick(602_000, critical, &units).is_empty());
        assert!(guard.tick(631_000, critical, &units).is_empty());
        assert_eq!(guard.tick(632_000, critical, &units), vec![Action::Stop(build.key)]);
    }
}
