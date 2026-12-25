//! What an import does outside the settings files. The shell runs each step; `<n>/steps.json` holds the list and is
//! written only here. Like `state`, this takes no lock: the caller holds the setups lock.

mod system;

pub use system::System;

use crate::apps::{self, Apps};
use crate::disk::Disk;
use crate::{Fail, state};
use anyhow::Result;
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::Path;

const FILE: &str = "steps.json";
const MAX_MESSAGE: usize = 500;

/// Each setup has at most one step of each kind; they are listed and run in this order.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Id {
    Language,
    Timezone,
    Packages,
    Flatpak,
    ByHand,
}

impl Id {
    pub const ALL: [Id; 5] = [Id::Language, Id::Timezone, Id::Packages, Id::Flatpak, Id::ByHand];

    pub const fn name(self) -> &'static str {
        match self {
            Id::Language => "language",
            Id::Timezone => "timezone",
            Id::Packages => "packages",
            Id::Flatpak => "flatpak",
            Id::ByHand => "by_hand",
        }
    }

    pub fn from_name(name: &str) -> Option<Id> {
        Id::ALL.into_iter().find(|id| id.name() == name)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case", deny_unknown_fields)]
pub enum What {
    Language { old: Option<String>, new: String },
    Timezone { old: Option<String>, new: String },
    Packages { names: BTreeSet<String> },
    Flatpak { names: BTreeSet<String> },
    ByHand { names: BTreeSet<String> },
}

impl What {
    pub fn id(&self) -> Id {
        match self {
            What::Language { .. } => Id::Language,
            What::Timezone { .. } => Id::Timezone,
            What::Packages { .. } => Id::Packages,
            What::Flatpak { .. } => Id::Flatpak,
            What::ByHand { .. } => Id::ByHand,
        }
    }

    /// Whether every value may stand in a command line.
    fn sound(&self) -> bool {
        let packages = |names: &BTreeSet<String>| !names.is_empty() && names.iter().all(|n| apps::package_name(n));
        match self {
            What::Language { old, new } => old.iter().chain([new]).all(|name| system::locale_name(name)),
            What::Timezone { old, new } => old.iter().chain([new]).all(|name| system::zone_name(name)),
            What::Packages { names } | What::ByHand { names } => packages(names),
            What::Flatpak { names } => !names.is_empty() && names.iter().all(|id| apps::app_id(id)),
        }
    }

    /// The value before and after a language or time zone step.
    fn values(&self) -> Option<(Option<&str>, &str)> {
        match self {
            What::Language { old, new } | What::Timezone { old, new } => Some((old.as_deref(), new)),
            What::Packages { .. } | What::Flatpak { .. } | What::ByHand { .. } => None,
        }
    }

    /// The names a step installs itself.
    fn installs(&self) -> Option<&BTreeSet<String>> {
        match self {
            What::Packages { names } | What::Flatpak { names } => Some(names),
            What::Language { .. } | What::Timezone { .. } | What::ByHand { .. } => None,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase", deny_unknown_fields)]
pub enum State {
    Waiting,
    /// `boot` is the start of the computer it runs in: after a restart it waits again.
    Running {
        boot: String,
    },
    Done,
    Failed {
        message: String,
    },
    Skipped,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Phase {
    Waiting,
    Running,
    Done,
    Failed,
    Skipped,
}

impl Phase {
    pub const fn name(self) -> &'static str {
        match self {
            Phase::Waiting => "waiting",
            Phase::Running => "running",
            Phase::Done => "done",
            Phase::Failed => "failed",
            Phase::Skipped => "skipped",
        }
    }
}

impl State {
    pub fn phase(&self) -> Phase {
        match self {
            State::Waiting => Phase::Waiting,
            State::Running { .. } => Phase::Running,
            State::Done => Phase::Done,
            State::Failed { .. } => Phase::Failed,
            State::Skipped => Phase::Skipped,
        }
    }
}

/// Every allowed change.
pub const TABLE: [(Phase, Phase); 6] = [
    (Phase::Waiting, Phase::Running),
    (Phase::Waiting, Phase::Skipped),
    (Phase::Running, Phase::Done),
    (Phase::Running, Phase::Failed),
    (Phase::Failed, Phase::Running),
    (Phase::Failed, Phase::Skipped),
];

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Event {
    Run,
    Done,
    Fail(String),
    Skip,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Step {
    step: What,
    state: State,
}

impl Step {
    fn new(step: What) -> Step {
        Step { step, state: State::Waiting }
    }

    pub fn id(&self) -> Id {
        self.step.id()
    }

    pub fn what(&self) -> &What {
        &self.step
    }

    pub fn state(&self) -> &State {
        &self.state
    }

    /// Whether it was started, so that the computer may hold its value.
    fn ran(&self) -> bool {
        match self.state {
            State::Running { .. } | State::Done | State::Failed { .. } => true,
            State::Waiting | State::Skipped => false,
        }
    }

    fn change(&mut self, to: State) -> Result<()> {
        if !TABLE.contains(&(self.state.phase(), to.phase())) {
            let message = format!("The {} step cannot go from {:?} to {:?}.", self.id().name(), self.state, to);
            return Err(Fail::new("step-state", message, "Look at the list of steps again.").into());
        }
        self.state = to;
        Ok(())
    }
}

/// The steps of one setup, in the order of `Id`, checked where they are made.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(transparent)]
pub struct Steps(Vec<Step>);

impl Steps {
    pub fn all(&self) -> &[Step] {
        &self.0
    }

    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }

    pub fn get(&self, id: Id) -> Option<&Step> {
        self.0.iter().find(|step| step.id() == id)
    }

    fn sound(&self) -> bool {
        !self.is_empty()
            && self.0.iter().all(|step| step.step.sound())
            && self.0.windows(2).all(|pair| pair[0].id() < pair[1].id())
    }

    /// Lists `what` as waiting; callers add in the order of `Id`.
    fn add(&mut self, what: What) {
        self.0.push(Step::new(what));
    }
}

/// What a setup asks for outside the settings files.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Wanted {
    pub apps: Apps,
    pub system: System,
}

/// What this computer has.
#[derive(Debug)]
pub struct Computer<'a> {
    pub apps: &'a apps::Here,
    pub system: System,
}

/// The parts of the setup the user took.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Chosen {
    pub apps: bool,
    pub system: bool,
}

/// The steps that bring `here` to `file`; one with nothing to do is left out.
pub fn plan(file: &Wanted, here: &Computer<'_>, chosen: Chosen) -> Steps {
    let mut steps = Steps::default();
    if chosen.system {
        if let Some(new) = file.system.language()
            && !here.system.language().is_some_and(|have| system::same_locale(have, new))
        {
            let old = here.system.language().map(str::to_owned);
            steps.add(What::Language { old, new: new.to_owned() });
        }
        if let Some(new) = file.system.timezone()
            && here.system.timezone() != Some(new)
        {
            let old = here.system.timezone().map(str::to_owned);
            steps.add(What::Timezone { old, new: new.to_owned() });
        }
    }
    if chosen.apps {
        let mut missing = apps::missing(&file.apps, here.apps);
        let mut packages = missing.repo;
        packages.append(&mut missing.tools);
        let mut by_hand = missing.aur;
        // Without pacman nothing here installs a package by its name.
        if !here.apps.arch() {
            by_hand.append(&mut packages);
        }
        if !packages.is_empty() {
            steps.add(What::Packages { names: packages });
        }
        if !missing.flatpak.is_empty() {
            steps.add(What::Flatpak { names: missing.flatpak });
        }
        if !by_hand.is_empty() {
            steps.add(What::ByHand { names: by_hand });
        }
    }
    steps
}

/// The value to go back to for one kind of step, `None` when there is nothing to set.
fn goal(later: &[Steps], id: Id, here: Option<&str>, same: fn(&str, &str) -> bool) -> Option<String> {
    let is_here = |value: &str| here.is_some_and(|have| same(have, value));
    let of_kind: Vec<&Step> = later.iter().filter_map(|steps| steps.get(id)).collect();
    // One that ran before a restart reads as waiting; the value it left, here or found by the next step, tells.
    let left = |at: usize, new: &str| {
        let next = of_kind.get(at + 1).and_then(|step| step.step.values()?.0);
        is_here(new) || next.is_some_and(|found| same(found, new))
    };
    let mut in_order = of_kind.iter().enumerate();
    let (_, first) =
        in_order.find(|(at, step)| step.ran() || step.step.values().is_some_and(|(_, new)| left(*at, new)))?;
    let old = first.step.values()?.0?;
    let running = of_kind.iter().any(|step| step.state.phase() == Phase::Running);
    (running || !is_here(old)).then(|| old.to_owned())
}

/// The steps that set the language and time zone back to what they were before the steps of `later`, which are
/// those of setups in rising order, read in this start of the computer.
pub fn back(later: &[Steps], here: &System) -> Steps {
    let mut steps = Steps::default();
    if let Some(new) = goal(later, Id::Language, here.language(), system::same_locale) {
        steps.add(What::Language { old: here.language().map(str::to_owned), new });
    }
    if let Some(new) = goal(later, Id::Timezone, here.timezone(), str::eq) {
        steps.add(What::Timezone { old: here.timezone().map(str::to_owned), new });
    }
    steps
}

/// The apps that done steps installed; going back keeps them.
pub fn stays(later: &[Steps]) -> BTreeSet<String> {
    let done = later.iter().flat_map(|steps| &steps.0).filter(|step| step.state == State::Done);
    done.filter_map(|step| step.step.installs()).flatten().cloned().collect()
}

/// The steps of the setup in `folder`, none when it has no list; `boot` is the id of this start of the computer.
pub fn read(disk: &Disk, folder: &Path, boot: &str) -> Result<Steps> {
    let file = folder.join(FILE);
    let Some(bytes) = disk.read(&file)? else { return Ok(Steps::default()) };
    let mut steps = serde_json::from_slice::<Steps>(&bytes).ok().filter(Steps::sound).ok_or_else(|| {
        let message = format!("{} is damaged or from a newer version.", file.display());
        Fail::new("damaged-setup", message, "Update Andromeda, or remove that file.")
    })?;
    for step in &mut steps.0 {
        if matches!(&step.state, State::Running { boot: then } if then != boot) {
            step.state = State::Waiting;
        }
    }
    Ok(steps)
}

fn write(disk: &Disk, folder: &Path, steps: &Steps) -> Result<()> {
    disk.replace(&folder.join(FILE), &serde_json::to_vec(steps)?, 0o600)?;
    Ok(())
}

/// Writes the list of a new setup. A list that is there may be further than the plan, so it stays.
pub fn create(disk: &Disk, folder: &Path, steps: &Steps) -> Result<()> {
    if steps.is_empty() || disk.read(&folder.join(FILE))?.is_some() {
        return Ok(());
    }
    write(disk, folder, steps)
}

/// The one change a caller makes to a step. Nothing starts before the setup is kept.
pub fn transition(disk: &Disk, folder: &Path, id: Id, event: Event, boot: &str) -> Result<()> {
    let mut steps = read(disk, folder, boot)?;
    let to = match event {
        Event::Run => {
            if state::read(disk, folder)? != Some(state::State::Kept) {
                let message = "The setup is not kept yet.";
                return Err(Fail::new("not-kept", message, "Keep it first: andromeda-setup keep.").into());
            }
            State::Running { boot: boot.to_owned() }
        }
        Event::Done => State::Done,
        Event::Fail(message) => State::Failed { message: message.chars().take(MAX_MESSAGE).collect() },
        Event::Skip => State::Skipped,
    };
    let step = steps.0.iter_mut().find(|step| step.id() == id).ok_or_else(|| Fail {
        exit: 5,
        ..Fail::new("not-found", format!("This setup has no {} step.", id.name()), "Look at the list of steps.")
    })?;
    step.change(to)?;
    write(disk, folder, &steps)
}

/// Skips the steps of these kinds that wait or failed, for a setup that a newer one replaces; returns how many.
pub fn skip(disk: &Disk, folder: &Path, ids: &[Id], boot: &str) -> Result<usize> {
    let mut steps = read(disk, folder, boot)?;
    let mut skipped = 0;
    let open = |step: &&mut Step| ids.contains(&step.id()) && TABLE.contains(&(step.state.phase(), Phase::Skipped));
    for step in steps.0.iter_mut().filter(open) {
        step.change(State::Skipped)?;
        skipped += 1;
    }
    if skipped > 0 {
        write(disk, folder, &steps)?;
    }
    Ok(skipped)
}

/// The steps of the setup in `folder` that are not over.
pub fn pending(disk: &Disk, folder: &Path, boot: &str) -> Result<Steps> {
    let mut steps = read(disk, folder, boot)?;
    steps.0.retain(|step| match step.state {
        State::Waiting | State::Running { .. } | State::Failed { .. } => true,
        State::Done | State::Skipped => false,
    });
    Ok(steps)
}

/// A step as a caller sees it.
#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct View {
    id: Id,
    state: Phase,
    #[serde(flatten)]
    what: Detail,
    /// Why a failed step failed, with its control characters written out.
    #[serde(skip_serializing_if = "Option::is_none")]
    message: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(untagged)]
enum Detail {
    Value { old: Option<String>, new: String },
    Names { names: BTreeSet<String> },
}

impl View {
    /// The step's name, its state and why it failed, on one line.
    pub fn line(&self) -> String {
        let state = format!("{}: {}", self.id.name(), self.state.name());
        match &self.message {
            Some(message) if !message.is_empty() => format!("{state}: {message}"),
            Some(_) | None => state,
        }
    }
}

fn written_out(text: &str) -> String {
    text.chars().map(|c| if c.is_control() { c.escape_default().to_string() } else { c.to_string() }).collect()
}

pub fn views(steps: &Steps) -> Vec<View> {
    let view = |step: &Step| View {
        id: step.id(),
        state: step.state.phase(),
        what: match &step.step {
            What::Language { old, new } | What::Timezone { old, new } => {
                Detail::Value { old: old.clone(), new: new.clone() }
            }
            What::Packages { names } | What::Flatpak { names } | What::ByHand { names } => {
                Detail::Names { names: names.clone() }
            }
        },
        message: match &step.state {
            State::Failed { message } => Some(written_out(message)),
            State::Waiting | State::Running { .. } | State::Done | State::Skipped => None,
        },
    };
    steps.0.iter().map(view).collect()
}

/// The commands to copy for the steps that wait or failed. Every value was checked, so none needs quoting.
pub fn lines(steps: &Steps) -> Vec<String> {
    let words = |names: &BTreeSet<String>| names.iter().map(String::as_str).collect::<Vec<_>>().join(" ");
    let open = steps.0.iter().filter(|step| match step.state {
        State::Waiting | State::Failed { .. } => true,
        State::Running { .. } | State::Done | State::Skipped => false,
    });
    open.map(|step| match &step.step {
        What::Language { new, .. } => format!("localectl set-locale LANG={new}"),
        What::Timezone { new, .. } => format!("timedatectl set-timezone {new}"),
        What::Packages { names } => format!("sudo pacman -Syu --needed {}", words(names)),
        What::Flatpak { names } => format!("flatpak install flathub {}", words(names)),
        What::ByHand { names } => format!("# Install by hand: {}", words(names)),
    })
    .collect()
}
