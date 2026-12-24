//! The steps after the settings: what may change them, what survives a restart, a power cut and a full disk, and
//! what a stranger's file can put into a command.

#![allow(clippy::unwrap_used, clippy::expect_used)]

use andromeda_setup::apps::{Apps, Here};
use andromeda_setup::disk::Disk;
use andromeda_setup::steps::{
    self, Chosen, Computer, Event, Id, Phase, State, Steps, System, TABLE, Wanted, What, lines, pending, plan,
};
use andromeda_setup::{Fail, LeftOut, Reason};
use proptest::prelude::*;
use std::cell::Cell;
use std::collections::BTreeSet;
use std::io;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use toml::Table;

const BOOT: &str = "boot-1";

fn write(path: &Path, bytes: &[u8]) {
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, bytes).unwrap();
}

/// A computer's root folder that knows two languages and two zones.
fn root() -> tempfile::TempDir {
    let dir = tempfile::tempdir().unwrap();
    let supported = b"en_US.UTF-8 UTF-8\nde_DE.UTF-8 UTF-8\nde_DE@euro ISO-8859-15\n";
    write(&dir.path().join("usr/share/i18n/SUPPORTED"), supported);
    for zone in ["Europe/Berlin", "America/Argentina/Salta", "Etc/GMT+1"] {
        write(&dir.path().join("usr/share/zoneinfo").join(zone), b"TZif2");
    }
    write(&dir.path().join("usr/share/zoneinfo/leapseconds"), b"# Leap seconds\n");
    dir
}

fn set(root: &Path, language: &str, zone: &str) {
    write(&root.join("etc/locale.conf"), format!("LANG={language}\nLC_TIME=C.UTF-8\n").as_bytes());
    let link = root.join("etc/localtime");
    let _ = std::fs::remove_file(&link);
    symlink(format!("../usr/share/zoneinfo/{zone}"), link).unwrap();
}

fn installed(root: &Path, name: &str, provides: &str) {
    let desc = format!("%NAME%\n{name}\n\n%PROVIDES%\n{provides}\n\n");
    write(&root.join(format!("var/lib/pacman/local/{name}-1/desc")), desc.as_bytes());
}

fn names(list: &[&str]) -> BTreeSet<String> {
    list.iter().map(|name| (*name).to_owned()).collect()
}

fn asked(root: &Path, language: &str, zone: &str) -> System {
    let table: Table = [("language", language), ("timezone", zone)]
        .into_iter()
        .map(|(key, value)| (key.to_owned(), value.into()))
        .collect();
    let (system, refused) = System::from_table(&table, root).unwrap();
    assert_eq!(refused, [], "{language} {zone}");
    system
}

fn wanted(root: &Path) -> Wanted {
    Wanted {
        apps: Apps {
            repo: names(&["gimp", "firefox", "vi"]),
            tools: names(&["ripgrep"]),
            aur: names(&["paru"]),
            flatpak: names(&["org.gnome.Maps", "com.example.Here"]),
        },
        system: asked(root, "de_DE.UTF-8", "Europe/Berlin"),
    }
}

const BOTH: Chosen = Chosen { apps: true, system: true };

/// The steps for an Arch computer set to English and Salta that has `firefox` and what provides `vi`.
fn planned(root: &Path, chosen: Chosen) -> Steps {
    set(root, "en_US.UTF-8", "America/Argentina/Salta");
    installed(root, "firefox", "");
    installed(root, "vim", "vi=9");
    let here = Here::read(root, "com.example.Here\tflathub\n").unwrap();
    let computer = Computer { apps: &here, system: System::read(root).unwrap().0 };
    plan(&wanted(root), &computer, chosen)
}

/// The folder of setup `number` in the state `word`.
fn folder(root: &Path, number: u64, word: &str) -> PathBuf {
    let folder = root.join(format!("setups/{number}"));
    write(&folder.join("state"), word.as_bytes());
    folder
}

fn list(folder: &Path) -> Vec<u8> {
    std::fs::read(folder.join("steps.json")).unwrap()
}

fn read(folder: &Path) -> Steps {
    steps::read(&Disk::default(), folder, BOOT).unwrap()
}

fn change(folder: &Path, id: Id, event: Event) -> anyhow::Result<()> {
    steps::transition(&Disk::default(), folder, id, event, BOOT)
}

fn code(error: &anyhow::Error) -> &'static str {
    error.downcast_ref::<Fail>().unwrap_or_else(|| panic!("no code: {error:#}")).code
}

fn whats(steps: &Steps) -> Vec<What> {
    steps.all().iter().map(|step| step.what().clone()).collect()
}

fn states(steps: &Steps) -> Vec<(Id, State)> {
    steps.all().iter().map(|step| (step.id(), step.state().clone())).collect()
}

fn language(old: &str, new: &str) -> What {
    What::Language { old: Some(old.to_owned()), new: new.to_owned() }
}

fn zone(old: &str, new: &str) -> What {
    What::Timezone { old: Some(old.to_owned()), new: new.to_owned() }
}

#[test]
fn a_plan_holds_only_what_this_computer_lacks() {
    let dir = root();
    let steps = planned(dir.path(), BOTH);
    let expected = [
        language("en_US.UTF-8", "de_DE.UTF-8"),
        zone("America/Argentina/Salta", "Europe/Berlin"),
        What::Packages { names: names(&["gimp", "ripgrep"]) },
        What::Flatpak { names: names(&["org.gnome.Maps"]) },
        What::ByHand { names: names(&["paru"]) },
    ];
    assert_eq!(whats(&steps), expected);
    assert!(steps.all().iter().all(|step| *step.state() == State::Waiting));
    assert_eq!(steps.all().iter().map(steps::Step::id).collect::<Vec<_>>(), Id::ALL);
    assert_eq!(planned(dir.path(), BOTH), steps);
    assert_eq!(whats(&planned(dir.path(), Chosen { apps: true, system: false })), expected[2..]);
    assert_eq!(whats(&planned(dir.path(), Chosen { apps: false, system: true })), expected[..2]);

    set(dir.path(), "de_DE.UTF-8", "Europe/Berlin");
    for name in ["gimp", "ripgrep", "paru"] {
        installed(dir.path(), name, "");
    }
    let here = Here::read(dir.path(), "com.example.Here\tflathub\norg.gnome.Maps\tflathub\n").unwrap();
    let computer = Computer { apps: &here, system: System::read(dir.path()).unwrap().0 };
    assert!(plan(&wanted(dir.path()), &computer, BOTH).is_empty());
}

#[test]
fn another_spelling_of_the_language_is_no_step() {
    let dir = root();
    set(dir.path(), "de_DE.utf8", BERLIN);
    let apps = Here::read(dir.path(), "").unwrap();
    let computer = Computer { apps: &apps, system: System::read(dir.path()).unwrap().0 };
    assert!(plan(&wanted(dir.path()), &computer, Chosen { apps: false, system: true }).is_empty());
}

#[test]
fn without_pacman_every_package_is_installed_by_hand() {
    let dir = root();
    let here = Here::read(dir.path(), "").unwrap();
    let computer = Computer { apps: &here, system: System::default() };
    let steps = plan(&wanted(dir.path()), &computer, BOTH);
    let expected = [
        What::Language { old: None, new: "de_DE.UTF-8".to_owned() },
        What::Timezone { old: None, new: "Europe/Berlin".to_owned() },
        What::Flatpak { names: names(&["org.gnome.Maps", "com.example.Here"]) },
        What::ByHand { names: names(&["gimp", "firefox", "vi", "ripgrep", "paru"]) },
    ];
    assert_eq!(whats(&steps), expected);
}

#[test]
fn the_commands_are_those_of_the_steps_that_wait_or_failed() {
    let dir = root();
    let steps = planned(dir.path(), BOTH);
    assert_eq!(
        lines(&steps),
        [
            "localectl set-locale LANG=de_DE.UTF-8",
            "timedatectl set-timezone Europe/Berlin",
            "sudo pacman -Syu --needed gimp ripgrep",
            "flatpak install flathub org.gnome.Maps",
            "# Install by hand: paru",
        ]
    );
    let folder = folder(dir.path(), 1, "kept");
    steps::create(&Disk::default(), &folder, &steps).unwrap();
    change(&folder, Id::Language, Event::Skip).unwrap();
    change(&folder, Id::Timezone, Event::Run).unwrap();
    change(&folder, Id::Packages, Event::Run).unwrap();
    change(&folder, Id::Packages, Event::Fail("no network".to_owned())).unwrap();
    let open =
        ["sudo pacman -Syu --needed gimp ripgrep", "flatpak install flathub org.gnome.Maps", "# Install by hand: paru"];
    assert_eq!(lines(&read(&folder)), open);
    change(&folder, Id::Timezone, Event::Done).unwrap();
    let left = pending(&Disk::default(), &folder, BOOT).unwrap();
    assert_eq!(left.all().iter().map(steps::Step::id).collect::<Vec<_>>(), [Id::Packages, Id::Flatpak, Id::ByHand]);
}

#[test]
fn a_list_is_written_once() {
    let dir = root();
    let steps = planned(dir.path(), BOTH);
    let folder = folder(dir.path(), 1, "kept");
    let disk = Disk::default();
    steps::create(&disk, &folder, &Steps::default()).unwrap();
    assert!(!folder.join("steps.json").exists());
    assert!(read(&folder).is_empty());
    steps::create(&disk, &folder, &steps).unwrap();
    change(&folder, Id::Language, Event::Run).unwrap();
    let before = list(&folder);
    steps::create(&disk, &folder, &steps).unwrap();
    assert_eq!(list(&folder), before);
}

/// The state of the language step after `history`.
fn after(folder: &Path, history: &[Event]) -> Vec<u8> {
    let _ = std::fs::remove_file(folder.join("steps.json"));
    let dir = root();
    steps::create(&Disk::default(), folder, &planned(dir.path(), BOTH)).unwrap();
    for event in history {
        change(folder, Id::Language, event.clone()).unwrap();
    }
    list(folder)
}

fn histories() -> [(Phase, Vec<Event>); 5] {
    let fail = || Event::Fail("no".to_owned());
    [
        (Phase::Waiting, vec![]),
        (Phase::Running, vec![Event::Run]),
        (Phase::Done, vec![Event::Run, Event::Done]),
        (Phase::Failed, vec![Event::Run, fail()]),
        (Phase::Skipped, vec![Event::Skip]),
    ]
}

#[test]
fn every_state_and_event() {
    let dir = tempfile::tempdir().unwrap();
    let folder = folder(dir.path(), 1, "kept");
    let events = [Event::Run, Event::Done, Event::Fail("broke".to_owned()), Event::Skip];
    let mut allowed = 0;
    for (from, history) in histories() {
        for event in &events {
            let expected = match (from, event) {
                (Phase::Waiting | Phase::Failed, Event::Run) => Some(State::Running { boot: BOOT.to_owned() }),
                (Phase::Waiting | Phase::Failed, Event::Skip) => Some(State::Skipped),
                (Phase::Running, Event::Done) => Some(State::Done),
                (Phase::Running, Event::Fail(message)) => Some(State::Failed { message: message.clone() }),
                _ => None,
            };
            let before = after(&folder, &history);
            let done = change(&folder, Id::Language, event.clone());
            if let Some(state) = expected {
                done.unwrap();
                assert!(TABLE.contains(&(from, state.phase())));
                assert_eq!(*read(&folder).get(Id::Language).unwrap().state(), state, "{from:?} {event:?}");
                allowed += 1;
            } else {
                assert_eq!(code(&done.expect_err("refused")), "step-state", "{from:?} {event:?}");
                assert_eq!(list(&folder), before);
            }
        }
    }
    assert_eq!(allowed, TABLE.len());
}

#[test]
fn nothing_starts_before_the_setup_is_kept() {
    let dir = tempfile::tempdir().unwrap();
    for word in ["", "staged", "switched", "undoing", "undone"] {
        for history in [vec![], vec![Event::Run, Event::Fail("no".to_owned())]] {
            let folder = folder(dir.path(), 1, "kept");
            let before = after(&folder, &history);
            if word.is_empty() {
                std::fs::remove_file(folder.join("state")).unwrap();
            } else {
                write(&folder.join("state"), word.as_bytes());
            }
            let error = change(&folder, Id::Language, Event::Run).expect_err("started");
            assert_eq!(code(&error), "not-kept", "{word}");
            assert_eq!(list(&folder), before, "{word}");
            change(&folder, Id::Language, Event::Skip).unwrap();
        }
    }
}

#[test]
fn a_step_that_ran_when_the_computer_restarted_waits_again() {
    let dir = root();
    let folder = folder(dir.path(), 1, "kept");
    let disk = Disk::default();
    steps::create(&disk, &folder, &planned(dir.path(), BOTH)).unwrap();
    change(&folder, Id::Language, Event::Run).unwrap();
    assert_eq!(*read(&folder).get(Id::Language).unwrap().state(), State::Running { boot: BOOT.to_owned() });

    let later = steps::read(&disk, &folder, "boot-2").unwrap();
    assert_eq!(*later.get(Id::Language).unwrap().state(), State::Waiting);
    assert!(lines(&later).contains(&"localectl set-locale LANG=de_DE.UTF-8".to_owned()));
    let report = steps::transition(&disk, &folder, Id::Language, Event::Done, "boot-2");
    assert_eq!(code(&report.expect_err("done without running")), "step-state");
    steps::transition(&disk, &folder, Id::Language, Event::Run, "boot-2").unwrap();
    steps::transition(&disk, &folder, Id::Language, Event::Done, "boot-2").unwrap();
    assert_eq!(*read(&folder).get(Id::Language).unwrap().state(), State::Done);
}

#[test]
fn a_step_that_is_not_listed_is_not_found() {
    let dir = root();
    let folder = folder(dir.path(), 1, "kept");
    let steps = planned(dir.path(), Chosen { apps: false, system: true });
    steps::create(&Disk::default(), &folder, &steps).unwrap();
    assert_eq!(code(&change(&folder, Id::Flatpak, Event::Skip).expect_err("there")), "not-found");
    for id in Id::ALL {
        assert_eq!(Id::from_name(id.name()), Some(id));
    }
    assert_eq!(Id::from_name("Language"), None);
}

#[test]
fn a_damaged_or_unknown_list_is_an_error_and_stays() {
    let dir = tempfile::tempdir().unwrap();
    let folder = folder(dir.path(), 1, "kept");
    let item = |step: &str, state: &str| format!(r#"{{"step":{step},"state":{state}}}"#);
    let packages = |name: &str| item(&format!(r#"{{"packages":{{"names":["{name}"]}}}}"#), r#""waiting""#);
    let zone_step = |new: &str| item(&format!(r#"{{"timezone":{{"old":null,"new":"{new}"}}}}"#), r#""waiting""#);
    let good = packages("vim");
    let cases = [
        String::new(),
        "[".to_owned(),
        "[]".to_owned(),
        "{}".to_owned(),
        format!("[{good}"),
        format!("[{good},{good}]"),
        format!("[{good},{}]", zone_step("Europe/Berlin")),
        format!("[{}]", item(r#"{"reboot":{}}"#, r#""waiting""#)),
        format!("[{}]", item(r#"{"packages":{"names":["vim"]}}"#, r#""paused""#)),
        format!("[{}]", item(r#"{"packages":{"names":["vim"],"more":1}}"#, r#""waiting""#)),
        format!("[{}]", item(r#"{"packages":{"names":["vim"]}}"#, r#"{"running":{}}"#)),
        format!("[{}]", good.replace(r#""state""#, r#""later":1,"state""#)),
        format!("[{}]", item(r#"{"packages":{"names":[]}}"#, r#""waiting""#)),
        format!("[{}]", packages("vim; reboot")),
        format!("[{}]", packages("--noconfirm")),
        format!("[{}]", item(r#"{"flatpak":{"names":["a.b.$(id)"]}}"#, r#""waiting""#)),
        format!("[{}]", zone_step("Europe/Berlin && reboot")),
        format!("[{}]", item(r#"{"language":{"old":"`id`","new":"C.UTF-8"}}"#, r#""waiting""#)),
    ];
    write(&folder.join("steps.json"), format!("[{good}]").as_bytes());
    assert_eq!(read(&folder).all().len(), 1);
    for case in cases {
        write(&folder.join("steps.json"), case.as_bytes());
        let disk = Disk::default();
        let errors = [
            steps::read(&disk, &folder, BOOT).map(drop),
            pending(&disk, &folder, BOOT).map(drop),
            change(&folder, Id::Packages, Event::Skip),
            steps::skip(&disk, &folder, &Id::ALL, BOOT).map(drop),
        ];
        for error in errors {
            let error = error.expect_err(&case);
            assert_eq!(code(&error), "damaged-setup", "{case}");
            assert!(!error.downcast_ref::<Fail>().unwrap().hint.is_empty());
        }
        assert_eq!(list(&folder), case.as_bytes());
    }
}

/// A setup whose language and packages are done, whose zone waits and whose Flatpak apps failed.
fn part_way(dir: &Path) -> PathBuf {
    let folder = folder(dir, 1, "kept");
    let computer = root();
    steps::create(&Disk::default(), &folder, &planned(computer.path(), BOTH)).unwrap();
    for id in [Id::Language, Id::Packages] {
        change(&folder, id, Event::Run).unwrap();
        change(&folder, id, Event::Done).unwrap();
    }
    change(&folder, Id::Flatpak, Event::Run).unwrap();
    change(&folder, Id::Flatpak, Event::Fail("no".to_owned())).unwrap();
    folder
}

#[test]
fn a_skip_ends_what_waits_or_failed_of_the_kinds_named() {
    let dir = tempfile::tempdir().unwrap();
    let folder = part_way(dir.path());
    let disk = Disk::default();
    let before = list(&folder);
    steps::skip(&disk, &folder, &[], BOOT).unwrap();
    steps::skip(&disk, &folder, &[Id::Language, Id::Packages], BOOT).unwrap();
    assert_eq!(list(&folder), before);

    steps::skip(&disk, &folder, &[Id::Language, Id::Timezone, Id::Flatpak], BOOT).unwrap();
    let expected = [
        (Id::Language, State::Done),
        (Id::Timezone, State::Skipped),
        (Id::Packages, State::Done),
        (Id::Flatpak, State::Skipped),
        (Id::ByHand, State::Waiting),
    ];
    assert_eq!(states(&read(&folder)), expected);
    let after = list(&folder);
    steps::skip(&disk, &folder, &Id::ALL, BOOT).unwrap();
    assert_ne!(list(&folder), after);
    let after = list(&folder);
    steps::skip(&disk, &folder, &Id::ALL, BOOT).unwrap();
    assert_eq!(list(&folder), after);

    let none = dir.path().join("setups/2");
    steps::skip(&disk, &none, &Id::ALL, BOOT).unwrap();
    assert!(!none.join("steps.json").exists());
}

#[test]
fn a_skip_leaves_a_running_step_until_the_computer_restarts() {
    let dir = tempfile::tempdir().unwrap();
    let folder = part_way(dir.path());
    change(&folder, Id::Timezone, Event::Run).unwrap();
    let disk = Disk::default();
    steps::skip(&disk, &folder, &[Id::Timezone], BOOT).unwrap();
    assert_eq!(*read(&folder).get(Id::Timezone).unwrap().state(), State::Running { boot: BOOT.to_owned() });
    steps::skip(&disk, &folder, &[Id::Timezone], "boot-2").unwrap();
    assert_eq!(*read(&folder).get(Id::Timezone).unwrap().state(), State::Skipped);
}

#[test]
fn what_done_steps_installed_stays() {
    let dir = tempfile::tempdir().unwrap();
    let folder = part_way(dir.path());
    assert_eq!(steps::stays(&[read(&folder)]), names(&["gimp", "ripgrep"]));
    change(&folder, Id::Flatpak, Event::Run).unwrap();
    change(&folder, Id::Flatpak, Event::Done).unwrap();
    change(&folder, Id::ByHand, Event::Run).unwrap();
    change(&folder, Id::ByHand, Event::Done).unwrap();
    assert_eq!(steps::stays(&[Steps::default(), read(&folder)]), names(&["gimp", "org.gnome.Maps", "ripgrep"]));
}

/// The steps of a plan for `language` and `zone` on a computer set to `here`, after `events` on the language step.
fn step_of(here: (&str, &str), language: &str, zone: &str, events: &[Event]) -> Steps {
    let computer = root();
    set(computer.path(), here.0, here.1);
    let folder = folder(computer.path(), 1, "kept");
    let apps = Here::read(computer.path(), "").unwrap();
    let asked = Wanted { apps: Apps::default(), system: asked(computer.path(), language, zone) };
    let now = Computer { apps: &apps, system: System::read(computer.path()).unwrap().0 };
    steps::create(&Disk::default(), &folder, &plan(&asked, &now, BOTH)).unwrap();
    for event in events {
        change(&folder, Id::Language, event.clone()).unwrap();
    }
    read(&folder)
}

/// What the computer below a fresh root says when set to `language` and `zone`.
fn set_to(language: &str, zone: &str) -> System {
    let computer = root();
    set(computer.path(), language, zone);
    System::read(computer.path()).unwrap().0
}

const SALTA: &str = "America/Argentina/Salta";
const BERLIN: &str = "Europe/Berlin";

#[test]
fn going_back_sets_what_stood_before_the_first_step_that_ran() {
    let ran = [Event::Run, Event::Done];
    let first = step_of(("en_US.UTF-8", SALTA), "de_DE.UTF-8", SALTA, &ran);
    let second = step_of(("de_DE.UTF-8", SALTA), "de_DE@euro", SALTA, &ran);
    let here = set_to("de_DE@euro", SALTA);
    let both = [first, second];
    assert_eq!(whats(&steps::back(&both, &here)), [language("de_DE@euro", "en_US.UTF-8")]);
    assert_eq!(whats(&steps::back(&both[1..], &here)), [language("de_DE@euro", "de_DE.UTF-8")]);
    assert!(steps::back(&[], &here).is_empty());
    // Set back by hand already.
    assert!(steps::back(&both, &set_to("en_US.utf8", SALTA)).is_empty());
}

#[test]
fn a_step_that_never_ran_is_not_gone_back_from() {
    for events in [vec![], vec![Event::Skip]] {
        let steps = step_of(("en_US.UTF-8", SALTA), "de_DE.UTF-8", BERLIN, &events);
        assert!(steps::back(std::slice::from_ref(&steps), &set_to("en_US.UTF-8", SALTA)).is_empty());
        // The value it asks for is there, as after a run that a restart cut off.
        let back = steps::back(&[steps], &set_to("de_DE.utf8", BERLIN));
        assert_eq!(whats(&back), [language("de_DE.utf8", "en_US.UTF-8"), zone(BERLIN, SALTA)]);
    }
}

#[test]
fn a_running_step_is_gone_back_from_even_before_it_changed_anything() {
    let steps = step_of(("en_US.UTF-8", SALTA), "de_DE.UTF-8", SALTA, &[Event::Run]);
    let back = steps::back(&[steps], &set_to("en_US.UTF-8", SALTA));
    assert_eq!(whats(&back), [language("en_US.UTF-8", "en_US.UTF-8")]);
}

#[test]
fn without_a_value_from_before_there_is_no_step_back() {
    let dir = root();
    let folder = folder(dir.path(), 1, "kept");
    let apps = Here::read(dir.path(), "").unwrap();
    let computer = Computer { apps: &apps, system: System::default() };
    steps::create(&Disk::default(), &folder, &plan(&wanted(dir.path()), &computer, BOTH)).unwrap();
    change(&folder, Id::Language, Event::Run).unwrap();
    assert!(steps::back(&[read(&folder)], &set_to("de_DE.UTF-8", SALTA)).is_empty());
}

/// What the shell did with a step before the computer was looked at again.
#[derive(Debug, Clone, Copy)]
enum Fate {
    Waits,
    Skipped,
    /// Started and not reported; `set` says whether the value was set.
    Runs {
        set: bool,
    },
    Done,
    Fails {
        set: bool,
    },
}

fn fate() -> impl Strategy<Value = Fate> {
    prop_oneof![
        Just(Fate::Waits),
        Just(Fate::Skipped),
        any::<bool>().prop_map(|set| Fate::Runs { set }),
        Just(Fate::Done),
        any::<bool>().prop_map(|set| Fate::Fails { set }),
    ]
}

const LANGUAGES: [&str; 3] = ["en_US.UTF-8", "de_DE.UTF-8", "de_DE@euro"];
const ZONES: [&str; 3] = [SALTA, BERLIN, "Etc/GMT+1"];
const KINDS: [Id; 2] = [Id::Language, Id::Timezone];

/// One kind of step of one setup as it happened: the values are places in `LANGUAGES` or `ZONES`.
#[derive(Debug, Clone, Copy)]
struct Past {
    before: usize,
    asked: usize,
    fate: Fate,
    cut: bool,
}

impl Past {
    fn running(self) -> bool {
        !self.cut && self.asked != self.before && matches!(self.fate, Fate::Runs { .. })
    }
}

fn named(kind: Id, value: &str) -> Option<usize> {
    let values = if kind == Id::Language { LANGUAGES } else { ZONES };
    let value = value.replace(".utf8", ".UTF-8");
    values.iter().position(|known| *known == value)
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 512, failure_persistence: None, ..ProptestConfig::default() })]

    #[test]
    fn going_back_from_any_setup_of_a_chain_sets_what_stood_before_it(
        start in (0..3usize, 0..3usize),
        short in any::<bool>(),
        chain in prop::collection::vec(((0..3usize, fate()), (0..3usize, fate())), 1..=4),
        // The setups before this one ran in the start of the computer that is over.
        restart in 0..=4usize,
    ) {
        let computer = root();
        let spelled = if short { LANGUAGES[start.0].replace("UTF-8", "utf8") } else { LANGUAGES[start.0].to_owned() };
        let mut values = [spelled, ZONES[start.1].to_owned()];
        set(computer.path(), &values[0], &values[1]);
        let apps = Here::read(computer.path(), "").unwrap();
        let disk = Disk::default();
        let mut past: Vec<[Past; 2]> = Vec::new();
        for (at, (language, zone)) in chain.iter().enumerate() {
            let boot = if at < restart { "boot-1" } else { "boot-2" };
            let folder = folder(computer.path(), at as u64 + 1, "kept");
            let system = asked(computer.path(), LANGUAGES[language.0], ZONES[zone.0]);
            let wanted = Wanted { apps: Apps::default(), system };
            let here = Computer { apps: &apps, system: System::read(computer.path()).unwrap().0 };
            steps::create(&disk, &folder, &plan(&wanted, &here, BOTH)).unwrap();
            past.push([0, 1].map(|kind| {
                let (asked, fate) = [*language, *zone][kind];
                let before = named(KINDS[kind], &values[kind]).unwrap();
                Past { before, asked, fate, cut: at < restart }
            }));
            for (kind, id) in KINDS.into_iter().enumerate() {
                let Past { before, asked, fate, .. } = past[at][kind];
                if before == asked {
                    prop_assert!(steps::read(&disk, &folder, boot).unwrap().get(id).is_none());
                    continue;
                }
                let (events, set): (Vec<Event>, bool) = match fate {
                    Fate::Waits => (vec![], false),
                    Fate::Skipped => (vec![Event::Skip], false),
                    Fate::Runs { set } => (vec![Event::Run], set),
                    Fate::Done => (vec![Event::Run, Event::Done], true),
                    Fate::Fails { set } => (vec![Event::Run, Event::Fail("no".to_owned())], set),
                };
                for event in events {
                    steps::transition(&disk, &folder, id, event, boot).unwrap();
                }
                if set {
                    values[kind] = [LANGUAGES, ZONES][kind][asked].to_owned();
                }
            }
            set(computer.path(), &values[0], &values[1]);
        }

        let here = System::read(computer.path()).unwrap().0;
        let lists: Vec<Steps> = (1..=chain.len())
            .map(|number| computer.path().join(format!("setups/{number}")))
            .map(|folder| steps::read(&disk, &folder, "boot-2").unwrap())
            .collect();
        for from in 0..chain.len() {
            let back = steps::back(&lists[from..], &here);
            for (kind, id) in KINDS.into_iter().enumerate() {
                let now = named(id, &values[kind]).unwrap();
                let goal = past[from][kind].before;
                let running = past[from..].iter().any(|setup| setup[kind].running());
                let step = back.get(id).map(|step| match step.what() {
                    What::Language { old, new } | What::Timezone { old, new } => (old.clone(), new.clone()),
                    What::Packages { .. } | What::Flatpak { .. } | What::ByHand { .. } => unreachable!(),
                });
                match step {
                    Some((old, new)) => {
                        prop_assert!(running || goal != now, "{id:?} from {from}: a step with nothing to do");
                        prop_assert_eq!(old.as_ref(), Some(&values[kind]));
                        prop_assert_eq!(named(id, &new), Some(goal), "{:?} from {}", id, from);
                    }
                    None => {
                        prop_assert!(!running && goal == now, "{id:?} from {from}: no step");
                    }
                }
            }
        }
    }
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

/// Stops and fails `run` at each of its disk operations: every list is then the old or the new one, and a second
/// run ends where an uninterrupted one does.
fn at_every_operation(folders: &[&Path], run: impl Fn(&Disk) -> anyhow::Result<()>) {
    let take = || folders.iter().map(|folder| std::fs::read(folder.join("steps.json")).ok()).collect::<Vec<_>>();
    let put = |lists: &[Option<Vec<u8>>]| {
        for (folder, bytes) in folders.iter().zip(lists) {
            match bytes {
                Some(bytes) => write(&folder.join("steps.json"), bytes),
                None => drop(std::fs::remove_file(folder.join("steps.json"))),
            }
        }
    };
    let start = take();
    let (disk, count) = faulty(None);
    run(&disk).unwrap();
    let end = take();
    assert_ne!(start, end);
    assert!(count.get() > 0);
    for k in 0..count.get() {
        for fault in [Fault::Stop(k), Fault::Full(k)] {
            put(&start);
            let result = run(&faulty(Some(fault)).0);
            assert!(result.is_err(), "{fault:?}");
            for ((now, old), new) in take().iter().zip(&start).zip(&end) {
                assert!(now == old || now == new, "{fault:?}: neither old nor new");
            }
            if let Err(error) = run(&Disk::default()) {
                assert_eq!(code(&error), "step-state", "{fault:?}");
            }
            assert_eq!(take(), end, "{fault:?}");
        }
    }
}

#[test]
fn every_write_can_be_stopped_or_fail() {
    let dir = root();
    let steps = planned(dir.path(), BOTH);
    let folder = folder(dir.path(), 1, "kept");
    at_every_operation(&[&folder], |disk| steps::create(disk, &folder, &steps));
    for event in [Event::Run, Event::Fail("no".to_owned()), Event::Run, Event::Done] {
        at_every_operation(&[&folder], |disk| steps::transition(disk, &folder, Id::Language, event.clone(), BOOT));
    }
}

#[test]
fn a_skip_can_be_stopped_or_fail_anywhere() {
    let dir = tempfile::tempdir().unwrap();
    let folder = part_way(dir.path());
    at_every_operation(&[&folder], |disk| steps::skip(disk, &folder, &Id::ALL, BOOT).map(drop));
}

fn system_left_out(path: &str) -> LeftOut {
    LeftOut { owner: "system".to_owned(), path: path.to_owned(), reason: Reason::Unknown }
}

#[test]
fn what_the_computer_is_set_to() {
    let dir = root();
    let root = dir.path();
    let read = || {
        let (system, refused) = System::read(root).unwrap();
        (system.language().map(str::to_owned), system.timezone().map(str::to_owned), refused)
    };
    assert_eq!(read(), (None, None, vec![]));
    set(root, "de_DE@euro", "Etc/GMT+1");
    assert_eq!(read(), (Some("de_DE@euro".to_owned()), Some("Etc/GMT+1".to_owned()), vec![]));
    write(&root.join("etc/locale.conf"), b"# LANG=no\nLANG=en_US.UTF-8\n  LANG=\"de_DE.UTF-8\"\n");
    std::fs::remove_file(root.join("etc/localtime")).unwrap();
    symlink("/usr/share/zoneinfo/America/Argentina/Salta", root.join("etc/localtime")).unwrap();
    let salta = Some("America/Argentina/Salta".to_owned());
    assert_eq!(read(), (Some("de_DE.UTF-8".to_owned()), salta, vec![]));
    write(&root.join("etc/locale.conf"), b"LANG=\n");
    std::fs::remove_file(root.join("etc/localtime")).unwrap();
    write(&root.join("etc/localtime"), b"TZif2");
    assert_eq!(read(), (None, None, vec![]));
    write(&root.join("etc/locale.conf"), b"LANG=en US\n");
    std::fs::remove_file(root.join("etc/localtime")).unwrap();
    symlink("/etc/elsewhere", root.join("etc/localtime")).unwrap();
    assert_eq!(read(), (None, None, vec![system_left_out("language"), system_left_out("timezone")]));
}

#[test]
fn only_what_this_computer_knows_is_taken() {
    let dir = root();
    let take = |key: &str, value: toml::Value| {
        let table: Table = [(key.to_owned(), value)].into_iter().collect();
        System::from_table(&table, dir.path())
    };
    for zone in ["Europe/Berlin", "America/Argentina/Salta", "Etc/GMT+1"] {
        let (system, refused) = take("timezone", zone.into()).unwrap();
        assert_eq!((system.timezone(), refused), (Some(zone), vec![]));
    }
    // The codeset is compared as glibc does, and the setup holds the spelling of the list.
    for (asked, kept) in [
        ("de_DE@euro", "de_DE@euro"),
        ("en_US.utf8", "en_US.UTF-8"),
        ("en_US.Utf-8", "en_US.UTF-8"),
        ("de_DE.UTF_8", "de_DE.UTF-8"),
    ] {
        let (system, refused) = take("language", asked.into()).unwrap();
        assert_eq!((system.language(), refused), (Some(kept), vec![]), "{asked}");
    }

    for (key, value) in [
        ("timezone", "Europe"),
        ("timezone", "Europe/Paris"),
        ("timezone", "Europe/Berlin/x"),
        ("timezone", "leapseconds"),
        ("language", "fr_FR.UTF-8"),
        ("language", "UTF-8"),
        ("language", "en_us.UTF-8"),
        ("language", "en_US"),
        ("language", "de_DE.UTF-8@euro"),
    ] {
        let (system, refused) = take(key, value.into()).unwrap();
        assert_eq!((system, refused), (System::default(), vec![system_left_out(key)]), "{value}");
    }
    for (key, value) in [("timezone", toml::Value::from(1)), ("clock", "24h".into())] {
        assert_eq!(code(&take(key, value).expect_err(key)), "bad-setup");
    }
}

/// Values that would do more than name a language or a zone when pasted, on a computer that lists every one.
#[test]
fn a_value_that_is_not_a_plain_word_is_refused_even_when_it_is_known() {
    let dir = root();
    let hostile = [
        "de;reboot",
        "de$(id)",
        "de`id`",
        "de&&id",
        "de|sh",
        "de>x",
        "de'x",
        "de\"x",
        "de\\x",
        "de*",
        "de~",
        "de#x",
        "x",
        "a23456789b123456789c123456789d123456789e1",
    ];
    let supported = hostile.join(" UTF-8\n") + " UTF-8\n";
    write(&dir.path().join("usr/share/i18n/SUPPORTED"), supported.as_bytes());
    for name in hostile {
        let table: Table = [("language".to_owned(), name.into())].into_iter().collect();
        let (system, refused) = System::from_table(&table, dir.path()).unwrap();
        assert_eq!((system.language(), refused), (None, vec![system_left_out("language")]), "{name}");
    }
    // Neither a name nor a listed spelling of one may differ only by what the comparison ignores.
    for (listed, asked) in [("de_DE.UTF;-8", "de_DE.UTF-8"), ("de_DE.UTF-8", "de_DE.UTF;-8")] {
        write(&dir.path().join("usr/share/i18n/SUPPORTED"), format!("{listed} UTF-8\n").as_bytes());
        let table: Table = [("language".to_owned(), asked.into())].into_iter().collect();
        let (system, refused) = System::from_table(&table, dir.path()).unwrap();
        assert_eq!((system.language(), refused), (None, vec![system_left_out("language")]), "{listed} {asked}");
    }
    let zones =
        ["A;id", "A$(id)", "A B", "-x", "a/b/c/d", "A/../A", "/usr/share/zoneinfo/Europe/Berlin", "A//B", "A\nid"];
    for name in ["A;id", "A$(id)", "A B", "-x", "a/b/c/d", "A/B", "A\nid"] {
        write(&dir.path().join("usr/share/zoneinfo").join(name), b"TZif2");
    }
    for name in zones {
        let table: Table = [("timezone".to_owned(), name.into())].into_iter().collect();
        let (system, refused) = System::from_table(&table, dir.path()).unwrap();
        assert_eq!((system.timezone(), refused), (None, vec![system_left_out("timezone")]), "{name}");
    }
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 256, failure_persistence: None, ..ProptestConfig::default() })]

    #[test]
    fn no_value_of_a_file_makes_more_than_one_word(
        language in "[a-zA-Z0-9_.@ ;$()&|'\"`#-]{1,12}",
        zone in "[a-zA-Z0-9_+ ;$()&|'\"`#-]{1,8}(/[a-zA-Z0-9_+;-]{1,5}){0,3}",
    ) {
        let dir = root();
        write(&dir.path().join("usr/share/i18n/SUPPORTED"), format!("{language} UTF-8\n").as_bytes());
        write(&dir.path().join("usr/share/zoneinfo").join(&zone), b"TZif2");
        let table: Table = [("language", &language), ("timezone", &zone)]
            .into_iter()
            .map(|(key, value)| (key.to_owned(), value.as_str().into()))
            .collect();
        let (system, _) = System::from_table(&table, dir.path()).unwrap();
        let here = Here::read(dir.path(), "").unwrap();
        let computer = Computer { apps: &here, system: System::default() };
        let asked = Wanted { apps: Apps::default(), system };
        for line in lines(&plan(&asked, &computer, BOTH)) {
            prop_assert!(line.bytes().all(|b| b.is_ascii_alphanumeric() || b" _.@+/=-".contains(&b)), "{}", line);
            prop_assert_eq!(line.split(' ').count(), 3, "{}", line);
        }
    }
}
