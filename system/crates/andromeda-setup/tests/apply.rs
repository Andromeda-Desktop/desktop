//! What an import does to a desktop: which values it takes, what stays, when it goes back and what it refuses.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::disk::Disk;
use andromeda_setup::file::{self, Setup};
use andromeda_setup::filter::{Inputs, RawFile};
use andromeda_setup::switch::{Apply, Parts, Report};
use andromeda_setup::{Fail, Part, Reason};
use common::desktop::{Desktop, HAND, export, options, own_setup, two_setups, with_own_files};
use common::{chosen, table, trees};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use toml::{Table, Value};

fn disk() -> Disk {
    Disk::default()
}

fn apply(desktop: &Desktop, path: &Path, apply: &Apply) -> anyhow::Result<Report> {
    desktop.setups(&disk()).apply(path, apply)
}

fn applied(desktop: &Desktop, path: &Path) -> Report {
    apply(desktop, path, &options(false)).unwrap()
}

fn code<T>(result: anyhow::Result<T>) -> &'static str {
    let error = result.err().expect("it was not refused");
    error.downcast_ref::<Fail>().unwrap_or_else(|| panic!("no code: {error:#}")).code
}

fn value(tree: &Table, path: &[&str]) -> Option<Value> {
    let (first, rest) = path.split_first()?;
    let found = tree.get(*first)?;
    if rest.is_empty() { Some(found.clone()) } else { value(found.as_table()?, rest) }
}

/// What `owner` says is in effect at the dotted `path`.
fn effective(desktop: &Desktop, owner: &str, path: &str) -> Option<String> {
    let owners = desktop.effective();
    let path: Vec<&str> = path.split('.').collect();
    value(&owners.merged[owner], &path).map(|value| match value {
        Value::String(text) => text,
        other => other.to_string(),
    })
}

/// A setup of the compositor and the shell with these settings, every part exported.
fn setup(desktop: &Desktop, name: &str, compositor: &str, shell: &str) -> PathBuf {
    let inputs = chosen(&[("compositor", table(compositor)), ("shell", table(shell))]);
    export(desktop, name, &inputs, &Part::ALL, "pixels")
}

/// A setup edited after its export: what a stranger can put into a file.
fn forged(desktop: &Desktop, compositor: &str, shell: &str) -> PathBuf {
    let inputs = chosen(&[("compositor", table("layout.gap = 2")), ("shell", table("dock.position = 'top'"))]);
    let (mut setup, _): (Setup, _) = common::built(&desktop.path("home"), &inputs, common::all());
    setup.trees = trees(&[("compositor", table(compositor)), ("shell", table(shell))]);
    let path = desktop.path("forged.andromeda-setup");
    file::write_tar(&setup, &path, true).unwrap();
    path
}

fn reason(report: &Report, path: &str) -> Option<Reason> {
    report.left_out.iter().find(|item| item.path == path).map(|item| item.reason)
}

#[test]
fn a_command_shortcut_stays_unless_the_setup_uses_its_keys() {
    let desktop = Desktop::used();
    desktop.write(
        "home/.config/andromeda/settings.toml",
        "[keybinds]\n'Mod+t' = 'spawn foot'\n'Mod+y' = 'spawn yazi'\n'Mod+u' = 'maximize'\n",
    );
    let path = setup(&desktop, "s", "keybinds.'Mod+t' = 'close'\n", "");
    let report = applied(&desktop, &path);
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+t").as_deref(), Some("close"));
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+y").as_deref(), Some("spawn yazi"));
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+u"), None);
    assert!(report.changes.iter().any(|change| change.path == "keybinds.Mod+t"), "{:?}", report.changes);
}

#[test]
fn parts_that_are_not_chosen_stay() {
    let desktop = Desktop::used();
    let (a, b) = two_setups(&desktop);
    applied(&desktop, &a);
    desktop.setups(&disk()).keep().unwrap();
    let only_desktop = Apply { parts: Parts::Named([Part::Desktop].into()), ..Apply::default() };
    apply(&desktop, &b, &only_desktop).unwrap();
    assert_eq!(effective(&desktop, "shell", "dock.position").as_deref(), Some("right"));
    assert_eq!(effective(&desktop, "compositor", "layout.gap").as_deref(), Some("9"));
    // Look and input come from the layer of the earlier setup, the screen scale from this computer.
    assert_eq!(effective(&desktop, "compositor", "appearance.corner_radius").as_deref(), Some("12"));
    assert_eq!(effective(&desktop, "compositor", "input.keyboard.layout").as_deref(), Some("de"));
    assert_eq!(effective(&desktop, "compositor", "output.eDP-1.scale").as_deref(), Some("1.5"));
}

#[test]
fn a_changed_default_comes_back() {
    let desktop = Desktop::used();
    let mut inputs = chosen(&[("compositor", table("appearance.corner_radius = 2")), ("shell", Table::new())]);
    inputs.full = trees(&[
        ("compositor", table("appearance.corner_radius = 2\nlayout.gap = 5\nappearance.border_width = 1")),
        // The same list as here; an export without commands leaves its empty command out.
        ("shell", table("shell.session.actions = [{ action = 'lock', command = '', enabled = true }]")),
    ]);
    let path = export(&desktop, "s", &inputs, &Part::DEFAULT, "pixels");
    let report = applied(&desktop, &path);
    let layer = desktop.read("home/.local/state/andromeda/setups/current/shell.toml").unwrap();
    assert!(!layer.contains("actions"), "an unchanged default was pinned: {layer}");
    // The other computer's default gap differs from this one's, so it is set; the equal border width is not, and
    // the own choice of both goes.
    assert_eq!(effective(&desktop, "compositor", "layout.gap").as_deref(), Some("5"));
    assert_eq!(effective(&desktop, "compositor", "appearance.border_width"), None);
    assert_eq!(report.parts[&Part::Desktop].defaults, 1);
}

#[test]
fn values_a_stranger_put_in_are_left_out() {
    let desktop = Desktop::used();
    let path = forged(
        &desktop,
        "keybinds.'Mod+z' = 'spawn rm -r x'\nkeybinds.'Mod+x' = 'close'\nenvironment.LD_PRELOAD = '/x.so'\n\
         layout.gap = 2\n",
        "wallpaper.default.path = 'setup:images/../x'\ndock.position = 'top'\n\
         templates.enable_community_templates = true\n",
    );
    let report = applied(&desktop, &path);
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+z"), None);
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+x").as_deref(), Some("close"));
    assert_eq!(effective(&desktop, "compositor", "environment.LD_PRELOAD"), None);
    assert_eq!(effective(&desktop, "shell", "wallpaper.default.path"), None);
    assert_eq!(effective(&desktop, "shell", "dock.position").as_deref(), Some("top"));
    assert_eq!(reason(&report, "keybinds.Mod+z"), Some(Reason::Command));
    assert_eq!(reason(&report, "wallpaper.default"), Some(Reason::Unreadable));
}

#[test]
fn single_commands_are_taken_one_by_one() {
    let desktop = Desktop::used();
    let path = setup(
        &desktop,
        "s",
        "keybinds.'Mod+t' = 'spawn foot'\nkeybinds.'Mod+y' = 'spawn yazi'\n",
        "hooks.started = 'notify-send hello'\n",
    );
    let one = Apply { commands: [("compositor".to_owned(), "keybinds.Mod+t".to_owned())].into(), ..options(false) };
    let report = apply(&desktop, &path, &one).unwrap();
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+t").as_deref(), Some("spawn foot"));
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+y"), None);
    assert_eq!(effective(&desktop, "shell", "hooks.started"), None);
    let listed: Vec<_> = report.commands.iter().map(|c| (c.path.as_str(), c.text.as_str(), c.taken)).collect();
    assert_eq!(
        listed,
        [
            ("keybinds.Mod+t", "spawn foot", true),
            ("keybinds.Mod+y", "spawn yazi", false),
            ("hooks.started", "notify-send hello", false),
        ]
    );
    assert_eq!(reason(&report, "keybinds.Mod+t"), None);
    assert_eq!(reason(&report, "keybinds.Mod+y"), Some(Reason::Command));
    let unknown = Apply { commands: [("compositor".to_owned(), "layout.gap".to_owned())].into(), ..options(false) };
    assert_eq!(code(apply(&desktop, &path, &unknown)), "usage");
}

#[test]
fn a_second_apply_changes_nothing() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    applied(&desktop, &a);
    let after = desktop.snapshot();
    let folders = desktop.numbers();
    let report = applied(&desktop, &a);
    assert_eq!(report.number, None);
    assert!(report.changes.is_empty(), "{:?}", report.changes);
    assert_eq!(desktop.snapshot(), after);
    assert_eq!(desktop.numbers(), folders);
}

#[test]
fn a_dry_run_reports_and_writes_only_the_pictures() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    let before = desktop.snapshot();
    let pictures = desktop.path("sheet");
    std::fs::create_dir(&pictures).unwrap();
    let dry = Apply { dry_run: true, pictures: Some(pictures.clone()), ..options(false) };
    let report = apply(&desktop, &a, &dry).unwrap();
    assert_eq!(report.number, Some(1));
    assert!(report.timed);
    assert!(report.parts[&Part::Look].changes > 0);
    assert!(report.changes.iter().any(|change| change.path == "wallpaper.default"), "{:?}", report.changes);
    assert!(report.not_applied.is_empty(), "{:?}", report.not_applied);
    assert_eq!(report.setup.as_ref().unwrap().name, "My setup");
    assert_eq!(desktop.snapshot(), before);
    assert!(desktop.numbers().is_empty());
    assert!(desktop.read("home/.local/state/andromeda/setups/images").is_none());
    assert_eq!(desktop.host.timers.borrow().len(), 0);
    let named = report.pictures.unwrap();
    let name = &named["shell:wallpaper.default"];
    assert_eq!(std::fs::read_dir(&pictures).unwrap().count(), 1);
    assert!(pictures.join(name).is_file());
    assert_eq!(code(apply(&desktop, &a, &dry)), "usage");
}

#[test]
fn a_setup_that_can_lock_out_goes_back_unless_kept() {
    let desktop = Desktop::used();
    let (a, b) = two_setups(&desktop);
    let before = desktop.snapshot();
    let report = applied(&desktop, &a);
    assert!(report.timed);
    assert_eq!(Vec::from_iter(desktop.host.timers.borrow().iter().copied()), Vec::from_iter(report.number));
    desktop.setups(&disk()).recover().unwrap();
    assert_eq!(desktop.state_of(1).as_deref(), Some("switched"));
    desktop.host.clock.set(desktop.host.clock.get() + 30);
    desktop.setups(&disk()).recover().unwrap();
    assert_eq!(desktop.snapshot(), before);
    assert_eq!(desktop.host.timers.borrow().len(), 0);

    // Look and desktop alone cannot lock anyone out.
    let report = applied(&desktop, &b);
    assert!(!report.timed);
    assert_eq!(desktop.host.timers.borrow().len(), 0);
}

#[test]
fn the_timer_of_an_older_setup_does_nothing() {
    let desktop = Desktop::used();
    let (a, b) = two_setups(&desktop);
    applied(&desktop, &a);
    applied(&desktop, &b);
    let after = desktop.snapshot();
    let undone = desktop.setups(&disk()).undo(false, Some(1)).unwrap();
    assert_eq!(undone.number, None);
    assert_eq!(desktop.snapshot(), after);
}

#[test]
fn without_a_timer_nothing_changes_unless_no_return_is_asked() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    desktop.host.timer_fails.set(true);
    let before = desktop.snapshot();
    assert_eq!(code(apply(&desktop, &a, &options(false))), "no-timer");
    assert_eq!(desktop.snapshot(), before);
    let report = apply(&desktop, &a, &Apply { no_return: true, ..options(false) }).unwrap();
    assert!(!report.timed);
    assert_eq!(desktop.state_of(report.number.unwrap()).as_deref(), Some("switched"));
}

#[test]
fn a_refused_import_leaves_the_waiting_one_waiting() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    applied(&desktop, &a);
    let waiting = desktop.snapshot();
    let other = setup(&desktop, "other", "input.keyboard.layout = 'fr'", "");
    desktop.host.timer_fails.set(true);
    assert_eq!(code(apply(&desktop, &other, &options(false))), "no-timer");
    assert_eq!(desktop.snapshot(), waiting);
    assert_eq!(desktop.state_of(1).as_deref(), Some("switched"));
    assert_eq!(*desktop.host.timers.borrow(), BTreeSet::from([1]));
}

#[test]
fn a_timer_left_under_the_same_number_does_not_block_the_next_one() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    desktop.host.timers.borrow_mut().insert(1);
    assert!(applied(&desktop, &a).timed);
    assert_eq!(*desktop.host.timers.borrow(), BTreeSet::from([1]));
}

#[test]
fn a_path_into_another_home_is_left_out_unless_it_exists() {
    let desktop = Desktop::used();
    let other = "/home/nobody-andromeda";
    // The home of whoever runs the test: a path into a home that is here.
    let here = std::env::var("HOME").ok().filter(|home| home.starts_with("/home/") || home == "/root");
    let existing = here.map(|home| format!("{home}/."));
    let kept = existing.clone().unwrap_or_else(|| "/usr".to_owned());
    let compositor = format!("layout.gap = 2\nkeybinds.'Mod+c' = 'spawn {other}/bin/run'");
    let shell = format!("wallpaper.directory = '{other}/walls'\nwallpaper.directory_dark = '{kept}'\n");
    let mut inputs = chosen(&[("compositor", table(&compositor)), ("shell", table(&shell))]);
    let theme = format!(
        "name = 'x'\ndir = '{other}/x'\npage = 'file:///home/nobody%2Dandromeda/a%20b'\nroot = '/root/nobody/x'\n\
         kept = '{kept}'\n"
    );
    inputs.files = vec![RawFile { name: "files/data/themes/x/theme.toml".to_owned(), bytes: theme.into_bytes() }];
    let path =
        export(&desktop, "s", &inputs, &Part::DEFAULT.into_iter().chain([Part::Command]).collect::<Vec<_>>(), "x");
    let report = applied(&desktop, &path);
    let file = "files/data/themes/x/theme.toml";
    for left in ["wallpaper.directory", &format!("{file}#dir"), &format!("{file}#page"), &format!("{file}#root")] {
        assert_eq!(reason(&report, left), Some(Reason::Home), "{left}: {:?}", report.left_out);
    }
    assert_eq!(effective(&desktop, "shell", "wallpaper.directory"), None);
    assert_eq!(effective(&desktop, "shell", "wallpaper.directory_dark"), Some(kept.clone()));
    let written = desktop.read("home/.local/share/andromeda/themes/x/theme.toml").unwrap();
    assert!(written.contains(&kept) && !written.contains("nobody"), "{written}");
    // A command is shown as written.
    assert!(report.commands.iter().any(|unit| unit.text == format!("spawn {other}/bin/run")), "{:?}", report.commands);
}

#[test]
fn a_shortcut_is_the_same_however_it_is_spelled() {
    let desktop = Desktop::used();
    desktop.write(HAND[0], "[keybinds]\n'Mod+T' = 'close'\n");
    let settings = "home/.config/andromeda/settings.toml";
    desktop.write(settings, "[keybinds]\n'Mod+t' = 'maximize'\n'mod+shift+y' = 'close'\n");
    let before = desktop.snapshot();
    let path = setup(
        &desktop,
        "s",
        "keybinds.'Mod+Shift+Y' = 'maximize'\nkeybinds.'Mod+U' = 'close'\nkeybinds.'mod+u' = 'maximize'",
        "",
    );
    applied(&desktop, &path);
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+t"), None, "a shortcut the setup lacks came back");
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+Shift+y").as_deref(), Some("maximize"));
    // Of two spellings in the file the last wins.
    assert_eq!(effective(&desktop, "compositor", "keybinds.Mod+u").as_deref(), Some("maximize"));
    let own = desktop.read(settings).unwrap_or_default().to_lowercase();
    assert!(!own.contains("mod+t") && !own.contains("mod+shift+y"), "{own}");
    desktop.setups(&disk()).undo(false, None).unwrap();
    assert_eq!(desktop.snapshot(), before);
}

#[test]
fn only_two_failures_close_together_undo() {
    let desktop = Desktop::used();
    // A setup without a deadline, so that only the failures can undo it.
    let (_, b) = two_setups(&desktop);
    let before = desktop.snapshot();
    applied(&desktop, &b);
    let disk = disk();
    let setups = desktop.setups(&disk);
    let fail_after = |seconds| {
        desktop.host.clock.set(desktop.host.clock.get() + seconds);
        setups.session_end("exit-code").unwrap()
    };
    assert_eq!(setups.session_end("success").unwrap(), None);
    assert_eq!(fail_after(0), None);
    assert_eq!(fail_after(301), None);
    assert_eq!(fail_after(10), Some(1));
    assert_eq!(desktop.snapshot(), before);
}

#[test]
fn a_file_written_while_planning_is_planned_again() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    let write = |gap: u32| format!("[layout]\ngap = {gap}\n[input.mouse]\naccel_speed = 0.{gap}\n");
    *desktop.host.writes_under_us.borrow_mut() = vec![write(3)];
    applied(&desktop, &a);
    assert_eq!(effective(&desktop, "compositor", "appearance.corner_radius").as_deref(), Some("12"));
    desktop.setups(&disk()).undo(false, None).unwrap();
    assert_eq!(desktop.read("home/.config/andromeda/settings.toml"), Some(write(3)));

    *desktop.host.writes_under_us.borrow_mut() = (1..20).map(write).collect();
    let before = desktop.numbers();
    assert_eq!(code(apply(&desktop, &a, &options(false))), "busy");
    assert_eq!(desktop.numbers(), before);
    assert_eq!(desktop.host.timers.borrow().len(), 0);
}

#[test]
fn refusals_leave_the_desktop_as_it_was() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    let before = desktop.snapshot();

    desktop.host.free.set(1000);
    assert_eq!(code(apply(&desktop, &a, &options(false))), "no-space");
    desktop.host.free.set(u64::MAX);

    let own = desktop.path("home/.config/andromeda/settings.toml");
    let mode = |mode| std::fs::set_permissions(&own, std::os::unix::fs::PermissionsExt::from_mode(mode)).unwrap();
    mode(0o444);
    assert_eq!(code(apply(&desktop, &a, &options(false))), "managed");
    mode(0o644);

    desktop.write("home/.config/andromeda/terminal.toml", "not toml [");
    assert_eq!(code(apply(&desktop, &a, &options(false))), "own-file");
    desktop.write("home/.config/andromeda/terminal.toml", "[text]\nsize = 11\n");

    assert_eq!(desktop.snapshot(), before);
    assert!(desktop.numbers().is_empty());
}

#[test]
fn undo_keeps_later_changes_only_when_asked() {
    for keep_changes in [false, true] {
        let desktop = Desktop::used();
        let (a, _) = two_setups(&desktop);
        applied(&desktop, &a);
        let terminal = "home/.config/andromeda/terminal.toml";
        desktop.write(terminal, "[text]\nsize = 14\nfont = 'mono'\n");
        let undone = desktop.setups(&disk()).undo(keep_changes, None).unwrap();
        assert!(undone.changed_since.iter().any(|since| since.path.as_deref() == Some("text.font")));
        let text: Table = toml::from_str(&desktop.read(terminal).unwrap()).unwrap();
        assert_eq!(value(&text, &["text", "size"]), Some(Value::Integer(11)));
        assert_eq!(value(&text, &["text", "font"]).is_some(), keep_changes);
    }
}

/// The compositor saves the scheme that follows from the shell's theme mode.
#[test]
fn a_scheme_the_shell_derives_is_no_change_of_the_user() {
    let desktop = Desktop::used();
    let own = "home/.config/andromeda/settings.toml";
    let mut saved: Table = toml::from_str(&desktop.read(own).unwrap()).unwrap();
    let look = saved.entry("appearance").or_insert_with(|| Value::Table(Table::new()));
    look.as_table_mut().unwrap().insert("scheme".to_owned(), Value::String("light".to_owned()));
    desktop.write(own, &toml::to_string(&saved).unwrap());
    let before = desktop.read(own);

    let report =
        applied(&desktop, &forged(&desktop, "layout.gap = 2\nappearance.scheme = 'dark'", "theme.mode = 'dark'"));
    assert_eq!(reason(&report, "appearance.scheme"), Some(Reason::Derived));
    let mut switched: Table = toml::from_str(&desktop.read(own).unwrap()).unwrap();
    assert_eq!(value(&switched, &["appearance", "scheme"]), Some(Value::String("light".to_owned())));

    switched["appearance"]["scheme"] = Value::String("dark".to_owned());
    desktop.write(own, &toml::to_string(&switched).unwrap());
    let undone = desktop.setups(&disk()).undo(true, None).unwrap();
    assert!(undone.changed_since.is_empty());
    assert_eq!(desktop.read(own), before);
}

#[test]
fn restore_goes_back_to_before_an_import() {
    let desktop = Desktop::used();
    let (a, b) = two_setups(&desktop);
    applied(&desktop, &a);
    desktop.setups(&disk()).keep().unwrap();
    applied(&desktop, &b);
    desktop.setups(&disk()).keep().unwrap();
    let listed = desktop.setups(&disk()).list().unwrap();
    assert_eq!(listed.iter().map(|s| (s.number, s.current)).collect::<Vec<_>>(), [(2, true), (1, false)]);
    desktop.setups(&disk()).restore(2).unwrap();
    assert_eq!(effective(&desktop, "compositor", "appearance.corner_radius").as_deref(), Some("12"));
    assert_eq!(effective(&desktop, "shell", "dock.position").as_deref(), Some("left"));
    assert_eq!(code(desktop.setups(&disk()).restore(99)), "not-found");
}

#[test]
fn restore_also_brings_back_what_only_a_later_import_changed() {
    let desktop = Desktop::used();
    let (a, _) = two_setups(&desktop);
    let b = own_setup(&desktop);
    applied(&desktop, &a);
    desktop.setups(&disk()).keep().unwrap();
    apply(&desktop, &b, &with_own_files()).unwrap();
    desktop.setups(&disk()).keep().unwrap();
    assert_eq!(desktop.read("home/notes.txt").unwrap(), "theirs\n");
    desktop.setups(&disk()).restore(1).unwrap();
    assert_eq!(desktop.read("home/notes.txt").unwrap(), "mine\n");
    assert!(!desktop.path("home/tools").exists());
}

#[test]
fn a_part_the_setup_lacks_cannot_be_named() {
    let desktop = Desktop::used();
    let (_, b) = two_setups(&desktop);
    let input = Apply { parts: Parts::Named([Part::Input].into()), ..Apply::default() };
    assert_eq!(code(apply(&desktop, &b, &input)), "usage");
    assert_eq!(code(desktop.setups(&disk()).keep()), "not-switched");
    let inputs: Inputs = chosen(&[("compositor", table("layout.gap = 2")), ("shell", Table::new())]);
    let path = export(&desktop, "machine", &inputs, &Part::DEFAULT, "pixels");
    assert_eq!(code(apply(&desktop, &path, &Apply { parts: Parts::Named([Part::Machine].into()), ..input })), "usage");
}
