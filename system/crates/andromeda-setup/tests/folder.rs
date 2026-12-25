//! The folder kept up to date: two computers on one folder, a folder that cannot be read, and what is watched.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::disk::Disk;
use andromeda_setup::file::{self, Setup};
use andromeda_setup::filter::build;
use andromeda_setup::folder::Wrote;
use andromeda_setup::gather::{self, Pictures};
use andromeda_setup::plan::effective;
use andromeda_setup::switch::{Apply, Parts};
use andromeda_setup::{Fail, Part};
use common::desktop::{Desktop, two_setups};
use rustix::fs::inotify;
use std::cell::Cell;
use std::collections::{BTreeMap, BTreeSet};
use std::io;
use std::mem::MaybeUninit;
use std::path::{Path, PathBuf};
use std::rc::Rc;

fn set(desktop: &Desktop, folder: &Path, parts: &[Part]) -> bool {
    let parts = parts.iter().copied().collect();
    desktop.setups(&Disk::default()).folder_set(folder, parts).unwrap()
}

fn write(desktop: &Desktop, force: bool) -> Wrote {
    desktop.setups(&Disk::default()).folder_write(force).unwrap()
}

fn outside(desktop: &Desktop) -> Vec<String> {
    desktop.setups(&Disk::default()).folder_status().unwrap().outside
}

/// Everything the folder holds of `parts`, as an importer reads it.
fn held(desktop: &Desktop, folder: &Path, parts: &[Part]) -> BTreeMap<String, String> {
    let setup: Setup = common::read(folder).unwrap();
    let mut out = BTreeMap::new();
    for (owner, tree) in &effective(&setup.trees, &setup.lock) {
        for (path, (part, value)) in desktop.scopes.leaves(owner, tree) {
            if parts.contains(&part) {
                out.insert(format!("{owner} {path:?}"), value.to_string());
            }
        }
    }
    for (name, blob) in &setup.files {
        if desktop.scopes.file_part(name).is_some_and(|part| parts.contains(&part)) {
            out.insert(name.clone(), format!("{} {}", blob.sha256, blob.exec));
        }
    }
    if parts.contains(&Part::Machine) {
        out.extend(setup.head.screens.iter().map(|(role, name)| (format!("screen {role}"), name.clone())));
    }
    if parts.contains(&Part::Files) {
        out.insert("own".to_owned(), setup.head.own.join(","));
    }
    if parts.contains(&Part::Look) {
        for (name, blob) in setup.files.iter().filter(|(name, _)| name.starts_with("images/")) {
            out.insert(name.clone(), blob.sha256.clone());
        }
    }
    out
}

/// Refuses each disk operation of `run` once, with a full disk and with a full quota.
fn fill_the_disk(desktop: &Desktop, what: &str, run: impl Fn(&Disk) -> anyhow::Result<()>) {
    let start = desktop.dump();
    let count = Rc::new(Cell::new(0));
    let seen = Rc::clone(&count);
    run(&Disk::with_hook(move |_, _| {
        seen.set(seen.get() + 1);
        Ok(())
    }))
    .unwrap();
    let errors: [fn() -> io::Error; 2] = [|| io::ErrorKind::StorageFull.into(), || rustix::io::Errno::DQUOT.into()];
    for error in errors {
        let mut refused = 0;
        for k in 0..count.get() {
            desktop.restore_dump(&start);
            let at = Cell::new(0);
            let full = Disk::with_hook(move |_, _| {
                at.set(at.get() + 1);
                if at.get() == k + 1 { Err(error()) } else { Ok(()) }
            });
            // What is only cleared away afterwards may fail without failing the whole.
            if let Err(failed) = run(&full) {
                let fail = Fail::of(failed);
                assert_eq!(fail.code, "no-space", "{what} at {k}: {}", fail.message);
                refused += 1;
            }
        }
        assert!(refused > 0, "{what}");
    }
    desktop.restore_dump(&start);
}

#[test]
fn a_full_disk_says_no_space_in_every_write() {
    let desktop = Desktop::used();
    let (first, _) = two_setups(&desktop);
    let folder = desktop.path("home/Setup");
    fill_the_disk(&desktop, "apply", |disk| desktop.setups(disk).apply(&first, &Apply::default()).map(drop));
    fill_the_disk(&desktop, "folder set", |disk| {
        desktop.setups(disk).folder_set(&folder, Part::DEFAULT.into()).map(drop)
    });
    set(&desktop, &folder, &Part::DEFAULT);
    desktop.write("home/.config/andromeda/terminal.toml", "[text]\nsize = 20\n");
    fill_the_disk(&desktop, "folder write", |disk| desktop.setups(disk).folder_write(false).map(drop));
    let setup = file::read_whole(file::open(&folder).unwrap(), &desktop.scopes).unwrap();
    let export = desktop.path("home/export");
    fill_the_disk(&desktop, "export", |disk| file::write_folder_on(disk, &setup, &export, true, &[]).map(drop));
    // The single file is written without the double: a real full disk says the same.
    let written = std::fs::write("/dev/full", "x").map_err(|e| anyhow::Error::from(e).context("cannot write"));
    assert_eq!(Fail::of(written.unwrap_err()).code, "no-space");
    assert_eq!(Fail::of(io::Error::from(io::ErrorKind::PermissionDenied).into()).code, "failed");
}

/// Parts the second computer of these tests does not keep.
const THEIRS: [Part; 4] = [Part::Look, Part::Command, Part::Machine, Part::Files];
const OURS: [Part; 3] = [Part::Desktop, Part::Input, Part::App];

/// A rich desktop and a plain one, on one folder the first one wrote.
fn two() -> (Desktop, Desktop, tempfile::TempDir, PathBuf) {
    let (a, b) = (Desktop::rich(), Desktop::used());
    let shared = tempfile::tempdir().unwrap();
    let folder = shared.path().join("setup");
    assert!(!set(&a, &folder, &Part::ALL));
    (a, b, shared, folder)
}

#[test]
fn a_computer_that_keeps_fewer_parts_leaves_the_others_as_they_are() {
    let (a, b, _shared, folder) = two();
    let before = held(&a, &folder, &THEIRS);
    for named in ["foot -e htop", "spawn foot", "screen:built-in", "screen:other-1", "files/config/hooks/start.sh"] {
        assert!(before.iter().any(|(key, value)| key.contains(named) || value.contains(named)), "{named}: {before:#?}");
    }
    assert!(before.keys().any(|name| name.starts_with("images/")), "{before:#?}");

    b.write("home/.local/state/andromeda/shell/overrides.toml", "config_version = 1\n[dock]\nposition = 'right'\n");
    // The lists' entries as this computer would have them after an import: without commands and screens.
    b.write(
        "home/.config/andromeda/settings.toml",
        "[[workspace]]\nname = 'web'\n[[workspace]]\nname = 'mail'\n\
         [[window_rule]]\nmatch = { app_id = 'foot' }\ndefault_floating = true\n[[scratchpad]]\nname = 'notes'\n",
    );
    assert!(set(&b, &folder, &OURS), "the folder holds a setup");
    assert_eq!(write(&b, false), Wrote::Outside);
    assert_eq!(write(&b, true), Wrote::Written);
    assert_eq!(held(&a, &folder, &THEIRS), before);
    let head = common::read(&folder).unwrap().head;
    assert!(THEIRS.iter().chain(&OURS).all(|part| head.parts.contains(part)), "{:?}", head.parts);
    assert!(std::fs::read_to_string(folder.join("setup.toml")).unwrap().contains("position = \"right\""));
    assert_eq!(write(&b, false), Wrote::Same);

    // The first computer is offered no change of its screens and files.
    let parts = [Part::Machine, Part::Files].into();
    let options = Apply { parts: Parts::Named(parts), dry_run: true, ..Apply::default() };
    let report = a.setups(&Disk::default()).apply(&folder, &options).unwrap();
    assert!(report.changes.is_empty(), "{:#?}", report.changes);
}

#[test]
fn lists_keep_the_other_computers_settings_through_an_import_and_a_change() {
    let (a, b, _shared, folder) = two();
    let before = held(&a, &folder, &THEIRS);
    assert!(set(&b, &folder, &OURS));
    let parts = Parts::Named(OURS.into());
    b.setups(&Disk::default()).apply(&folder, &Apply { parts, ..Apply::default() }).unwrap();
    b.setups(&Disk::default()).keep().unwrap();
    assert_eq!(outside(&b), Vec::<String>::new());
    write(&b, false);
    assert_eq!(held(&a, &folder, &THEIRS), before, "after the import");

    // A workspace of its own: the lists differ now, and each entry is matched to theirs.
    let settings = "home/.config/andromeda/settings.toml";
    b.write(settings, "[[workspace]]\nname = 'web'\n[[workspace]]\nname = 'mail'\n[[workspace]]\nname = 'new'\n");
    assert_eq!(write(&b, false), Wrote::Written);
    let text = std::fs::read_to_string(folder.join("setup.toml")).unwrap();
    assert!(text.contains("name = \"new\""), "{text}");
    assert!(text.contains("output = \"screen:main\"") || text.contains("output = \"screen:built-in\""), "{text}");
    assert_eq!(held(&a, &folder, &THEIRS), before, "after a change of a list");
}

/// Each entry of a list in the folder.
fn entries(folder: &Path, list: &str) -> Vec<toml::Table> {
    let setup = common::read(folder).unwrap();
    let tree = effective(&setup.trees, &setup.lock).remove("compositor").unwrap();
    let list = tree.get(list).and_then(toml::Value::as_array).cloned().unwrap_or_default();
    list.into_iter().map(|entry| entry.as_table().unwrap().clone()).collect()
}

const RULES: &str = "
    [[workspace]]
    name = 'web'
    output = 'eDP-1'
    [[window_rule]]
    match = { app_id = 'foot' }
    default_floating = true
    default_output = 'HDMI-A-1'
    [[window_rule]]
    match = { app_id = 'foot' }
    default_maximize = true
    default_output = 'eDP-1'
    [[window_rule]]
    match = { app_id = 'mpv' }
    default_floating = true
    default_output = 'HDMI-A-1'
    [[scratchpad]]
    name = 'notes'
    spawn_when_empty = 'foot'
    [[scratchpad]]
    name = 'music'
    spawn_when_empty = 'mpv'
";

#[test]
fn a_carried_setting_stays_with_its_entry_and_goes_with_a_deleted_one() {
    let (a, b, _shared, folder) = two();
    let settings = "home/.config/andromeda/settings.toml";
    a.write(settings, RULES);
    assert_eq!(write(&a, false), Wrote::Written);
    let rules = entries(&folder, "window_rule");
    let (first, second) = (rules[0]["default_output"].clone(), rules[1]["default_output"].clone());
    assert_ne!(first, second);
    let output = entries(&folder, "workspace")[0]["output"].clone();

    // The other computer has the entries without commands and screens, changes some and deletes two.
    b.write(
        settings,
        "[[workspace]]\nname = 'web'\nlayout = { gap = 9 }\n\
         [[window_rule]]\nmatch = { app_id = 'foot' }\ndefault_floating = false\n\
         [[window_rule]]\nmatch = { app_id = 'foot' }\ndefault_maximize = false\n\
         [[scratchpad]]\nname = 'music'\nhide_when_empty = true\n",
    );
    assert!(set(&b, &folder, &OURS));
    assert_eq!(write(&b, true), Wrote::Written);

    let workspaces = entries(&folder, "workspace");
    assert_eq!((workspaces.len(), workspaces[0]["output"].clone()), (1, output), "{workspaces:?}");
    assert_eq!(workspaces[0]["layout"]["gap"].as_integer(), Some(9));
    let rules = entries(&folder, "window_rule");
    assert_eq!(rules.len(), 2, "a deleted rule came back or one appears twice: {rules:?}");
    assert_eq!((&rules[0]["default_output"], rules[0]["default_floating"].as_bool()), (&first, Some(false)));
    assert_eq!((&rules[1]["default_output"], rules[1]["default_maximize"].as_bool()), (&second, Some(false)));
    let scratchpads = entries(&folder, "scratchpad");
    assert_eq!(scratchpads.len(), 1, "{scratchpads:?}");
    assert_eq!(scratchpads[0]["spawn_when_empty"].as_str(), Some("mpv"));
    assert_eq!(scratchpads[0]["hide_when_empty"].as_bool(), Some(true));
    assert_eq!(write(&b, false), Wrote::Same);
}

#[test]
fn an_entry_whose_identity_is_carried_is_not_deleted() {
    let (a, b, _shared, folder) = two();
    a.write("home/.config/andromeda/settings.toml", RULES);
    assert_eq!(write(&a, false), Wrote::Written);
    let before = entries(&folder, "window_rule");

    // This computer keeps the screens of rules and not what the rules match, and has no rule of its own.
    assert!(set(&b, &folder, &[Part::Machine]));
    assert_eq!(write(&b, true), Wrote::Written);
    assert_eq!(entries(&folder, "window_rule"), before);
}

#[test]
fn an_unticked_part_leaves_the_folder_and_another_computer_puts_its_own_back() {
    let (a, b, _shared, folder) = two();
    let files = folder.join("files/home/tools/run.sh");
    assert!(files.exists());

    let kept: Vec<Part> = Part::ALL.into_iter().filter(|part| !matches!(part, Part::Look | Part::Files)).collect();
    assert!(!set(&a, &folder, &kept));
    let setup = common::read(&folder).unwrap();
    assert_eq!(setup.head.parts, kept.iter().copied().collect());
    assert!(setup.head.own.is_empty() && !files.exists(), "{:?}", setup.head.own);
    assert!(held(&a, &folder, &[Part::Look, Part::Files]).values().all(String::is_empty));

    // The second computer has a look and files of its own, and imports the folder that holds neither.
    let settings = "home/.config/andromeda/settings.toml";
    b.write(settings, "[appearance]\nborder_width = 7\n");
    b.write("home/stuff/b.txt", "b\n");
    b.setups(&Disk::default()).own_add(&b.path("home"), "stuff").unwrap();
    assert!(set(&b, &folder, &Part::ALL));
    b.setups(&Disk::default()).apply(&folder, &Apply::default()).unwrap();
    b.setups(&Disk::default()).keep().unwrap();
    let appearance = &b.effective().merged["compositor"]["appearance"];
    assert_eq!(appearance["border_width"].as_integer(), Some(7));
    assert_eq!(b.read("home/stuff/b.txt").unwrap(), "b\n");

    assert_eq!(write(&b, false), Wrote::Written);
    let head = common::read(&folder).unwrap().head;
    assert!(head.parts.contains(&Part::Look) && head.parts.contains(&Part::Files), "{:?}", head.parts);
    assert!(folder.join("files/home/stuff/b.txt").exists() && !files.exists());
    let document = || std::fs::read_to_string(folder.join("setup.toml")).unwrap();
    assert!(document().contains("border_width = 7"));

    // The first computer took its parts out once; what the second one put there stays.
    a.setups(&Disk::default()).folder_take().unwrap();
    a.write(settings, "[layout]\ngap = 31\n");
    assert_eq!(write(&a, false), Wrote::Written);
    assert!(document().contains("gap = 31") && document().contains("border_width = 7"));
    assert!(folder.join("files/home/stuff/b.txt").exists());
    assert_eq!(common::read(&folder).unwrap().head.parts, head.parts);
}

#[test]
fn an_unticked_part_is_taken_out_while_a_never_kept_one_is_carried() {
    let (_a, b, _shared, folder) = two();
    b.write("home/stuff/b.txt", "b\n");
    b.setups(&Disk::default()).own_add(&b.path("home"), "stuff").unwrap();
    assert!(set(&b, &folder, &[Part::Desktop, Part::Files]));
    assert_eq!(write(&b, true), Wrote::Written);
    let own = folder.join("files/home/stuff/b.txt");
    assert!(own.exists());

    assert!(!set(&b, &folder, &[Part::Desktop]));
    let parts = common::read(&folder).unwrap().head.parts;
    assert!(!own.exists() && !parts.contains(&Part::Files), "{parts:?}");
    assert!(parts.contains(&Part::Command) && parts.contains(&Part::Machine), "{parts:?}");
}

/// The code a write of the folder is refused with.
fn refused(desktop: &Desktop) -> &'static str {
    let error = desktop.setups(&Disk::default()).folder_write(false).unwrap_err();
    error.downcast_ref::<Fail>().unwrap().code
}

#[test]
fn what_a_newer_andromeda_wrote_is_not_written_over_when_it_cannot_all_be_read() {
    let desktop = Desktop::used();
    let folder = desktop.path("home/Setup");
    assert!(!set(&desktop, &folder, &Part::DEFAULT));
    let document = folder.join("setup.toml");
    let error = || desktop.setups(&Disk::default()).folder_status().unwrap().error.map(|problem| problem.code);
    let apply = || desktop.setups(&Disk::default()).apply(&folder, &Apply::default()).unwrap().number;
    // Its own folder imported once moves the settings into the layer; a second import changes nothing.
    assert!(apply().is_some());
    desktop.setups(&Disk::default()).keep().unwrap();
    write(&desktop, false);
    let text = std::fs::read_to_string(&document).unwrap();
    let newer = text.replace("andromeda v1", "andromeda v2");
    let unknown = "\n[compositor.of_a_later_day]\nthing = 1\n";
    // The same version: what it does not know is dropped.
    std::fs::write(&document, format!("{text}{unknown}")).unwrap();
    assert_eq!((apply(), error()), (None, None));
    assert_eq!(write(&desktop, false), Wrote::Written);

    // A newer one that left nothing unknown.
    std::fs::write(&document, &newer).unwrap();
    assert_eq!((apply(), error()), (None, None));
    assert_eq!(write(&desktop, false), Wrote::Written);

    // A newer one with something unknown: refused, whether it was imported here or not.
    let theirs = format!("{newer}{unknown}");
    std::fs::write(&document, &theirs).unwrap();
    assert_eq!((refused(&desktop), error()), ("newer-format", Some("newer-format")));
    assert_eq!(apply(), None);
    assert_eq!((refused(&desktop), error()), ("newer-format", Some("newer-format")));
    assert_eq!(std::fs::read_to_string(&document).unwrap(), theirs);
    assert_eq!(write(&desktop, true), Wrote::Written);
    assert!(!std::fs::read_to_string(&document).unwrap().contains("of_a_later_day"));
}

#[test]
fn an_import_that_changes_nothing_takes_the_folder_unless_a_waiting_setup_still_decides() {
    let (_a, b, _shared, folder) = two();
    assert!(set(&b, &folder, &OURS));
    let apply = || b.setups(&Disk::default()).apply(&folder, &Apply::default()).unwrap().number;

    assert!(apply().is_some());
    assert_eq!(apply(), None);
    b.setups(&Disk::default()).undo(false, None).unwrap();
    assert!(!outside(&b).is_empty(), "the undone import was taken");

    assert!(apply().is_some());
    assert_eq!(apply(), None);
    b.setups(&Disk::default()).keep().unwrap();
    assert_eq!(outside(&b), Vec::<String>::new());

    let document = folder.join("setup.toml");
    let text = std::fs::read_to_string(&document).unwrap();
    std::fs::write(&document, format!("{text}# pulled\n")).unwrap();
    assert!(!outside(&b).is_empty());
    assert_eq!(apply(), None);
    assert_eq!(outside(&b), Vec::<String>::new());
}

#[test]
fn only_force_writes_over_a_folder_that_cannot_be_read() {
    let (_a, b, _shared, folder) = two();
    assert!(set(&b, &folder, &OURS));
    std::fs::write(folder.join("setup.lock"), "<<<<<<< ours\n").unwrap();
    let broken = std::fs::read(folder.join("setup.toml")).unwrap();
    assert_eq!(write(&b, false), Wrote::Outside);
    assert_eq!(std::fs::read(folder.join("setup.toml")).unwrap(), broken);

    assert_eq!(write(&b, true), Wrote::Written);
    let setup = common::read(&folder).unwrap();
    assert_eq!(setup.head.parts, BTreeSet::from(OURS));
    assert!(!std::fs::read_to_string(folder.join("setup.toml")).unwrap().contains("spawn foot"));
}

#[test]
fn a_folder_that_holds_what_would_be_written_is_taken_as_ours() {
    let desktop = Desktop::used();
    let folder = desktop.path("home/Setup");
    assert!(!set(&desktop, &folder, &Part::DEFAULT));
    desktop.setups(&Disk::default()).folder_off().unwrap();
    assert!(set(&desktop, &folder, &Part::DEFAULT));
    assert!(!outside(&desktop).is_empty());

    desktop.host.clock.set(desktop.host.clock.get() + 3600);
    let text = std::fs::read(folder.join("setup.toml")).unwrap();
    assert_eq!(write(&desktop, false), Wrote::Same);
    assert_eq!(outside(&desktop), Vec::<String>::new());
    assert_eq!(std::fs::read(folder.join("setup.toml")).unwrap(), text);
}

/// Every folder below `root` and `root` itself, links not followed.
fn all_folders(root: &Path, out: &mut Vec<PathBuf>) {
    out.push(root.to_owned());
    for entry in std::fs::read_dir(root).unwrap() {
        let entry = entry.unwrap();
        if entry.file_type().unwrap().is_dir() {
            all_folders(&entry.path(), out);
        }
    }
}

/// The files below `root` that are opened while `run` runs, as the kernel saw them.
fn opened(root: &Path, run: impl FnOnce()) -> BTreeSet<PathBuf> {
    let mut folders = Vec::new();
    all_folders(root, &mut folders);
    let events = inotify::init(inotify::CreateFlags::NONBLOCK | inotify::CreateFlags::CLOEXEC).unwrap();
    let watches: BTreeMap<i32, PathBuf> = folders
        .into_iter()
        .map(|folder| (inotify::add_watch(&events, &folder, inotify::WatchFlags::OPEN).unwrap(), folder))
        .collect();
    run();
    let mut buffer = [MaybeUninit::uninit(); 4096];
    let mut reader = inotify::Reader::new(&events, &mut buffer);
    let mut out = BTreeSet::new();
    while let Ok(event) = reader.next() {
        assert!(!event.events().contains(inotify::ReadFlags::QUEUE_OVERFLOW));
        if event.events().contains(inotify::ReadFlags::ISDIR) {
            continue;
        }
        if let (Some(folder), Some(name)) = (watches.get(&event.wd()), event.file_name()) {
            out.insert(folder.join(name.to_str().unwrap()));
        }
    }
    out
}

#[test]
fn the_watch_list_covers_every_file_an_export_opens() {
    let desktop = Desktop::rich();
    let extra = "home/dotfiles/extra.toml";
    desktop.write("home/.config/andromeda/config.toml", "[include]\nfiles = ['~/dotfiles/extra.toml']\n");
    desktop.write(extra, "include.files = ['more', 'not-there.toml']\n[layout]\ngap = 3\n");
    desktop.write("home/dotfiles/more/one.toml", "[layout]\ngap = 3\n");
    desktop.write("home/.local/share/andromeda/themes/mine/parts/deep/colors.toml", "a = 1\n");
    desktop.write("home/.local/share/andromeda/themes/.hidden/skip.toml", "a = 1\n");
    desktop.write("home/.local/share/andromeda/settings-defaults/editor.toml", "[text]\nsize = 9\n");
    desktop.write("home/tools/bin/more.sh", "true\n");
    desktop.write("home/tools/.git/config", "x\n");
    desktop.write("home/notes.txt", "n\n");
    desktop.setups(&Disk::default()).own_add(&desktop.path("home"), "notes.txt").unwrap();
    let folder = desktop.path("home/Setup");
    assert!(!set(&desktop, &folder, &Part::ALL));
    let status = desktop.setups(&Disk::default()).folder_status().unwrap();
    let watch = status.watch;
    let covered = |path: &Path| watch.files.contains(path) || watch.folders.contains(path.parent().unwrap());

    let parts: BTreeSet<Part> = Part::ALL.into();
    let owners = desktop.effective();
    let seen = opened(desktop.dir.path(), || {
        let disk = Disk::default();
        let inputs = gather::inputs(&owners, &desktop.dirs, &desktop.scopes, &disk, &parts, Some(&folder)).unwrap();
        let options = andromeda_setup::filter::Options { parts: parts.clone(), name: "s".to_owned(), created: None };
        build(&desktop.scopes, &inputs, &options, &mut Pictures::new(&desktop.dirs.home));
    });
    for name in ["home/wall.png", "home/tools/bin/more.sh", "home/notes.txt"] {
        assert!(seen.contains(&desktop.path(name)), "{name} was not opened: {seen:#?}");
    }
    assert!(seen.iter().any(|path| path.ends_with("parts/deep/colors.toml")), "{seen:#?}");
    let missed: Vec<&PathBuf> = seen.iter().filter(|path| !covered(path)).collect();
    assert!(missed.is_empty(), "opened and not watched: {missed:#?}");

    // Also what is not there yet, what the owners read and what says which setup is in use.
    for name in [
        extra,
        "home/dotfiles/not-there.toml",
        "home/.config/andromeda/settings.toml",
        "home/.config/andromeda/player.toml",
        "home/.local/state/andromeda/setups/current",
        "home/.local/state/andromeda/setups/folder.json",
        "home/.local/state/andromeda/setups/own-files.json",
        "home/Setup/setup.toml",
        "home/Setup/setup.lock",
    ] {
        assert!(covered(&desktop.path(name)), "{name}: {watch:#?}");
    }
    for name in ["home/dotfiles/more", "home/.config/andromeda/shell", "home/.local/share/andromeda/sound/speakers"] {
        assert!(watch.folders.contains(&desktop.path(name)), "{name}: {watch:#?}");
    }
    assert!(!watch.folders.iter().any(|path| path.ends_with(".git") || path.ends_with(".hidden")), "{watch:#?}");
}

#[test]
fn a_watch_list_of_many_folders_keeps_the_upper_ones() {
    let desktop = Desktop::used();
    for at in 0..600 {
        desktop.write(&format!("home/many/{at:03}/below/file"), "x\n");
    }
    desktop.setups(&Disk::default()).own_add(&desktop.path("home"), "many").unwrap();
    assert!(!set(&desktop, &desktop.path("home/Setup"), &[Part::Files]));
    let watch = desktop.setups(&Disk::default()).folder_status().unwrap().watch;
    let below = |end: &str| watch.folders.iter().filter(|path| path.ends_with(end)).count();
    // The list itself, its 600 folders and 399 of the next ones; the shell's settings folder comes on top.
    assert_eq!((watch.folders.len(), below("below")), (1001, 399), "{}", watch.folders.len());
    assert!(watch.folders.contains(&desktop.path("home/many/599")));
}
