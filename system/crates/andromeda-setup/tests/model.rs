//! Apply, undo, restore, keep and recovery against power cuts and a full disk: after `recover` the desktop is all
//! old or all new, hand-written files never change, and a setup that waits always has a way back.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::Fail;
use andromeda_setup::disk::Disk;
use andromeda_setup::state::{self, State};
use anyhow::Result;
use common::desktop::{Desktop, HAND, Snapshot, options, two_setups};
use proptest::prelude::*;
use std::cell::Cell;
use std::io;
use std::path::PathBuf;
use std::rc::Rc;

#[derive(Debug, Clone, Copy, PartialEq)]
enum Step {
    Apply { second: bool, add: bool },
    Keep,
    Undo { keep_changes: bool },
    Restore(u8),
    Recover,
    Fails { shell: bool },
    Timer,
    Reboot,
    Writes { file: u8, value: u8 },
}

const APPLY_A: Step = Step::Apply { second: false, add: false };
const APPLY_B: Step = Step::Apply { second: true, add: false };
const UNDO: Step = Step::Undo { keep_changes: false };

struct Model {
    desktop: Desktop,
    setups: (PathBuf, PathBuf),
    hand: Vec<String>,
}

#[derive(Debug, Clone, Copy)]
enum Fault {
    /// The power goes: this operation and every later one fail.
    Stop(usize),
    /// The disk is full for this one operation.
    Full(usize),
}

/// A disk with `fault`, and the number of operations asked of it.
fn faulty(fault: Option<Fault>) -> (Disk, Rc<Cell<usize>>) {
    let count = Rc::new(Cell::new(0));
    let seen = Rc::clone(&count);
    let disk = Disk::with_hook(move |_, _| {
        let at = seen.get();
        seen.set(at + 1);
        match fault {
            Some(Fault::Stop(k)) if at >= k => Err(io::Error::other("power cut")),
            Some(Fault::Full(k)) if at == k => Err(io::Error::from(io::ErrorKind::StorageFull)),
            _ => Ok(()),
        }
    });
    (disk, count)
}

impl Model {
    fn new() -> Model {
        let desktop = Desktop::used();
        let setups = two_setups(&desktop);
        let hand = HAND.iter().map(|name| desktop.read(name).unwrap()).collect();
        Model { desktop, setups, hand }
    }

    fn run(&self, step: Step, disk: &Disk) -> Result<()> {
        let setups = self.desktop.setups(disk);
        let host = &self.desktop.host;
        match step {
            Step::Apply { second, add } => {
                let path = if second { &self.setups.1 } else { &self.setups.0 };
                setups.apply(path, &options(add)).map(drop)
            }
            Step::Keep => setups.keep().map(drop),
            Step::Undo { keep_changes } => setups.undo(keep_changes, None).map(drop),
            Step::Restore(pick) => {
                let listed = setups.list()?;
                let number = listed.get(usize::from(pick) % listed.len().max(1)).map_or(99, |s| s.number);
                setups.restore(number).map(drop)
            }
            Step::Recover => setups.recover(),
            Step::Fails { shell: _ } => {
                host.clock.set(host.clock.get() + 1);
                setups.session_end("exit-code").map(drop)
            }
            Step::Timer => {
                // The timer is gone once it fired.
                let fired = host.timers.borrow_mut().pop_first();
                let Some(number) = fired else { return Ok(()) };
                host.clock.set(host.clock.get() + 30);
                setups.undo(false, Some(number)).map(drop)
            }
            Step::Reboot => {
                host.boot.set(host.boot.get() + 1);
                host.timers.borrow_mut().clear();
                setups.recover()
            }
            Step::Writes { file, value } => {
                let value = i64::from(value);
                let (name, section, key) = [
                    ("home/.config/andromeda/settings.toml", "appearance", "border_width"),
                    ("home/.local/state/andromeda/shell/overrides.toml", "dock", "icon_size"),
                    ("home/.config/andromeda/terminal.toml", "text", "size"),
                    ("home/.config/andromeda/displays.toml", "output", "scale"),
                ][usize::from(file) % 4];
                let text = self.desktop.read(name).unwrap_or_default();
                let mut document: toml::Table = toml::from_str(&text).unwrap();
                let table = document.entry(section).or_insert_with(|| toml::Table::new().into());
                table.as_table_mut().unwrap().insert(key.to_owned(), value.into());
                self.desktop.write(name, &toml::to_string(&document).unwrap());
                Ok(())
            }
        }
    }

    /// A step that is not interrupted succeeds, or is refused because there is nothing to do it to.
    fn clean(&self, step: Step) {
        if let Err(error) = self.run(step, &Disk::default()) {
            let code = error.downcast_ref::<Fail>().map(|fail| fail.code);
            assert!(matches!(code, Some("not-switched" | "not-found")), "{step:?}: {error:#}");
        }
    }

    fn recover(&self) {
        let disk = Disk::default();
        self.desktop.setups(&disk).recover().expect("recovery");
    }

    /// What holds after every recovery.
    fn check(&self, context: &str) {
        for (name, before) in HAND.iter().zip(&self.hand) {
            assert_eq!(self.desktop.read(name).as_ref(), Some(before), "{context}: {name} changed");
        }
        let current = self.desktop.current();
        let mut waiting = 0;
        for number in self.desktop.numbers() {
            let state = self.desktop.state_of(number);
            let state = state.unwrap_or_else(|| panic!("{context}: folder {number} has no state"));
            assert!(matches!(state.as_str(), "switched" | "kept" | "undone"), "{context}: {number} is {state}");
            if state == "switched" {
                waiting += 1;
                assert_eq!(current, Some(number), "{context}: a setup waits that is not in use");
            }
        }
        assert!(waiting <= 1, "{context}: {waiting} setups wait");
        if let Some(number) = current {
            let state = self.desktop.state_of(number);
            assert!(matches!(state.as_deref(), Some("switched" | "kept")), "{context}: in use is {state:?}");
        }
    }

    /// Setup `number` is out of use and says it is undone, unless its folder is pruned: a newer one that a failed
    /// switch left takes over the numbering.
    fn assert_undone(&self, number: u64, context: &str) {
        assert_ne!(self.desktop.current(), Some(number), "{context}: still in use");
        let state = self.desktop.state_of(number);
        assert!(matches!(state.as_deref(), None | Some("undone")), "{context}: {number} is {state:?}");
    }

    /// Every way out of a waiting setup works.
    fn check_exits(&self, context: &str) {
        let Some(number) = self.desktop.current() else { return };
        if self.desktop.state_of(number).as_deref() != Some("switched") {
            return;
        }
        let dump = self.desktop.dump();
        let disk = Disk::default();
        let setups = self.desktop.setups(&disk);
        let timed = setups.list().unwrap().iter().find(|s| s.number == number).unwrap().timed;
        setups.keep().unwrap_or_else(|e| panic!("{context}: keep: {e:#}"));
        self.desktop.restore_dump(&dump);
        setups.undo(false, None).unwrap_or_else(|e| panic!("{context}: undo: {e:#}"));
        self.assert_undone(number, context);
        self.desktop.restore_dump(&dump);
        if timed {
            self.clean(Step::Reboot);
            self.assert_undone(number, &format!("{context}: after a restart"));
            self.desktop.restore_dump(&dump);
        }
        for _ in 0..2 {
            self.clean(Step::Fails { shell: false });
        }
        self.assert_undone(number, &format!("{context}: after two failures"));
        self.desktop.restore_dump(&dump);
    }

    fn is_waiting(&self) -> bool {
        self.desktop.current().is_some_and(|n| self.desktop.state_of(n).as_deref() == Some("switched"))
    }

    /// The state of each setup folder.
    fn states(&self) -> Vec<(u64, Option<String>)> {
        self.desktop.numbers().into_iter().map(|number| (number, self.desktop.state_of(number))).collect()
    }

    /// The setups of `before` stand as they stood.
    fn unchanged(&self, before: &[(u64, Option<String>)], context: &str) {
        for (number, state) in before {
            assert_eq!(self.desktop.state_of(*number), *state, "{context}: setup {number}");
        }
    }

    /// Runs `step` with `fault`, recovers and asserts that the desktop is `before` or `after`. Returns whether it is
    /// the new one, and the code of the step's error.
    fn interrupted(&self, step: Step, fault: Fault, before: &Snapshot, after: &Snapshot) -> (bool, Option<&str>) {
        let states = self.states();
        let timers = self.desktop.host.timers.borrow().clone();
        let (disk, _) = faulty(Some(fault));
        // The error is the point: what counts is what stays on disk.
        let result = self.run(step, &disk);
        let code = result.as_ref().err().and_then(|e| e.downcast_ref::<Fail>()).map(|fail| fail.code);
        let failed = result.is_err();
        let context = format!("{step:?} {fault:?} ({:?})", result.err().map(|e| format!("{e:#}")));
        let change = matches!(step, Step::Apply { .. } | Step::Restore(_));
        // One failure that is reported leaves everything old, without a recovery.
        if change && failed && matches!(fault, Fault::Full(_)) {
            assert_eq!(self.desktop.snapshot(), *before, "{context}: not old at once");
            assert_eq!(*self.desktop.host.timers.borrow(), timers, "{context}: the timers");
            self.unchanged(&states, &context);
            self.check(&context);
        }
        self.recover();
        let now = self.desktop.snapshot();
        if now != *before {
            assert_eq!(now, *after, "{context}: neither old nor new");
        } else if change {
            self.unchanged(&states, &context);
        }
        self.check(&context);
        (now != *before, code)
    }

    /// Every operation of `step`, stopped before and failed once. Returns how many cases that made.
    fn every_point(&self, prefix: &[Step], step: Step, apply: bool) -> usize {
        for &earlier in prefix {
            self.clean(earlier);
        }
        let start = self.desktop.dump();
        let before = self.desktop.snapshot();
        let (disk, count) = faulty(None);
        self.run(step, &disk).expect("the step");
        let after = self.desktop.snapshot();
        let points = count.get();
        assert!(points > 0);
        let mut unfinished = 0;
        for k in 0..points {
            for fault in [Fault::Stop(k), Fault::Full(k)] {
                self.desktop.restore_dump(&start);
                let (new, code) = self.interrupted(step, fault, &before, &after);
                unfinished += usize::from(code == Some("unfinished"));
                if new && apply && self.is_waiting() {
                    self.clean(UNDO);
                    assert_eq!(self.desktop.snapshot(), before, "{step:?} {fault:?}: undo");
                }
            }
        }
        // A power cut after the switch leaves no way back until the next start.
        assert_eq!(unfinished > 0, apply, "{step:?}: {unfinished} unfinished");
        self.desktop.restore_dump(&start);
        self.clean(step);
        self.check("uninterrupted");
        self.check_exits("uninterrupted");
        points
    }
}

#[test]
fn every_state_and_next_state() {
    let allowed = |from: Option<State>, to: State| {
        matches!(
            (from, to),
            (None, State::Staged)
                | (Some(State::Staged), State::Switched | State::Undoing)
                | (Some(State::Switched), State::Kept | State::Undoing)
                | (Some(State::Undoing), State::Undone)
        )
    };
    let disk = Disk::default();
    for from in [None].into_iter().chain(State::ALL.map(Some)) {
        for to in State::ALL {
            let dir = tempfile::tempdir().unwrap();
            if let Some(from) = from {
                std::fs::write(dir.path().join("state"), from.word()).unwrap();
            }
            let done = state::transition(&disk, dir.path(), to);
            assert_eq!(done.is_ok(), allowed(from, to), "{from:?} to {to:?}");
            let now = state::read(&disk, dir.path()).unwrap();
            assert_eq!(now, if done.is_ok() { Some(to) } else { from });
        }
    }
}

#[test]
fn apply_stopped_or_failing_at_every_operation() {
    let points = Model::new().every_point(&[], APPLY_A, true);
    println!("apply on a fresh desktop: {points} operations");
}

#[test]
fn apply_over_a_waiting_setup_at_every_operation() {
    let points = Model::new().every_point(&[APPLY_A], APPLY_B, true);
    println!("apply over a waiting setup: {points} operations");
}

#[test]
fn undo_at_every_operation() {
    for keep_changes in [false, true] {
        let model = Model::new();
        let writes = [Step::Writes { file: 0, value: 7 }, Step::Writes { file: 2, value: 20 }];
        let prefix = [&[APPLY_A][..], &writes].concat();
        let points = model.every_point(&prefix, Step::Undo { keep_changes }, false);
        println!("undo (keep_changes {keep_changes}): {points} operations");
    }
}

#[test]
fn restore_at_every_operation() {
    let model = Model::new();
    let prefix = [APPLY_A, Step::Keep, APPLY_B, Step::Keep];
    for step in &prefix {
        model.clean(*step);
    }
    // The newest setup is listed first: restoring it goes back to what the first one made.
    let points = model.every_point(&[], Step::Restore(0), true);
    println!("restore: {points} operations");
}

#[test]
fn keep_and_prune_at_every_operation() {
    let model = Model::new();
    for round in 0..11 {
        model.clean(Step::Apply { second: round % 2 == 1, add: false });
        model.clean(Step::Keep);
    }
    model.clean(APPLY_B);
    let folders = model.desktop.numbers();
    let points = model.every_point(&[], Step::Keep, false);
    assert!(model.desktop.numbers().len() < folders.len(), "nothing was pruned");
    println!("keep with a prune: {points} operations");
}

#[test]
fn recovery_itself_can_be_stopped_anywhere() {
    let model = Model::new();
    let start = model.desktop.dump();
    let before = model.desktop.snapshot();
    let (disk, count) = faulty(None);
    model.run(APPLY_A, &disk).unwrap();
    let after = model.desktop.snapshot();
    let mut cases = 0;
    for k in 0..count.get() {
        model.desktop.restore_dump(&start);
        let (disk, _) = faulty(Some(Fault::Stop(k)));
        assert!(model.run(APPLY_A, &disk).is_err() || k + 1 >= count.get());
        let stopped = model.desktop.dump();
        let (disk, recovery) = faulty(None);
        model.desktop.setups(&disk).recover().unwrap();
        for j in 0..recovery.get() {
            model.desktop.restore_dump(&stopped);
            let _ = model.interrupted(Step::Recover, Fault::Stop(j), &before, &after);
            cases += 1;
        }
    }
    assert!(cases > 0);
    println!("recovery stopped: {cases} cases");
}

fn step() -> impl Strategy<Value = Step> {
    prop_oneof![
        4 => (any::<bool>(), any::<bool>()).prop_map(|(second, add)| Step::Apply { second, add }),
        2 => Just(Step::Keep),
        2 => any::<bool>().prop_map(|keep_changes| Step::Undo { keep_changes }),
        2 => any::<u8>().prop_map(Step::Restore),
        1 => Just(Step::Recover),
        2 => any::<bool>().prop_map(|shell| Step::Fails { shell }),
        1 => Just(Step::Timer),
        1 => Just(Step::Reboot),
        3 => (0..4u8, 0..4u8).prop_map(|(file, value)| Step::Writes { file, value }),
    ]
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 96, failure_persistence: None, ..ProptestConfig::default() })]

    #[test]
    fn any_history_of_changes_and_cuts(
        steps in prop::collection::vec((step(), prop::option::of((any::<bool>(), 0..400usize))), 1..14),
    ) {
        let model = Model::new();
        for (step, cut) in steps {
            let cut = cut.map(|(full, k)| if full { Fault::Full(k) } else { Fault::Stop(k) });
            // What a change does first on its own is not part of what its failure leaves.
            if matches!((step, cut), (Step::Apply { .. } | Step::Restore(_), Some(Fault::Full(_)))) {
                model.recover();
            }
            let start = model.desktop.dump();
            let before = model.desktop.snapshot();
            model.clean(step);
            let after = model.desktop.snapshot();
            let context = format!("{step:?}");
            let new = if let Some(fault) = cut.filter(|_| !matches!(step, Step::Writes { .. })) {
                model.desktop.restore_dump(&start);
                model.interrupted(step, fault, &before, &after).0
            } else {
                model.recover();
                model.check(&context);
                before != model.desktop.snapshot()
            };
            if new && matches!(step, Step::Apply { .. } | Step::Restore(_)) && model.is_waiting() {
                let now = model.desktop.dump();
                model.clean(UNDO);
                prop_assert_eq!(model.desktop.snapshot(), before, "undo right after {}", context);
                model.desktop.restore_dump(&now);
            }
        }
        model.check_exits("at the end");
    }
}
