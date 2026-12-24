//! The command line of `apply` and what follows it, against the built program: fake owners and a fake systemd on
//! PATH, and a home of its own.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use common::desktop::Desktop;
use common::png;
use serde_json::{Value, json};
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::process::{Command, Output};

const HELPER: &str = env!("CARGO_BIN_EXE_andromeda-setup");

/// A desktop whose owners and systemd are programs.
fn with_programs(desktop: Desktop) -> Desktop {
    let bin = desktop.path("bin");
    std::fs::create_dir_all(&bin).unwrap();
    let fake = Path::new(HELPER).with_file_name("examples").join("fake_owner");
    for owner in ["andromeda", "andromeda-shell"] {
        std::os::unix::fs::symlink(&fake, bin.join(owner)).unwrap();
    }
    for program in ["systemd-run", "systemctl"] {
        let script = format!("#!/bin/sh\necho \"{program} $*\" >> '{}'\n", desktop.path("systemd.log").display());
        std::fs::write(bin.join(program), script).unwrap();
        std::fs::set_permissions(bin.join(program), std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    desktop
}

/// A desktop with choices in every default part, a command and a picture.
fn source() -> Desktop {
    let desktop = with_programs(Desktop::used());
    std::fs::write(desktop.path("home/wall.png"), png("pixels")).unwrap();
    desktop.write(
        "home/.config/andromeda/settings.toml",
        "[appearance]\ncorner_radius = 12\n[keybinds]\n'Mod+t' = 'spawn foot'\n[input.keyboard]\nlayout = 'de'\n",
    );
    desktop.write(
        "home/.local/state/andromeda/shell/overrides.toml",
        "config_version = 1\n[dock]\nposition = 'left'\n[wallpaper]\ndefault = { path = '~/wall.png' }\n",
    );
    desktop
}

fn run(desktop: &Desktop, args: &[&str], result: Option<&str>) -> Output {
    let mut command = Command::new(HELPER);
    command
        .args(args)
        .current_dir(desktop.dir.path())
        .env_clear()
        .env("PATH", desktop.path("bin"))
        .env("HOME", desktop.path("home"))
        .env("XDG_DATA_DIRS", desktop.path("share"));
    if let Some(result) = result {
        command.env("SERVICE_RESULT", result);
    }
    command.output().unwrap()
}

fn answer(desktop: &Desktop, args: &[&str], result: Option<&str>, exit: i32) -> Value {
    let output = run(desktop, &[&["--json"], args].concat(), result);
    let text = String::from_utf8_lossy(&output.stdout);
    assert_eq!(output.status.code(), Some(exit), "{args:?}: {text}{}", String::from_utf8_lossy(&output.stderr));
    serde_json::from_str(&text).unwrap()
}

fn data(desktop: &Desktop, args: &[&str]) -> Value {
    answer(desktop, args, None, 0)["data"].clone()
}

fn refused(desktop: &Desktop, args: &[&str], exit: i32) -> String {
    answer(desktop, args, None, exit)["error"]["code"].as_str().unwrap().to_owned()
}

fn exported(desktop: &Desktop, name: &str) -> String {
    let path = desktop.path(name);
    data(desktop, &["export", "--parts", "look,desktop,input,app,command", path.to_str().unwrap()]);
    path.to_str().unwrap().to_owned()
}

/// `setup.toml` without the day it was made.
fn setup_toml(desktop: &Desktop, folder: &str) -> String {
    data(desktop, &["export", "--parts", "look,desktop,input,app,command", "--folder", folder]);
    let text = desktop.read(&format!("{folder}/setup.toml")).unwrap();
    text.lines().filter(|line| !line.starts_with("created")).collect::<Vec<_>>().join("\n")
}

#[test]
fn a_setup_applied_elsewhere_exports_the_same() {
    let from = source();
    let file = exported(&from, "shared.andromeda-setup");
    let to = with_programs(Desktop::empty());
    let report = data(&to, &["apply", &file, "--parts", "all", "--no-return"]);
    assert_eq!(report["number"], 1, "{report}");
    assert_eq!(report["not_applied"], json!([]), "{report}");
    assert_eq!(setup_toml(&to, "again"), setup_toml(&from, "first"));
    data(&to, &["check", &file]);
}

#[test]
fn a_shortcut_spelled_otherwise_is_no_difference() {
    let desktop = source();
    data(&desktop, &["export", "--parts", "all", "--folder", "repo"]);
    let text = desktop.read("repo/setup.toml").unwrap();
    assert!(text.contains("Mod+t"), "{text}");
    desktop.write("repo/setup.toml", &text.replace("Mod+t", "Mod+T"));
    // `diff` and `check` compare alike; only `check` answers with its exit code.
    data(&desktop, &["check", "repo"]);
}

#[test]
fn an_export_preview_names_what_it_would_hold_and_writes_nothing() {
    let from = source();
    let file = from.path("preview.andromeda-setup");
    let file = file.to_str().unwrap();
    let before = from.snapshot();
    let preview = data(&from, &["export", "--dry-run", file]);
    assert_eq!(from.snapshot(), before);
    assert!(!Path::new(file).exists());
    // The command is listed although commands are not taken.
    assert_eq!(preview["commands"], json!([{"owner": "compositor", "path": "keybinds.Mod+t", "text": "spawn foot"}]));
    let look = preview["parts"]["look"]["paths"].to_string();
    assert!(look.contains("appearance.corner_radius") && look.contains("files/config/theme-overrides.toml"), "{look}");

    let saved = data(&from, &["export", file]);
    assert_eq!(preview["bytes"], saved["bytes"]);
    assert_eq!(preview["left_out"], saved["left_out"]);
    assert!(saved.get("commands").is_none() && saved["parts"]["look"].get("paths").is_none(), "{saved}");
    data(&from, &["export", "--dry-run", file]);

    data(&from, &["export", "--folder", "repo"]);
    from.write("repo/files/config/theme-overrides.toml", "accent = 'edited'\n");
    let preview = data(&from, &["export", "--dry-run", "--folder", "repo"]);
    assert_eq!(preview["edited"], json!(["files/config/theme-overrides.toml"]));
    assert_eq!(from.read("repo/files/config/theme-overrides.toml").unwrap(), "accent = 'edited'\n");
    assert_eq!(preview["bytes"], data(&from, &["export", "--folder", "repo", "--force"])["bytes"]);
}

#[test]
fn an_import_is_listed_kept_restored_and_undone() {
    let from = source();
    let file = exported(&from, "shared.andromeda-setup");
    let to = with_programs(Desktop::empty());
    let before = to.snapshot();

    let dry = data(&to, &["apply", &file, "--dry-run"]);
    assert_eq!(dry["setup"]["name"], "My setup");
    assert_eq!(dry["setup"]["andromeda"], "andromeda v1.2.3");
    assert!(dry["setup"]["created"].as_str().unwrap().ends_with('Z'), "{dry}");
    assert_eq!(
        dry["commands"][0],
        json!({"owner": "compositor", "path": "keybinds.Mod+t", "text": "spawn foot",
        "taken": false})
    );
    // The import sheet lists the changes under their part.
    let changes = dry["changes"].as_array().unwrap();
    assert!(changes.iter().any(|c| c["part"] == "look" && c["path"] == "appearance.corner_radius"), "{dry}");
    assert!(to.read("systemd.log").is_none());

    let report = data(&to, &["apply", &file]);
    assert_eq!((report["number"].clone(), report["timed"].clone()), (json!(1), json!(true)), "{report}");
    let log = to.read("systemd.log").unwrap();
    assert!(log.contains("--on-active=30") && log.contains("andromeda-setup undo --if-not-kept 1"), "{log}");

    let listed = data(&to, &["list"]);
    assert_eq!(listed[0]["state"], "switched");
    assert_eq!(listed[0]["timed"], true);
    assert!(listed[0]["deadline"].as_u64().unwrap() > 0, "{listed}");
    let text = run(&to, &["list"], None);
    assert!(String::from_utf8_lossy(&text.stdout).starts_with("Before importing My setup, "));

    assert_eq!(data(&to, &["keep"]), json!({ "number": 1 }));
    assert!(
        to.read("systemd.log").unwrap().ends_with("systemctl --user --quiet stop andromeda-setup-return-1.timer\n")
    );
    assert_eq!(data(&to, &["undo", "--if-not-kept", "1"])["number"], Value::Null);
    assert_eq!(refused(&to, &["undo"], 1), "not-switched");

    assert_eq!(data(&to, &["restore", "1"])["number"], 2);
    let undone = data(&to, &["undo"]);
    assert_eq!((undone["number"].clone(), undone["previous"].clone()), (json!(2), json!(1)), "{undone}");
    let undone = data(&to, &["restore", "1"]);
    assert_eq!(undone["number"], 3, "{undone}");
    data(&to, &["recover"]);
    let mut now = to.snapshot();
    now.retain(|name, _| !name.starts_with("current"));
    assert_eq!(now, before);
}

#[test]
fn a_second_failure_of_the_session_undoes_the_import() {
    let from = source();
    let file = exported(&from, "shared.andromeda-setup");
    let to = with_programs(Desktop::empty());
    data(&to, &["apply", &file, "--no-return"]);
    let ended = |result| answer(&to, &["session-end", "shell"], result, 0)["data"]["undone"].clone();
    assert_eq!(ended(Some("success")), Value::Null);
    assert_eq!(ended(Some("exit-code")), Value::Null);
    assert_eq!(ended(Some("signal")), json!(1));
    assert_eq!(data(&to, &["list"]), json!([]));
}

#[test]
fn what_cannot_be_done_has_a_code_and_an_exit_code() {
    let from = source();
    let file = exported(&from, "shared.andromeda-setup");
    let to = with_programs(Desktop::empty());
    data(&to, &["recover"]);
    data(&to, &["session-end", "compositor"]);
    assert_eq!(refused(&to, &["apply", "nothing"], 5), "not-found");
    to.write("junk", "junk");
    assert_eq!(refused(&to, &["apply", "junk"], 1), "damaged");
    assert_eq!(refused(&to, &["restore", "7"], 5), "not-found");
    assert_eq!(refused(&to, &["keep"], 1), "not-switched");
    assert_eq!(refused(&to, &["apply", &file, "--pictures", "x"], 2), "usage");
    assert_eq!(refused(&to, &["apply", &file, "--command", "compositor:layout.gap"], 2), "usage");
    // Only the commands named, and none is named.
    assert_eq!(data(&to, &["apply", &file, "--parts", ""])["number"], Value::Null);
}
