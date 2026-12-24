//! The apps, language and time zone of a setup, from one computer to another: what an export lists, what an import
//! and a restore leave to do, and what the kept folder holds of them.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::Part;
use andromeda_setup::compare::{self, compare};
use andromeda_setup::disk::Disk;
use andromeda_setup::filter::Inputs;
use andromeda_setup::folder::Wrote;
use andromeda_setup::gather;
use andromeda_setup::host::Host;
use andromeda_setup::steps::{Event, Id};
use andromeda_setup::switch::{Apply, Parts, Report, Setups};
use common::code;
use common::desktop::Desktop;
use serde_json::{Value, json};
use std::collections::BTreeSet;
use std::path::PathBuf;
use toml::Table;

/// What `flatpak list` prints for these apps.
fn from_flathub(ids: &[impl std::fmt::Display]) -> String {
    ids.iter().fold(String::new(), |list, id| list + &id.to_string() + "\tflathub\n")
}

/// A computer set to `language` and `zone` with these apps, tools and Flatpak apps.
fn computer(language: &str, zone: &str, apps: &[&str], tools: &[&str], flatpaks: &[&str]) -> Desktop {
    let desktop = Desktop::empty();
    desktop.system(language, zone);
    // A computer without any package of its own still has a pacman database and sync databases.
    desktop.install("base", false);
    for name in apps {
        desktop.install(name, true);
    }
    for name in tools {
        desktop.install(name, false);
    }
    *desktop.host.flatpaks.borrow_mut() = Ok(Some(from_flathub(flatpaks)));
    desktop
}

/// The computer a setup comes from.
fn source() -> Desktop {
    computer("de_DE.UTF-8", "Europe/Berlin", &["gimp"], &["ripgrep"], &["org.gnome.Maps"])
}

/// The computer it is imported on.
fn target() -> Desktop {
    computer("en_US.UTF-8", "Asia/Kolkata", &["gimp"], &[], &[])
}

/// The setup of `desktop` as a folder, with what an export takes by default.
fn exported(desktop: &Desktop) -> PathBuf {
    let folder = desktop.path("repo");
    assert!(!desktop.setups(&Disk::default()).folder_set(&folder, Part::EXPORT.into()).unwrap());
    folder
}

fn outside() -> Apply {
    Apply { parts: Parts::Named([Part::Apps, Part::System].into()), ..Apply::default() }
}

fn json_of(value: &impl serde::Serialize) -> Value {
    serde_json::to_value(value).unwrap()
}

fn kept_steps(setups: &Setups<'_>) -> Value {
    json_of(&setups.keep().unwrap())
}

fn states(setups: &Setups<'_>, number: u64) -> Vec<(String, String)> {
    let steps = json_of(&setups.steps(Some(number)).unwrap())["steps"].clone();
    let text = |step: &Value, key: &str| step[key].as_str().unwrap().to_owned();
    steps.as_array().unwrap().iter().map(|step| (text(step, "id"), text(step, "state"))).collect()
}

fn pairs(list: &[(&str, &str)]) -> Vec<(String, String)> {
    list.iter().map(|&(id, state)| (id.to_owned(), state.to_owned())).collect()
}

fn system_changes(report: &Report) -> Value {
    json_of(&report.changes.iter().filter(|change| change.part == Part::System).collect::<Vec<_>>())
}

fn change(path: &str, old: &str, new: &str) -> Value {
    json!({ "part": "system", "owner": "system", "path": path, "old": old, "new": new })
}

fn refusal<T>(result: anyhow::Result<T>) -> &'static str {
    let error = result.map(drop).unwrap_err();
    error.downcast_ref::<andromeda_setup::Fail>().unwrap_or_else(|| panic!("no code: {error:#}")).code
}

#[test]
fn an_import_takes_apps_and_system_only_when_they_are_picked() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let disk = Disk::default();
    let setups = to.setups(&disk);

    let default = setups.apply(&folder, &Apply { dry_run: true, ..Apply::default() }).unwrap();
    assert_eq!(default.apps, None);
    assert_eq!(system_changes(&default), json!([]));
    assert!(!default.parts.contains_key(&Part::System) && !default.parts.contains_key(&Part::Apps));

    let report = setups.apply(&folder, &Apply { dry_run: true, ..outside() }).unwrap();
    let language = change("language", "en_US.UTF-8", "de_DE.UTF-8");
    let zone = change("timezone", "Asia/Kolkata", "Europe/Berlin");
    assert_eq!(system_changes(&report), json!([language, zone]));
    assert_eq!(
        json_of(&report.apps),
        json!({
            "aur": [],
            "flatpak": [{ "name": "org.gnome.Maps", "missing": true }],
            "repo": [{ "name": "gimp", "missing": false }],
            "tools": [{ "name": "ripgrep", "missing": true }],
        })
    );
    // Neither part ever starts the timed return.
    assert!(!report.timed, "{report:?}");
    assert_eq!(report.number, Some(1));
    assert!(to.numbers().is_empty(), "a dry run writes nothing");
}

#[test]
fn the_steps_start_after_keep_and_report_their_own_state() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let disk = Disk::default();
    let setups = to.setups(&disk);
    let report = setups.apply(&folder, &outside()).unwrap();
    assert_eq!((report.number, report.timed, to.state_of(1)), (Some(1), false, Some("switched".to_owned())));
    assert!(setups.list().unwrap()[0].pending);
    assert_eq!(refusal(setups.step(1, Id::Packages, Event::Run)), "not-kept");

    assert_eq!(
        kept_steps(&setups),
        json!({ "number": 1, "steps": [
            { "id": "language", "state": "waiting", "old": "en_US.UTF-8", "new": "de_DE.UTF-8" },
            { "id": "timezone", "state": "waiting", "old": "Asia/Kolkata", "new": "Europe/Berlin" },
            { "id": "packages", "state": "waiting", "names": ["ripgrep"] },
            { "id": "flatpak", "state": "waiting", "names": ["org.gnome.Maps"] },
        ]})
    );
    assert_eq!(refusal(setups.step(1, Id::ByHand, Event::Run)), "not-found");
    assert_eq!(refusal(setups.step(7, Id::Packages, Event::Run)), "not-found");
    assert_eq!(refusal(setups.step(1, Id::Packages, Event::Done)), "step-state");

    setups.step(1, Id::Packages, Event::Run).unwrap();
    let long = format!("error:\n\u{1b}[31m{}", "x".repeat(600));
    let failed = setups.step(1, Id::Packages, Event::Fail(long)).unwrap();
    let message = json_of(&failed)["steps"][2]["message"].as_str().unwrap().to_owned();
    // 500 characters of the message are kept; the two control characters are written out.
    assert_eq!(message, format!("error:\\n\\u{{1b}}[31m{}", "x".repeat(500 - 12)));
    assert!(failed.lines.contains(&"sudo pacman -Syu --needed ripgrep".to_owned()), "{:?}", failed.lines);

    for id in [Id::Language, Id::Timezone, Id::Flatpak] {
        setups.step(1, id, Event::Skip).unwrap();
    }
    assert!(setups.list().unwrap()[0].pending, "a failed step is not over");
    setups.step(1, Id::Packages, Event::Run).unwrap();
    setups.step(1, Id::Packages, Event::Done).unwrap();
    assert!(!setups.list().unwrap()[0].pending);
    assert_eq!(json_of(&setups.list().unwrap()[0]).get("pending"), None);
}

#[test]
fn an_import_over_an_import_skips_only_the_values_it_sets_itself() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let other = computer("de_DE.UTF-8", "Asia/Kolkata", &["zed"], &[], &[]);
    let second = exported(&other);
    let disk = Disk::default();
    let setups = to.setups(&disk);
    setups.apply(&folder, &outside()).unwrap();
    setups.keep().unwrap();
    setups.apply(&second, &outside()).unwrap();
    // Nothing is skipped before the new setup is kept.
    assert_eq!(states(&setups, 1)[0], ("language".to_owned(), "waiting".to_owned()));
    setups.keep().unwrap();
    assert_eq!(
        states(&setups, 1),
        pairs(&[("language", "skipped"), ("timezone", "waiting"), ("packages", "waiting"), ("flatpak", "waiting")])
    );
    assert_eq!(states(&setups, 2), pairs(&[("language", "waiting"), ("packages", "waiting")]));
    assert!(setups.list().unwrap().iter().all(|listed| listed.pending));
}

#[test]
fn a_restore_sets_back_what_ran_keeps_the_apps_and_ends_the_older_steps() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let disk = Disk::default();
    let setups = to.setups(&disk);
    setups.apply(&folder, &outside()).unwrap();
    setups.keep().unwrap();
    for id in [Id::Language, Id::Packages] {
        setups.step(1, id, Event::Run).unwrap();
        setups.step(1, id, Event::Done).unwrap();
    }
    to.write("root/etc/locale.conf", "LANG=de_DE.UTF-8\n");

    let report = setups.restore(1).unwrap();
    assert_eq!(report.number, Some(2));
    assert_eq!(system_changes(&report), json!([change("language", "de_DE.UTF-8", "en_US.UTF-8")]));
    assert_eq!(report.stays, BTreeSet::from(["ripgrep".to_owned()]));
    assert_eq!(states(&setups, 1)[1], ("timezone".to_owned(), "waiting".to_owned()));
    assert_eq!(
        kept_steps(&setups),
        json!({ "number": 2, "steps": [
            { "id": "language", "state": "waiting", "old": "de_DE.UTF-8", "new": "en_US.UTF-8" },
        ]})
    );
    assert_eq!(
        states(&setups, 1),
        pairs(&[("language", "done"), ("timezone", "skipped"), ("packages", "done"), ("flatpak", "skipped")])
    );
}

/// What a user does with a folder another computer wrote: choose it, import it, keep the import.
fn take(desktop: &Desktop, folder: &std::path::Path, options: &Apply) {
    let disk = Disk::default();
    let setups = desktop.setups(&disk);
    setups.folder_set(folder, Part::EXPORT.into()).unwrap();
    if setups.apply(folder, options).unwrap().number.is_some() {
        setups.keep().unwrap();
    }
}

fn write(desktop: &Desktop, force: bool) -> Wrote {
    desktop.setups(&Disk::default()).folder_write(force).unwrap()
}

/// The lists the folder holds: repo, tools, AUR and Flatpak.
fn listed(folder: &std::path::Path) -> [Vec<String>; 4] {
    let apps = held(folder).0;
    ["repo", "tools", "aur", "flatpak"].map(|list| {
        let names = apps.get(list).and_then(Value::as_array).into_iter().flatten();
        names.map(|name| name.as_str().unwrap().to_owned()).collect()
    })
}

fn names(lists: [&[&str]; 4]) -> [Vec<String>; 4] {
    lists.map(|list| list.iter().map(ToString::to_string).collect())
}

/// The first computer's folder, taken by a second one that has `zed` and nothing of the first one's but gimp.
fn shared() -> (Desktop, Desktop, PathBuf) {
    let from = source();
    let folder = exported(&from);
    let to = computer("en_US.UTF-8", "Asia/Kolkata", &["gimp", "zed"], &[], &[]);
    take(&to, &folder, &Apply::default());
    (from, to, folder)
}

#[test]
fn the_folder_keeps_the_apps_a_computer_never_had_and_drops_what_it_removes() {
    let (_from, to, folder) = shared();
    let all = names([&["gimp", "zed"], &["ripgrep"], &[], &["org.gnome.Maps"]]);
    assert_eq!(write(&to, false), Wrote::Written);
    assert_eq!(listed(&folder), all);
    assert_eq!(write(&to, false), Wrote::Same);

    to.install("ripgrep", false);
    *to.host.flatpaks.borrow_mut() = Ok(Some(from_flathub(&["org.gnome.Maps"])));
    assert_eq!(write(&to, false), Wrote::Same, "the folder lists them already");
    to.remove("ripgrep");
    *to.host.flatpaks.borrow_mut() = Ok(Some(String::new()));
    // Choosing the same folder again writes it, and forgets nothing of what was here.
    to.setups(&Disk::default()).folder_set(&folder, Part::EXPORT.into()).unwrap();
    assert_eq!(listed(&folder), names([&["gimp", "zed"], &[], &[], &[]]));
}

#[test]
fn an_app_removed_right_after_an_import_of_the_folder_leaves_it() {
    let (_from, to, folder) = shared();
    to.remove("gimp");
    assert_eq!(write(&to, false), Wrote::Written);
    assert_eq!(listed(&folder), names([&["zed"], &["ripgrep"], &[], &["org.gnome.Maps"]]));
}

#[test]
fn a_package_is_listed_once_and_one_that_became_a_dependency_stays() {
    let from = computer("en_US.UTF-8", "Asia/Kolkata", &["gimp", "zed"], &[], &[]);
    from.host.sync.borrow_mut().as_mut().unwrap().retain(|name| name != "zed");
    let folder = exported(&from);
    assert_eq!(listed(&folder), names([&["gimp"], &[], &["zed"], &[]]));
    let to = computer("en_US.UTF-8", "Asia/Kolkata", &["gimp", "zed"], &[], &[]);
    take(&to, &folder, &Apply::default());
    write(&to, false);
    assert_eq!(listed(&folder), names([&["gimp", "zed"], &[], &[], &[]]));

    // Now only another package's dependency, so no app of this computer, but still here.
    to.write("root/var/lib/pacman/local/gimp-1/desc", "%NAME%\ngimp\n\n%REASON%\n1\n\n");
    assert_eq!(write(&to, false), Wrote::Same);
    write(&to, false);
    assert_eq!(listed(&folder), names([&["gimp", "zed"], &[], &[], &[]]));
    to.remove("gimp");
    write(&to, false);
    assert_eq!(listed(&folder), names([&["zed"], &[], &[], &[]]));
}

#[test]
fn a_skipped_step_changes_nothing_and_keep_mine_writes_this_computers_apps_alone() {
    let from = source();
    let folder = exported(&from);
    let to = computer("en_US.UTF-8", "Asia/Kolkata", &["zed"], &[], &[]);
    take(&to, &folder, &outside());
    let disk = Disk::default();
    let setups = to.setups(&disk);
    setups.step(1, Id::Packages, Event::Skip).unwrap();
    write(&to, false);
    assert_eq!(listed(&folder), names([&["gimp", "zed"], &["ripgrep"], &[], &["org.gnome.Maps"]]));
    assert_eq!(write(&to, true), Wrote::Written);
    assert_eq!(listed(&folder), names([&["zed"], &[], &[], &[]]));
}

#[test]
fn a_list_that_cannot_be_read_stays_and_is_compared_again_once_it_can() {
    let (_from, to, folder) = shared();
    let maps = || Ok(Some(from_flathub(&["org.gnome.Maps"])));
    to.install("ripgrep", false);
    *to.host.flatpaks.borrow_mut() = maps();
    write(&to, false);
    let all = names([&["gimp", "zed"], &["ripgrep"], &[], &["org.gnome.Maps"]]);

    // Both are removed while neither can be seen.
    let sync = to.host.sync.replace(None);
    *to.host.flatpaks.borrow_mut() = Err(());
    to.remove("ripgrep");
    assert_eq!(write(&to, false), Wrote::Same);
    assert_eq!(listed(&folder), all);
    write(&to, true);
    assert_eq!(listed(&folder), all, "keep mine has no list of its own to write");

    to.host.sync.replace(sync);
    *to.host.flatpaks.borrow_mut() = Ok(Some(String::new()));
    write(&to, false);
    assert_eq!(listed(&folder), names([&["gimp", "zed"], &[], &[], &[]]));
}

#[test]
fn a_language_or_zone_that_cannot_be_read_keeps_the_one_in_the_folder() {
    let (_from, to, folder) = shared();
    let theirs = json!({ "language": "de_DE.UTF-8", "timezone": "Europe/Berlin" });
    assert_eq!(held(&folder).1, theirs);
    let conf = to.path("root/etc/locale.conf");
    std::fs::remove_file(&conf).unwrap();
    std::fs::create_dir(&conf).unwrap();
    let link = to.path("root/etc/localtime");
    std::fs::remove_file(&link).unwrap();
    std::os::unix::fs::symlink("/somewhere/else", link).unwrap();
    assert_eq!(write(&to, false), Wrote::Written);
    assert_eq!(held(&folder).1, theirs);
}

#[test]
fn a_stopped_write_forgets_neither_an_install_nor_a_removal() {
    let (_from, to, folder) = shared();
    write(&to, false);
    let start = to.dump();
    let shipped = std::fs::read(folder.join("setup.toml")).unwrap();
    let lock = std::fs::read(folder.join("setup.lock")).unwrap();
    let again = || {
        to.restore_dump(&start);
        std::fs::write(folder.join("setup.toml"), &shipped).unwrap();
        std::fs::write(folder.join("setup.lock"), &lock).unwrap();
    };
    // Stops a write before its k-th disk operation; false once it ran to its end.
    let stopped = |k: usize| {
        let at = std::cell::Cell::new(0);
        let disk = Disk::with_hook(move |_, _| {
            at.set(at.get() + 1);
            if at.get() > k { Err(std::io::Error::other("power cut")) } else { Ok(()) }
        });
        to.setups(&disk).folder_write(false).is_err()
    };
    for (app, install) in [("htop", true), ("zed", false)] {
        for k in 0.. {
            again();
            if install {
                to.install(app, false);
            } else {
                to.remove(app);
            }
            let cut = stopped(k);
            if install {
                // Removed again before any write got to the end.
                to.remove(app);
            }
            write(&to, false);
            let apps = listed(&folder).concat();
            assert!(!apps.contains(&app.to_owned()), "{app} stopped at {k}: {apps:?}");
            let others = ["gimp", "ripgrep", "org.gnome.Maps"];
            assert!(others.iter().all(|name| apps.contains(&(*name).to_owned())), "stopped at {k}: {apps:?}");
            to.install("zed", true);
            if !cut {
                break;
            }
        }
    }
}

#[test]
fn a_restore_with_nothing_to_set_back_skips_the_steps_that_wait() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let disk = Disk::default();
    let setups = to.setups(&disk);
    let apps = Apply { parts: Parts::Named([Part::Apps].into()), ..Apply::default() };
    setups.apply(&folder, &apps).unwrap();
    setups.keep().unwrap();
    setups.step(1, Id::Packages, Event::Run).unwrap();
    setups.step(1, Id::Packages, Event::Fail("no network".into())).unwrap();

    let report = setups.restore(1).unwrap();
    assert_eq!((report.number, report.skipped), (None, 2));
    assert_eq!(json_of(&report)["skipped"], 2);
    assert_eq!(states(&setups, 1), pairs(&[("packages", "skipped"), ("flatpak", "skipped")]));
    assert!(!setups.list().unwrap()[0].pending);
    assert_eq!(json_of(&setups.restore(1).unwrap()).get("skipped"), None);

    // A setup that still waits has its steps skipped the same way, so keeping it runs none.
    assert_eq!(setups.apply(&folder, &apps).unwrap().number, Some(2));
    assert_eq!(setups.restore(2).unwrap().skipped, 2);
    assert_eq!(kept_steps(&setups), json!({ "number": 2, "steps": [] }));
}

#[test]
fn a_restore_takes_no_step_back_from_a_setup_that_was_undone() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let disk = Disk::default();
    let setups = to.setups(&disk);
    setups.apply(&folder, &Apply { parts: Parts::Named([Part::Apps].into()), ..Apply::default() }).unwrap();
    setups.keep().unwrap();
    setups.apply(&folder, &Apply { parts: Parts::Named([Part::System].into()), ..Apply::default() }).unwrap();
    setups.undo(false, None).unwrap();
    // The user sets what the undone setup asked for by hand; that is not for a restore to take back.
    to.system("de_DE.UTF-8", "Europe/Berlin");
    let report = setups.restore(1).unwrap();
    assert_eq!((report.number, report.changes.len()), (None, 0), "{report:?}");
}

#[test]
fn check_counts_what_an_import_would_change_and_diff_adds_what_is_only_here() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let file = to.host.read(&folder, false).unwrap();
    to.install("htop", false);
    let against = |desktop: &Desktop, extra| {
        let mut comparison = compare(&desktop.scopes, &file, &file);
        compare::beyond(&desktop.host, &file, extra, &mut comparison).unwrap();
        json_of(&comparison)
    };
    let missing = |name: &str, list: &str| json!({ "owner": "apps", "path": name, "file": list, "here": null });
    let value =
        |path: &str, file: &str, here: &str| json!({ "owner": "system", "path": path, "file": file, "here": here });

    let checked = against(&to, false);
    assert_eq!(checked["parts"]["apps"], json!([missing("ripgrep", "tools"), missing("org.gnome.Maps", "flatpak")]));
    let language = value("language", "de_DE.UTF-8", "en_US.UTF-8");
    let zone = value("timezone", "Europe/Berlin", "Asia/Kolkata");
    assert_eq!(checked["parts"]["system"], json!([language, zone]));
    assert_eq!(checked.get("extra"), None);
    let shown = against(&to, true);
    assert_eq!(shown["parts"], checked["parts"]);
    assert_eq!(shown["extra"], json!({ "repo": [], "tools": ["htop"], "aur": [], "flatpak": [] }));

    let same = against(&from, false);
    assert_eq!((&same["parts"]["apps"], &same["parts"]["system"]), (&json!([]), &json!([])));
}

/// The apps and system of an export, and each name left out with its reason.
type Listed = (Value, Table, Vec<(String, Value)>);

fn read_lists(desktop: &Desktop, parts: &[Part]) -> anyhow::Result<Listed> {
    let mut inputs = Inputs::default();
    gather::outside(&desktop.host, &parts.iter().copied().collect(), &mut inputs)?;
    let left = inputs.left_out.iter().map(|item| (item.path.clone(), json_of(&item.reason))).collect();
    Ok((json_of(&inputs.apps), inputs.system, left))
}

fn unread(paths: &[&str]) -> Vec<(String, Value)> {
    paths.iter().map(|path| ((*path).to_owned(), json!("unreadable"))).collect()
}

fn lists(repo: &[&str], tools: &[&str], flatpak: &[&str]) -> Value {
    json!({ "repo": repo, "tools": tools, "aur": [], "flatpak": flatpak })
}

#[test]
fn an_export_leaves_out_the_list_it_cannot_read() {
    let desktop = source();
    let all = [Part::Apps, Part::System];
    let (apps, system, left) = read_lists(&desktop, &all).unwrap();
    assert_eq!(apps, lists(&["gimp"], &["ripgrep"], &["org.gnome.Maps"]));
    assert_eq!(system, toml::from_str::<Table>("language = 'de_DE.UTF-8'\ntimezone = 'Europe/Berlin'").unwrap());
    assert_eq!(left, []);
    let packages = unread(&["repo", "tools", "aur"]);
    let only_flatpak = lists(&[], &[], &["org.gnome.Maps"]);

    for sync in [None, Some(Vec::new())] {
        desktop.host.sync.replace(sync);
        let (apps, _, left) = read_lists(&desktop, &all).unwrap();
        assert_eq!((apps, left), (only_flatpak.clone(), packages.clone()));
        // Without the part nothing of it is read.
        let (apps, system, left) = read_lists(&desktop, &[Part::Look]).unwrap();
        assert_eq!((apps, system, left), (lists(&[], &[], &[]), Table::new(), Vec::new()));
    }

    let desktop = source();
    std::fs::remove_dir_all(desktop.path("root/var/lib/pacman/local")).unwrap();
    let (apps, _, left) = read_lists(&desktop, &all).unwrap();
    assert_eq!((apps, left), (only_flatpak, packages));

    for flatpaks in [Err(()), Ok(None)] {
        let desktop = source();
        *desktop.host.flatpaks.borrow_mut() = flatpaks;
        let (apps, _, left) = read_lists(&desktop, &all).unwrap();
        assert_eq!((apps, left), (lists(&["gimp"], &["ripgrep"], &[]), unread(&["flatpak"])));
    }
}

#[test]
fn an_export_names_an_unusable_app_and_refuses_too_many() {
    let desktop = source();
    let installed = |list: String| *desktop.host.flatpaks.borrow_mut() = Ok(Some(list));
    installed("org.gimp\tflathub\n".to_owned());
    let (apps, _, left) = read_lists(&desktop, &[Part::Apps]).unwrap();
    assert_eq!(apps, lists(&["gimp"], &["ripgrep"], &[]));
    assert_eq!(left, [("org.gimp".to_owned(), json!("unusable"))]);

    let many = |count: usize| from_flathub(&(0..count).map(|at| format!("a.b.c{at}")).collect::<Vec<_>>());
    installed(many(2000));
    assert!(read_lists(&desktop, &[Part::Apps]).is_ok());
    installed(many(2001));
    assert_eq!(refusal(read_lists(&desktop, &[Part::Apps])), "too-many-apps");
}

#[test]
fn a_strangers_lists_are_refused_and_unknown_values_left_out() {
    let (from, to) = (source(), target());
    let folder = exported(&from);
    let file = folder.join("setup.toml");
    let written = std::fs::read_to_string(&file).unwrap();
    for (found, hostile) in [
        ("\"ripgrep\"", "\"ripgrep; reboot\""),
        ("\"org.gnome.Maps\"", "\"--system\""),
        ("tools = ", "scripts = "),
        ("language = ", "shell = "),
        ("\"Europe/Berlin\"", "7"),
    ] {
        assert!(written.contains(found), "{written}");
        std::fs::write(&file, written.replace(found, hostile)).unwrap();
        assert_eq!(code(&folder), "bad-setup", "{hostile}");
    }

    let unknown = written.replace("de_DE.UTF-8", "xx_XX.UTF-8").replace("Europe/Berlin", "../../etc/shadow");
    std::fs::write(&file, unknown).unwrap();
    let disk = Disk::default();
    let report = to.setups(&disk).apply(&folder, &Apply { dry_run: true, ..outside() }).unwrap();
    assert_eq!(system_changes(&report), json!([]));
    assert_eq!(
        json_of(&report.left_out),
        json!([
            { "owner": "system", "path": "language", "reason": "unknown" },
            { "owner": "system", "path": "timezone", "reason": "unknown" },
        ])
    );
}

#[test]
fn the_kept_folder_follows_installs_and_watches_where_they_show() {
    let desktop = source();
    let disk = Disk::default();
    let folder = exported(&desktop);
    let setups = desktop.setups(&disk);
    let watch = setups.folder_status().unwrap().watch;
    for name in ["root/var/lib/pacman/local", "root/var/lib/flatpak/app", "home/.local/share/flatpak/app"] {
        assert!(watch.folders.contains(&desktop.path(name)), "{name}: {watch:?}");
    }
    for name in ["root/etc/locale.conf", "root/etc/localtime"] {
        assert!(watch.files.contains(&desktop.path(name)), "{name}: {watch:?}");
    }

    // An upgrade renames a package's folder and changes no list.
    let package = desktop.path("root/var/lib/pacman/local/gimp-1");
    std::fs::rename(&package, package.with_file_name("gimp-2")).unwrap();
    assert_eq!(setups.folder_write(false).unwrap(), Wrote::Same);
    desktop.install("zed", true);
    assert_eq!(setups.folder_write(false).unwrap(), Wrote::Written);
    let text = std::fs::read_to_string(folder.join("setup.toml")).unwrap();
    assert!(text.contains("\"zed\""), "{text}");

    setups.folder_set(&folder, Part::DEFAULT.into()).unwrap();
    let watch = setups.folder_status().unwrap().watch;
    assert!(!watch.folders.contains(&desktop.path("root/var/lib/pacman/local")), "{watch:?}");
    assert!(!watch.files.contains(&desktop.path("root/etc/localtime")), "{watch:?}");
}

fn held(folder: &std::path::Path) -> (Value, Value) {
    let text = std::fs::read_to_string(folder.join("setup.toml")).unwrap();
    let table: Table = toml::from_str(&text).unwrap();
    (json_of(&table.get("apps")), json_of(&table.get("system")))
}

#[test]
fn two_computers_on_one_folder_keep_each_others_apps_with_the_part_and_without_it() {
    let from = source();
    let folder = exported(&from);
    let theirs = held(&folder);
    let other = computer("en_US.UTF-8", "Asia/Kolkata", &["zed"], &[], &[]);
    let disk = Disk::default();
    let setups = other.setups(&disk);

    // Without the parts, a write of this computer leaves the lists and values as they are.
    assert!(setups.folder_set(&folder, Part::DEFAULT.into()).unwrap());
    setups.folder_take().unwrap();
    other.write("home/.config/andromeda/theme-overrides.toml", "accent = 'other'\n");
    assert_eq!(setups.folder_write(false).unwrap(), Wrote::Written);
    assert_eq!(held(&folder), theirs);

    // With them, this computer's apps join the folder's, and its language and time zone stand.
    assert!(!setups.folder_set(&folder, Part::EXPORT.into()).unwrap());
    let apps = json!({ "repo": ["gimp", "zed"], "tools": ["ripgrep"], "flatpak": ["org.gnome.Maps"] });
    assert_eq!(held(&folder), (apps, json!({ "language": "en_US.UTF-8", "timezone": "Asia/Kolkata" })));
}
