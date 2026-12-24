//! The apps, language and time zone of a setup, from one computer to another: what an export lists, what an import
//! and a restore leave to do, and what the kept folder holds of them.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::Part;
use andromeda_setup::disk::Disk;
use andromeda_setup::filter::Inputs;
use andromeda_setup::folder::Wrote;
use andromeda_setup::gather;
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
fn two_computers_on_one_folder_keep_each_others_apps_until_they_keep_that_part() {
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

    // With them, this computer's stand.
    assert!(!setups.folder_set(&folder, Part::EXPORT.into()).unwrap());
    assert_eq!(
        held(&folder),
        (json!({ "repo": ["zed"] }), json!({ "language": "en_US.UTF-8", "timezone": "Asia/Kolkata" }))
    );
}
