//! Apply, undo, restore, keep and recovery against power cuts and a full disk: after `recover` the desktop is all
//! old or all new, hand-written files never change, and a setup that waits always has a way back.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::disk::Disk;
use andromeda_setup::file;
use andromeda_setup::folder::Wrote;
use andromeda_setup::state::{self, State};
use andromeda_setup::steps::{Event, Id};
use andromeda_setup::switch::{Apply, Parts, Setups};
use andromeda_setup::{Fail, Part};
use anyhow::Result;
use common::desktop::{Desktop, HAND, Snapshot, export, options, own_setup, two_setups, with_own_files};
use proptest::prelude::*;
use serde_json::Value as Json;
use std::cell::Cell;
use std::collections::BTreeSet;
use std::io;
use std::path::{Path, PathBuf};
use std::rc::Rc;

#[derive(Debug, Clone, Copy, PartialEq)]
enum Step {
    Apply {
        second: bool,
        add: bool,
    },
    Keep,
    Undo {
        keep_changes: bool,
    },
    Restore(u8),
    Recover,
    Fails {
        shell: bool,
    },
    Timer,
    Reboot,
    Writes {
        file: u8,
        value: u8,
    },
    /// An import that takes your own files.
    Own,
    /// You edit one of your own files.
    Note(u8),
    FolderSet,
    FolderWrite {
        force: bool,
    },
    /// Something else changes the kept folder.
    Outside(u8),
    /// Another computer writes its setup into the kept folder: one of the two, or one with every part.
    Theirs(u8),
    /// An import of the kept folder.
    ApplyFolder,
    /// An import of the apps, language and time zone of one of two setups.
    Apps {
        second: bool,
    },
    /// The first step that is not over, of the newest kept setup that has one, runs.
    Work {
        fails: bool,
    },
}

impl Step {
    fn imports(self) -> bool {
        matches!(self, Step::Apply { .. } | Step::Own | Step::Restore(_) | Step::ApplyFolder | Step::Apps { .. })
    }
}

/// The folder kept up to date.
const KEPT: &str = "home/Setup";
const WRITE: Step = Step::FolderWrite { force: false };
const FORCE: Step = Step::FolderWrite { force: true };

/// What of a snapshot lies in the kept folder, and what does not.
fn folder(snapshot: &Snapshot) -> Snapshot {
    snapshot.iter().filter(|(name, _)| name.starts_with("Setup/")).map(|(a, b)| (a.clone(), b.clone())).collect()
}

fn rest(snapshot: &Snapshot) -> Snapshot {
    snapshot.iter().filter(|(name, _)| !name.starts_with("Setup/")).map(|(a, b)| (a.clone(), b.clone())).collect()
}

const APPLY_A: Step = Step::Apply { second: false, add: false };
const APPLY_B: Step = Step::Apply { second: true, add: false };
const UNDO: Step = Step::Undo { keep_changes: false };
const APPS_A: Step = Step::Apps { second: false };
const APPS_B: Step = Step::Apps { second: true };
const WORK: Step = Step::Work { fails: false };

/// Whether a stored step would still run.
fn open(step: &Json) -> bool {
    step["state"] == "waiting" || step["state"].get("failed").is_some()
}

/// A setup that asks for a language, maybe a time zone, and one app.
fn apps_setup(desktop: &Desktop, name: &str, system: &str, app: &str) -> PathBuf {
    let mut inputs = common::chosen(&[]);
    inputs.system = common::table(system);
    inputs.apps.repo.insert(app.to_owned());
    export(desktop, name, &inputs, &[Part::Apps, Part::System], "apps")
}

struct Model {
    desktop: Desktop,
    setups: (PathBuf, PathBuf),
    apps: (PathBuf, PathBuf),
    /// Set once an import of apps has run.
    stepped: Cell<bool>,
    own: PathBuf,
    hand: Vec<String>,
    /// A folder another computer exported, with every part.
    rich: (Desktop, PathBuf),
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
        let own = own_setup(&desktop);
        let hand = HAND.iter().map(|name| desktop.read(name).unwrap()).collect();
        desktop.setups(&Disk::default()).own_add(&desktop.path("home"), "notes.txt").unwrap();
        let other = Desktop::rich();
        let folder = other.path("out");
        other.setups(&Disk::default()).folder_set(&folder, Part::ALL.into()).unwrap();
        desktop.system("en_US.UTF-8", "Asia/Kolkata");
        desktop.install("base", false);
        let both = "language = 'de_DE.UTF-8'\ntimezone = 'Europe/Berlin'";
        let apps = (
            apps_setup(&desktop, "apps-a", both, "gimp"),
            apps_setup(&desktop, "apps-b", "language = 'de_DE.UTF-8'", "zed"),
        );
        Model { desktop, setups, apps, stepped: Cell::new(false), own, hand, rich: (other, folder) }
    }

    /// Runs one step of the newest kept setup that has one to run, and ends it.
    fn work(&self, setups: &Setups<'_>, fails: bool) -> Result<()> {
        let listed = setups.list()?;
        let Some(setup) = listed.iter().find(|s| s.state == State::Kept && s.pending) else { return Ok(()) };
        let list = serde_json::to_value(setups.steps(Some(setup.number))?)?;
        let open = |step: &&Json| matches!(step["state"].as_str(), Some("waiting" | "running" | "failed"));
        let step = list["steps"].as_array().unwrap().iter().find(open).unwrap();
        let id = Id::from_name(step["id"].as_str().unwrap()).unwrap();
        if step["state"] != "running" {
            setups.step(setup.number, id, Event::Run)?;
        }
        let end = if fails { Event::Fail("no network".to_owned()) } else { Event::Done };
        setups.step(setup.number, id, end)?;
        if let Some(language) = step["new"].as_str().filter(|_| !fails && id == Id::Language) {
            self.desktop.write("root/etc/locale.conf", &format!("LANG={language}\n"));
        }
        Ok(())
    }

    /// The list of setup `number` as it is stored.
    fn stored_steps(&self, number: u64) -> Vec<Json> {
        let file = format!("home/.local/state/andromeda/setups/{number}/steps.json");
        self.desktop.read(&file).map_or_else(Vec::new, |text| serde_json::from_str(&text).unwrap())
    }

    /// After a restore that changed nothing: no setup from `number` on still has a step that would run.
    fn check_skipped(&self, number: u64) {
        for newer in self.desktop.numbers().into_iter().filter(|&newer| newer >= number) {
            if matches!(self.desktop.state_of(newer).as_deref(), Some("kept" | "switched")) {
                let steps = self.stored_steps(newer);
                assert!(!steps.iter().any(open), "restore {number} left setup {newer} {steps:?}");
            }
        }
    }

    /// What holds of the steps after every recovery: a kept or waiting import of apps lists its packages, nothing
    /// runs before keep, and a kept setup has ended the older steps it makes stale.
    fn check_steps(&self, context: &str) {
        let mut kept: Vec<(u64, Vec<Json>)> = Vec::new();
        for number in self.desktop.numbers() {
            let state = self.desktop.state_of(number).unwrap();
            let steps = self.stored_steps(number);
            if state != "kept" {
                let started = steps.iter().any(|step| step["state"] != "waiting" && step["state"] != "skipped");
                assert!(!started, "{context}: setup {number} is {state} and ran {steps:?}");
            }
            if state == "undone" {
                continue;
            }
            let record = self.desktop.read(&format!("home/.local/state/andromeda/setups/{number}/setup.json"));
            let record: Json = serde_json::from_str(&record.unwrap()).unwrap();
            let apps = record["parts"].as_array().unwrap().contains(&"apps".into());
            if apps && record["from"].get("import").is_some() {
                let listed = steps.iter().any(|step| step["step"].get("packages").is_some());
                assert!(listed, "{context}: setup {number} lost its steps: {steps:?}");
            }
            if state != "kept" {
                continue;
            }
            let restored = record["from"]["restore"]["number"].as_u64();
            let kinds = |step: &Json| ["language", "timezone"].into_iter().find(|&id| step["step"].get(id).is_some());
            let own: Vec<&str> = steps.iter().filter_map(kinds).collect();
            for (older, theirs) in &kept {
                let superseded = |step: &&Json| match restored {
                    Some(from) => *older >= from && open(step),
                    None => kinds(step).is_some_and(|id| own.contains(&id)) && open(step),
                };
                let left: Vec<&Json> = theirs.iter().filter(superseded).collect();
                assert!(left.is_empty(), "{context}: setup {older} still has {left:?} under {number}");
            }
            kept.push((number, steps));
        }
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
                let report = setups.restore(number)?;
                if report.number.is_none() {
                    self.check_skipped(number);
                }
                Ok(())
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
            Step::Own => setups.apply(&self.own, &with_own_files()).map(drop),
            Step::Note(value) => {
                self.desktop.write("home/notes.txt", &format!("note {value}\n"));
                Ok(())
            }
            Step::FolderSet => {
                let parts = Part::DEFAULT.into_iter().chain([Part::Files]).collect();
                setups.folder_set(&self.desktop.path(KEPT), parts).map(drop)
            }
            Step::FolderWrite { force } => setups.folder_write(force).map(drop),
            Step::ApplyFolder => setups.apply(&self.desktop.path(KEPT), &options(false)).map(drop),
            Step::Apps { second } => {
                self.stepped.set(true);
                let path = if second { &self.apps.1 } else { &self.apps.0 };
                let parts = Parts::Named([Part::Apps, Part::System].into());
                setups.apply(path, &Apply { parts, ..Apply::default() }).map(drop)
            }
            Step::Work { fails } => self.work(&setups, fails),
            Step::Theirs(which) => {
                let source = [&self.setups.0, &self.setups.1, &self.rich.1][usize::from(which) % 3];
                let setup = file::read_whole(file::open(source)?, &self.desktop.scopes)?;
                file::write_folder(&setup, &self.desktop.path(KEPT), true)?;
                Ok(())
            }
            Step::Outside(what) => {
                let kept = self.desktop.path(KEPT);
                if kept.join("setup.toml").exists() {
                    match what % 2 {
                        0 => {
                            let text = std::fs::read_to_string(kept.join("setup.toml"))?;
                            std::fs::write(kept.join("setup.toml"), format!("{text}# theirs\n"))?;
                        }
                        _ => drop(std::fs::remove_file(kept.join("setup.lock"))),
                    }
                }
                Ok(())
            }
        }
    }

    /// A step that is not interrupted succeeds, or is refused because there is nothing to do it to.
    fn clean(&self, step: Step) {
        if let Err(error) = self.run(step, &Disk::default()) {
            let code = error.downcast_ref::<Fail>().map(|fail| fail.code);
            // A kept folder that something else broke is not imported.
            let broken = step == Step::ApplyFolder && matches!(code, Some("no-lock" | "unfinished" | "not-a-setup"));
            // Another computer does not replace a file no export of this folder wrote.
            let kept_off = matches!(step, Step::Theirs(_)) && code == Some("folder-conflict");
            let nothing = matches!(code, Some("not-switched" | "not-found" | "waiting"));
            assert!(nothing || broken || kept_off, "{step:?}: {error:#}");
        }
    }

    /// The names of the kept folder that something else changed.
    fn outside(&self) -> Vec<String> {
        self.desktop.setups(&Disk::default()).folder_status().expect("status").outside
    }

    /// A write of the kept folder stopped or failing: nothing but the folder is touched, the folder is old, new or
    /// says it did not finish, our own half is not taken for a change from outside, and the next run finishes it.
    fn folder_interrupted(&self, step: Step, fault: Fault, before: &Snapshot, after: &Snapshot) {
        let (disk, _) = faulty(Some(fault));
        let result = self.run(step, &disk);
        let context = format!("{step:?} {fault:?} ({:?})", result.err().map(|e| format!("{e:#}")));
        self.recover();
        let now = self.desktop.snapshot();
        assert_eq!(rest(&now), rest(before), "{context}: more than the folder changed");
        if folder(&now) != folder(before) && folder(&now) != folder(after) {
            let error = common::read(&self.desktop.path(KEPT)).expect_err(&format!("{context}: half is readable"));
            let code = error.downcast_ref::<Fail>().map(|fail| fail.code);
            assert_eq!(code, Some("unfinished"), "{context}: {error:#}");
            assert_eq!(self.outside(), Vec::<String>::new(), "{context}: our own half counts as outside");
        }
        self.clean(step);
        // A first export that was stopped looks like a folder that holds a setup: the user picks this desktop.
        if step == Step::FolderSet && folder(&self.desktop.snapshot()) != folder(after) {
            self.clean(FORCE);
        }
        assert_eq!(folder(&self.desktop.snapshot()), folder(after), "{context}: the next run");
        self.check(&context);
    }

    /// Every operation of a folder step, stopped before and failed once. Returns how many operations it has.
    fn every_folder_point(&self, prefix: &[Step], step: Step) -> usize {
        for &earlier in prefix {
            self.clean(earlier);
        }
        let start = self.desktop.dump();
        let before = self.desktop.snapshot();
        let (disk, count) = faulty(None);
        self.run(step, &disk).expect("the step");
        let after = self.desktop.snapshot();
        for k in 0..count.get() {
            for fault in [Fault::Stop(k), Fault::Full(k)] {
                self.desktop.restore_dump(&start);
                self.folder_interrupted(step, fault, &before, &after);
            }
        }
        self.desktop.restore_dump(&start);
        self.clean(step);
        count.get()
    }

    fn recover(&self) {
        let disk = Disk::default();
        self.desktop.setups(&disk).recover().expect("recovery");
    }

    /// Every operation of a step on the imported folder, stopped before and failed once: the folder is ours exactly
    /// when the import of it is kept and nothing changed it since, and is written over only then.
    fn every_import_point(&self, step: Step, changed_since: bool) {
        let start = self.desktop.dump();
        let (disk, count) = faulty(None);
        self.run(step, &disk).expect("the step");
        for k in 0..count.get() {
            for fault in [Fault::Stop(k), Fault::Full(k)] {
                self.desktop.restore_dump(&start);
                let (disk, _) = faulty(Some(fault));
                drop(self.run(step, &disk));
                self.recover();
                let context = format!("{step:?} {fault:?}");
                self.check(&context);
                let ours = self.desktop.state_of(1).as_deref() == Some("kept") && !changed_since;
                assert_eq!(self.outside().is_empty(), ours, "{context}: {:?}", self.outside());
                let theirs = folder(&self.desktop.snapshot());
                self.clean(WRITE);
                if !ours {
                    assert_eq!(folder(&self.desktop.snapshot()), theirs, "{context}: written over");
                }
            }
        }
        self.desktop.restore_dump(&start);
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
        // A history without an import of apps has no steps, and the check of each point stays cheap.
        if self.stepped.get() {
            self.check_steps(context);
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
        if matches!(step, Step::FolderSet | Step::FolderWrite { .. }) {
            self.folder_interrupted(step, fault, before, after);
            return (false, None);
        }
        let states = self.states();
        let timers = self.desktop.host.timers.borrow().clone();
        let (disk, _) = faulty(Some(fault));
        // The error is the point: what counts is what stays on disk.
        let result = self.run(step, &disk);
        let code = result.as_ref().err().and_then(|e| e.downcast_ref::<Fail>()).map(|fail| fail.code);
        let failed = result.is_err();
        let context = format!("{step:?} {fault:?} ({:?})", result.err().map(|e| format!("{e:#}")));
        let change = step.imports();
        // One failure that is reported leaves everything old, without a recovery.
        if change && failed && matches!(fault, Fault::Full(_)) {
            assert_eq!(self.desktop.snapshot(), *before, "{context}: not old at once");
            // A stopped run may have left the timer of a folder that is gone; the next change takes its number.
            let now = self.desktop.host.timers.borrow().clone();
            assert!(now.is_subset(&timers), "{context}: a timer stayed {now:?}");
            for (number, _) in states.iter().filter(|(number, _)| timers.contains(number)) {
                assert!(now.contains(number), "{context}: the timer of setup {number} is gone");
            }
            self.unchanged(&states, &context);
            self.check(&context);
        }
        self.recover();
        let now = self.desktop.snapshot();
        if now != *before {
            assert_eq!(now, *after, "{context}: neither old nor new");
        } else if change {
            // A restore with nothing to do, as of steps that never ran, still prunes as every restore does.
            let pruned = |number: u64, state: Option<&str>| {
                !failed
                    && matches!(step, Step::Restore(_))
                    && state == Some("undone")
                    && self.desktop.state_of(number).is_none()
            };
            let states: Vec<_> = states.into_iter().filter(|(n, state)| !pruned(*n, state.as_deref())).collect();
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
fn steps_come_and_go_with_their_setup_at_every_operation() {
    let points = Model::new().every_point(&[], APPS_A, true);
    println!("an import with only steps: {points} operations");
    // An import over an import: keeping it ends the older language step, whatever stops the keep.
    let model = Model::new();
    for step in [APPS_A, Step::Keep, APPS_B] {
        model.clean(step);
    }
    model.every_point(&[], Step::Keep, false);
    assert_eq!(model.stored_steps(1)[0]["state"], "skipped");
    assert_eq!(model.stored_steps(1)[1]["state"], "waiting", "the time zone is not of the second setup");
    Model::new().every_point(&[APPS_A], UNDO, false);
}

#[test]
fn a_restore_with_nothing_to_set_back_at_every_operation() {
    let model = Model::new();
    for step in [APPS_A, Step::Keep] {
        model.clean(step);
    }
    model.every_point(&[], Step::Restore(0), false);
    assert!(model.stored_steps(1).iter().all(|step| step["state"] == "skipped"));
}

#[test]
fn a_restore_of_a_step_that_ran_at_every_operation() {
    let model = Model::new();
    for step in [APPS_A, Step::Keep, WORK] {
        model.clean(step);
    }
    model.every_point(&[], Step::Restore(0), true);
    let back = model.stored_steps(2);
    let wanted = serde_json::json!({ "language": { "old": "de_DE.UTF-8", "new": "en_US.UTF-8" } });
    assert_eq!((back.len(), &back[0]["step"]), (1, &wanted));
    model.every_point(&[], Step::Keep, false);
    assert_eq!(model.stored_steps(1)[1]["state"], "skipped");
}

#[test]
fn an_import_with_own_files_at_every_operation() {
    let points = Model::new().every_point(&[], Step::Own, true);
    println!("apply with own files: {points} operations");
    for keep_changes in [false, true] {
        Model::new().every_point(&[Step::Own], Step::Undo { keep_changes }, false);
    }
    let model = Model::new();
    for step in [Step::Own, Step::Keep, APPLY_B, Step::Keep] {
        model.clean(step);
    }
    // The second newest setup is the desktop before your files came.
    model.every_point(&[], Step::Restore(1), true);
    assert!(!model.desktop.path("home/tools").exists(), "the restore left the new folder");
}

#[test]
fn an_undo_gives_back_every_byte_the_execute_bit_and_no_new_files() {
    let model = Model::new();
    let before = model.desktop.snapshot();
    model.clean(Step::Own);
    let applied = model.desktop.snapshot();
    assert_eq!(applied["notes.txt"], "theirs\n");
    assert_eq!(applied["tools/bin/run.sh"], "#!/bin/sh\necho hi\n (runs)");
    assert_eq!(applied["tools/init.lua"], "x = 1\n");
    assert_eq!(applied["tools/.hidden"], "h\n");
    model.clean(UNDO);
    assert_eq!(model.desktop.snapshot(), before);
    assert!(!model.desktop.path("home/tools").exists(), "the new folder stayed");

    // A folder that came with the setup stays when it holds anything else.
    model.clean(Step::Own);
    model.desktop.write("home/tools/bin/mine", "keep me\n");
    model.clean(UNDO);
    assert_eq!(model.desktop.read("home/tools/bin/mine").as_deref(), Some("keep me\n"));
    assert!(!model.desktop.path("home/tools/init.lua").exists());
    assert!(!model.desktop.path("home/tools/bin/run.sh").exists());
}

#[test]
fn folder_set_and_write_at_every_operation() {
    let model = Model::new();
    let set = model.every_folder_point(&[], Step::FolderSet);
    let changes = [Step::Writes { file: 0, value: 7 }, Step::Writes { file: 2, value: 20 }, Step::Note(1)];
    let write = model.every_folder_point(&changes, WRITE);
    println!("folder set: {set} operations, folder write: {write}");
}

#[test]
fn a_change_from_outside_is_never_written_over() {
    let model = Model::new();
    for step in [Step::FolderSet, Step::Outside(0), Step::Writes { file: 0, value: 7 }] {
        model.clean(step);
    }
    let before = model.desktop.snapshot();
    let start = model.desktop.dump();
    model.clean(WRITE);
    assert_eq!(model.desktop.snapshot(), before, "wrote over a change from outside");
    let (disk, count) = faulty(None);
    model.run(WRITE, &disk).unwrap();
    for k in 0..count.get() {
        for fault in [Fault::Stop(k), Fault::Full(k)] {
            model.desktop.restore_dump(&start);
            let (disk, _) = faulty(Some(fault));
            drop(model.run(WRITE, &disk));
            assert_eq!(model.desktop.snapshot(), before, "{fault:?}");
        }
    }
    assert_eq!(model.outside(), ["setup.toml"]);
    // Mine wins, also when the write is stopped half way.
    model.every_folder_point(&[], FORCE);
    assert_eq!(model.outside(), Vec::<String>::new());
    assert_ne!(model.desktop.snapshot(), before);
}

/// A computer whose kept folder another one wrote; with `imported` the import of it waits, and with `changed`
/// something else changed the folder again while it does.
fn imported_folder(imported: bool, changed: bool) -> Model {
    let model = Model::new();
    model.clean(Step::FolderSet);
    model.clean(Step::Theirs(0));
    assert!(!model.outside().is_empty());
    if imported {
        model.clean(Step::ApplyFolder);
        assert!(model.is_waiting());
    }
    if changed {
        model.clean(Step::Theirs(1));
    }
    model
}

#[test]
fn an_import_of_the_kept_folder_is_taken_by_keep_and_never_by_undo() {
    let mut cases = vec![(false, false, Step::ApplyFolder)];
    cases.extend([Step::Keep, UNDO, Step::Timer, APPLY_B].map(|step| (true, false, step)));
    cases.extend([Step::Keep, UNDO, APPLY_B].map(|step| (true, true, step)));
    // A computer and a thread for each: one after the other they take longer than every other test together.
    std::thread::scope(|scope| {
        for (imported, changed, step) in cases {
            scope.spawn(move || imported_folder(imported, changed).every_import_point(step, changed));
        }
    });
}

/// The apps of the two computers that keep one folder: three packages and a Flatpak app.
const APPS: [&str; 4] = ["gimp", "ripgrep", "zed", "org.gnome.Maps"];
const MAPS: &str = APPS[3];

#[derive(Debug, Clone, Copy)]
enum Shared {
    Write,
    Import {
        apps: bool,
    },
    Keep,
    Skip,
    Run,
    Install(u8),
    Remove(u8),
    /// What can be read from now on: the packages, and the Flatpak apps.
    Reads {
        packages: bool,
        flatpak: bool,
    },
}

/// One of the two computers.
struct Computer {
    desktop: Desktop,
    installed: BTreeSet<&'static str>,
    /// Every app that was ever installed here.
    had: BTreeSet<&'static str>,
    packages: bool,
    flatpak: bool,
}

impl Computer {
    fn new() -> Computer {
        let desktop = Desktop::empty();
        desktop.system("en_US.UTF-8", "Asia/Kolkata");
        desktop.install("base", false);
        let (installed, had) = (BTreeSet::new(), BTreeSet::new());
        let computer = Computer { desktop, installed, had, packages: true, flatpak: true };
        computer.tell();
        computer
    }

    /// Puts what can be read into the fake `pacman` and `flatpak`.
    fn tell(&self) {
        let host = &self.desktop.host;
        let every = ["base"].into_iter().chain(APPS).map(str::to_owned).collect();
        host.sync.replace(self.packages.then_some(every));
        let listed = self.installed.contains(MAPS).then(|| format!("{MAPS}\tflathub\n"));
        *host.flatpaks.borrow_mut() = if self.flatpak { Ok(Some(listed.unwrap_or_default())) } else { Err(()) };
    }

    fn install(&mut self, name: &'static str) {
        if self.installed.insert(name) {
            if name != MAPS {
                self.desktop.install(name, name != "ripgrep");
            }
            self.had.insert(name);
            self.tell();
        }
    }

    fn remove(&mut self, name: &'static str) {
        if self.installed.remove(name) {
            if name != MAPS {
                self.desktop.remove(name);
            }
            self.tell();
        }
    }
}

/// The apps in any list of the folder.
fn listed(folder: &Path) -> BTreeSet<String> {
    let text = std::fs::read_to_string(folder.join("setup.toml")).unwrap();
    let table: toml::Table = toml::from_str(&text).unwrap();
    let lists = table.get("apps").and_then(toml::Value::as_table);
    let names = lists.into_iter().flat_map(|lists| lists.iter().map(|(_, names)| names));
    names.flat_map(|names| names.as_array().unwrap()).map(|name| name.as_str().unwrap().to_owned()).collect()
}

/// Writes the folder. No app leaves it that the writing computer did not remove.
fn write_from(computer: &Computer, folder: &Path) -> Wrote {
    let before = listed(folder);
    let wrote = computer.desktop.setups(&Disk::default()).folder_write(false).unwrap();
    let after = listed(folder);
    for name in before.difference(&after) {
        let removed = computer.had.contains(name.as_str()) && !computer.installed.contains(name.as_str());
        let seen = if name == MAPS { computer.flatpak } else { computer.packages };
        assert!(removed && seen, "{name} left the folder and was not removed here: {before:?} to {after:?}");
    }
    wrote
}

/// Imports the folder, which never changes it.
fn import(computer: &Computer, folder: &Path, apps: bool) {
    let before = listed(folder);
    let parts = Part::DEFAULT.into_iter().chain(apps.then_some(Part::Apps)).collect();
    let options = Apply { parts: Parts::Named(parts), ..Apply::default() };
    let result = computer.desktop.setups(&Disk::default()).apply(folder, &options);
    // Picked apps cannot be compared with a list that cannot be read, so then the import fails.
    assert!(result.is_ok() || (apps && !(computer.packages && computer.flatpak)), "{result:?}");
    assert_eq!(listed(folder), before);
}

fn keep(computer: &Computer) {
    if let Err(error) = computer.desktop.setups(&Disk::default()).keep() {
        assert_eq!(error.downcast_ref::<Fail>().map(|fail| fail.code), Some("not-switched"), "{error:#}");
    }
}

/// Skips or runs the first step that is not over of the newest setup that has one.
fn next_step(computer: &mut Computer, run: bool) {
    let disk = Disk::default();
    let setups = computer.desktop.setups(&disk);
    let list = setups.list().unwrap();
    let Some(setup) = list.iter().find(|setup| setup.state == State::Kept && setup.pending) else { return };
    let number = setup.number;
    let steps = serde_json::to_value(setups.steps(Some(number)).unwrap()).unwrap();
    let still = |step: &&Json| matches!(step["state"].as_str(), Some("waiting" | "running" | "failed"));
    let step = steps["steps"].as_array().unwrap().iter().find(still).unwrap();
    let id = Id::from_name(step["id"].as_str().unwrap()).unwrap();
    if !run {
        setups.step(number, id, Event::Skip).unwrap();
        return;
    }
    let names = step["names"].as_array().into_iter().flatten().filter_map(Json::as_str);
    let names: Vec<&str> = APPS.into_iter().filter(|app| names.clone().any(|name| name == *app)).collect();
    setups.step(number, id, Event::Run).unwrap();
    setups.step(number, id, Event::Done).unwrap();
    for name in names {
        computer.install(name);
    }
}

/// Two computers and one folder: every write is checked, and once both have taken what the other wrote, neither has
/// anything left to write.
fn two_computers_and_one_folder(history: &[(bool, Shared)]) {
    let shared = tempfile::tempdir().unwrap();
    let folder = shared.path().join("Setup");
    let mut computers = [Computer::new(), Computer::new()];
    for (computer, name) in [(0, "gimp"), (0, MAPS), (1, "zed")] {
        computers[computer].install(name);
    }
    for computer in &computers {
        computer.desktop.setups(&Disk::default()).folder_set(&folder, Part::EXPORT.into()).unwrap();
    }
    for &(second, event) in history {
        let computer = &mut computers[usize::from(second)];
        match event {
            Shared::Write => drop(write_from(computer, &folder)),
            Shared::Import { apps } => import(computer, &folder, apps),
            Shared::Keep => keep(computer),
            Shared::Skip => next_step(computer, false),
            Shared::Run => next_step(computer, true),
            Shared::Install(app) => computer.install(APPS[usize::from(app)]),
            Shared::Remove(app) => computer.remove(APPS[usize::from(app)]),
            Shared::Reads { packages, flatpak } => {
                (computer.packages, computer.flatpak) = (packages, flatpak);
                computer.tell();
            }
        }
    }
    for computer in &mut computers {
        (computer.packages, computer.flatpak) = (true, true);
        computer.tell();
        keep(computer);
    }
    for _ in 0..4 {
        let wrote = computers.each_ref().map(|computer| {
            let wrote = write_from(computer, &folder);
            if wrote != Wrote::Outside {
                return wrote;
            }
            import(computer, &folder, false);
            keep(computer);
            write_from(computer, &folder)
        });
        if wrote == [Wrote::Same, Wrote::Same] {
            return;
        }
    }
    panic!("the two computers never stop writing");
}

fn shared() -> impl Strategy<Value = Shared> {
    prop_oneof![
        5 => Just(Shared::Write),
        3 => any::<bool>().prop_map(|apps| Shared::Import { apps }),
        2 => Just(Shared::Keep),
        1 => Just(Shared::Skip),
        1 => Just(Shared::Run),
        2 => (0..4u8).prop_map(Shared::Install),
        3 => (0..4u8).prop_map(Shared::Remove),
        1 => (any::<bool>(), any::<bool>()).prop_map(|(packages, flatpak)| Shared::Reads { packages, flatpak }),
    ]
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 96, failure_persistence: None,..ProptestConfig::default() })]

    #[test]
    fn two_computers_on_one_folder_never_lose_an_app_and_come_to_rest(
        history in prop::collection::vec((any::<bool>(), shared()), 1..20),
    ) {
        two_computers_and_one_folder(&history);
    }
}

#[test]
fn another_computers_parts_survive_a_stopped_write() {
    let model = Model::new();
    let kept = model.desktop.path(KEPT);
    model.desktop.setups(&Disk::default()).folder_set(&kept, Part::DEFAULT.into()).unwrap();
    model.clean(Step::Theirs(2));
    model.every_folder_point(&[], FORCE);
    let setup = common::read(&kept).unwrap();
    assert_eq!(setup.head.parts, Part::ALL.into());
    assert!(setup.files.get("files/home/tools/run.sh").is_some_and(|file| file.exec), "{:?}", setup.head);
    let text = std::fs::read_to_string(kept.join("setup.toml")).unwrap();
    assert!(text.contains("spawn foot"), "{text}");
}

#[test]
fn a_change_from_outside_made_while_the_export_runs_is_not_written_over() {
    let model = Model::new();
    model.clean(Step::FolderSet);
    model.clean(Step::Writes { file: 0, value: 7 });
    let theirs = model.desktop.read("home/Setup/setup.toml").unwrap() + "# theirs\n";
    let path = model.desktop.path("home/Setup/setup.toml");
    model.desktop.host.writes_mid_export.borrow_mut().push((path, theirs.clone()));
    model.clean(WRITE);
    assert!(model.desktop.host.writes_mid_export.borrow().is_empty(), "nothing was written during the export");
    assert_eq!(model.desktop.read("home/Setup/setup.toml").unwrap(), theirs);
    assert_eq!(model.outside(), ["setup.toml"]);
}

#[test]
fn the_folder_waits_for_keep_or_undo_and_is_left_alone_when_nothing_changed() {
    let model = Model::new();
    model.clean(Step::FolderSet);
    let written = model.desktop.snapshot();
    let touched = || std::fs::metadata(model.desktop.path("home/Setup/setup.toml")).unwrap().modified().unwrap();
    let at = touched();
    model.desktop.host.clock.set(model.desktop.host.clock.get() + 3600);
    model.clean(WRITE);
    assert_eq!(model.desktop.snapshot(), written, "nothing changed");
    assert_eq!(touched(), at, "an equal file was written again");

    for (apply, end) in [(APPLY_A, Step::Keep), (APPLY_B, UNDO)] {
        model.clean(apply);
        assert!(model.is_waiting());
        let waiting = folder(&model.desktop.snapshot());
        model.clean(FORCE);
        assert_eq!(folder(&model.desktop.snapshot()), waiting, "written while a setup waits");
        // What the shell watches holds the waiting setup's state, which changes now.
        let watched = model.desktop.setups(&Disk::default()).folder_status().unwrap().watch.files;
        let number = model.desktop.current().unwrap();
        assert!(watched.contains(&model.desktop.path(&format!("home/.local/state/andromeda/setups/{number}/state"))));
        model.clean(end);
        model.clean(WRITE);
    }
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
        2 => Just(Step::Own),
        1 => (0..3u8).prop_map(Step::Note),
        1 => Just(Step::FolderSet),
        3 => any::<bool>().prop_map(|force| Step::FolderWrite { force }),
        1 => (0..2u8).prop_map(Step::Outside),
        1 => (0..3u8).prop_map(Step::Theirs),
        1 => Just(Step::ApplyFolder),
        2 => any::<bool>().prop_map(|second| Step::Apps { second }),
        2 => any::<bool>().prop_map(|fails| Step::Work { fails }),
    ]
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 96, failure_persistence: None,..ProptestConfig::default() })]

    #[test]
    fn any_history_of_changes_and_cuts(
        steps in prop::collection::vec((step(), prop::option::of((any::<bool>(), 0..400usize))), 1..14),
    ) {
        let model = Model::new();
        for (step, cut) in steps {
            let cut = cut.map(|(full, k)| if full { Fault::Full(k) } else { Fault::Stop(k) });
            // What a change does first on its own is not part of what its failure leaves.
            if step.imports() && matches!(cut, Some(Fault::Full(_))) {
                model.recover();
            }
            let start = model.desktop.dump();
            let before = model.desktop.snapshot();
            model.clean(step);
            let after = model.desktop.snapshot();
            let context = format!("{step:?}");
            // Steps that are not ours cannot be stopped.
            let theirs = matches!(step, Step::Writes { .. } | Step::Note(_) | Step::Outside(_) | Step::Theirs(_));
            let new = if let Some(fault) = cut.filter(|_| !theirs) {
                model.desktop.restore_dump(&start);
                model.interrupted(step, fault, &before, &after).0
            } else {
                model.recover();
                model.check(&context);
                before != model.desktop.snapshot()
            };
            if new && step.imports() && model.is_waiting() {
                let now = model.desktop.dump();
                model.clean(UNDO);
                prop_assert_eq!(model.desktop.snapshot(), before, "undo right after {}", context);
                model.desktop.restore_dump(&now);
            }
        }
        model.check_exits("at the end");
    }
}
