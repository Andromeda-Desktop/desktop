//! The command line of `apply` and what follows it, against the built program: fake owners and a fake systemd on
//! PATH, and a home of its own.

#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use common::desktop::Desktop;
use common::png;
use serde_json::{Value, json};
use std::os::unix::fs::{PermissionsExt, symlink};
use std::path::Path;
use std::process::{Command, Output};

const HELPER: &str = env!("CARGO_BIN_EXE_andromeda-setup");
/// An export also takes the apps and the system by default, and this computer's are not a test's to read.
const PARTS: &str = "look,desktop,input,app";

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
fn check_fails_for_a_missing_app_and_diff_names_what_is_only_here() {
    let desktop = with_programs(Desktop::used());
    let program = |name: &str, body: &str| {
        let path = desktop.path("bin").join(name);
        std::fs::write(&path, format!("#!/bin/sh\n{body}\n")).unwrap();
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o755)).unwrap();
    };
    // Empty sync lists keep this computer's own packages out of the file and out of what is printed.
    program("pacman", "");
    program("flatpak", "printf 'org.example.Only\\tflathub\\n'");
    let folder = desktop.path("apps");
    let folder = folder.to_str().unwrap();
    data(&desktop, &["export", "--parts", "apps", "--folder", folder]);
    data(&desktop, &["check", folder]);

    program("flatpak", "printf 'org.example.Other\\tflathub\\n'");
    assert_eq!(refused(&desktop, &["check", folder], 1), "drift");
    let shown = data(&desktop, &["diff", folder]);
    let missing = json!({ "owner": "apps", "path": "org.example.Only", "file": "flatpak", "here": null });
    assert_eq!(shown["parts"]["apps"], json!([missing]), "{shown}");
    assert_eq!(shown["extra"], json!({ "repo": [], "tools": [], "aur": [], "flatpak": ["org.example.Other"] }));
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
    let preview = data(&from, &["export", "--parts", PARTS, "--dry-run", file]);
    assert_eq!(from.snapshot(), before);
    assert!(!Path::new(file).exists());
    // The command is listed although commands are not taken.
    assert_eq!(preview["commands"], json!([{"owner": "compositor", "path": "keybinds.Mod+t", "text": "spawn foot"}]));
    let look = preview["parts"]["look"]["paths"].to_string();
    assert!(look.contains("appearance.corner_radius") && look.contains("files/config/theme-overrides.toml"), "{look}");

    let saved = data(&from, &["export", "--parts", PARTS, file]);
    assert_eq!(preview["bytes"], saved["bytes"]);
    assert_eq!(preview["left_out"], saved["left_out"]);
    assert!(saved.get("commands").is_none() && saved["parts"]["look"].get("paths").is_none(), "{saved}");
    data(&from, &["export", "--parts", PARTS, "--dry-run", file]);

    let export = ["export", "--parts", PARTS, "--folder", "repo"];
    data(&from, &export);
    from.write("repo/files/config/theme-overrides.toml", "accent = 'edited'\n");
    let preview = data(&from, &[&export[..], &["--dry-run"]].concat());
    assert_eq!(preview["edited"], json!(["files/config/theme-overrides.toml"]));
    assert_eq!(from.read("repo/files/config/theme-overrides.toml").unwrap(), "accent = 'edited'\n");
    assert_eq!(preview["bytes"], data(&from, &[&export[..], &["--force"]].concat())["bytes"]);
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
    assert_eq!((listed[0]["from"].clone(), listed[0]["because"].clone()), (json!({"import": null}), json!(["input"])));
    assert!(listed[0]["deadline"].as_u64().unwrap() > 0, "{listed}");
    let applied = listed[0]["applied"].clone();
    let text = run(&to, &["list"], None);
    assert!(String::from_utf8_lossy(&text.stdout).starts_with("Before importing My setup, "));

    assert_eq!(data(&to, &["keep"]), json!({ "number": 1, "steps": [] }));
    assert_eq!(data(&to, &["steps"]), json!({ "number": 1, "steps": [] }));
    assert_eq!(data(&to, &["steps", "1"]), json!({ "number": 1, "steps": [] }));
    assert_eq!(refused(&to, &["step", "1", "language", "done"], 5), "not-found");
    assert!(
        to.read("systemd.log").unwrap().ends_with("systemctl --user --quiet stop andromeda-setup-return-1.timer\n")
    );
    assert_eq!(data(&to, &["undo", "--if-not-kept", "1"])["number"], Value::Null);
    assert_eq!(refused(&to, &["undo"], 1), "not-switched");

    assert_eq!(data(&to, &["restore", "1"])["number"], 2);
    let restored = data(&to, &["list"])[0].clone();
    assert_eq!(restored["from"], json!({"restore": {"number": 1, "applied": applied}}), "{restored}");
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

/// A desktop with a folder of its own (a program, a dot-name, a repository, a link and a key among its files) and
/// one plain file, both in the list.
fn with_own_files() -> Desktop {
    let desktop = with_programs(Desktop::used());
    desktop.write("home/tools/init.lua", "x = 1\n");
    desktop.write("home/tools/bin/run.sh", "#!/bin/sh\necho hi\n");
    std::fs::set_permissions(desktop.path("home/tools/bin/run.sh"), std::fs::Permissions::from_mode(0o750)).unwrap();
    desktop.write("home/tools/.hidden", "h\n");
    desktop.write("home/tools/.git/config", "[remote]\n");
    desktop.write("home/tools/token", "ghp_0123456789abcdef0123456789abcdef0123\n");
    desktop.write("home/notes.txt", "mine\n");
    desktop.write("home/.ssh/config", "Host x\n");
    symlink(desktop.path("home/.ssh"), desktop.path("home/tools/keys")).unwrap();
    symlink(desktop.path("home/.ssh"), desktop.path("home/x")).unwrap();
    data(&desktop, &["own-files", "add", "~/tools"]);
    data(&desktop, &["own-files", "add", "home/notes.txt"]);
    desktop
}

#[test]
fn the_list_of_your_own_files_refuses_what_never_travels() {
    let desktop = with_own_files();
    for path in ["~", "~/.ssh", "~/.ssh/config", "~/x", "~/x/config", "/etc/hosts", "~/tools/.git", "~/../x"] {
        assert_eq!(refused(&desktop, &["own-files", "add", path], 1), "private", "{path}");
    }
    // A folder above such places can be listed; they stay behind.
    let list = data(&desktop, &["own-files", "add", "~/.config"]);
    let left = list["left_out"].to_string();
    assert!(left.contains(r#""path":"files/home/.config/andromeda","reason":"private""#), "{left}");
    assert_eq!(list["entries"][0]["files"], 0, "{list}");
}

#[test]
fn your_own_files_are_listed_with_what_stays_behind() {
    let desktop = with_own_files();
    symlink(desktop.path("home/tools"), desktop.path("home/other")).unwrap();
    assert_eq!(refused(&desktop, &["own-files", "add", "~/other"], 1), "link");
    assert_eq!(refused(&desktop, &["own-files", "add", "~/nothing"], 5), "not-found");

    let list = data(&desktop, &["own-files", "list"]);
    assert_eq!(list["limit"], 50_000_000);
    assert_eq!(list["entries"][0]["path"], "~/notes.txt");
    assert_eq!(list["entries"][1]["path"], "~/tools");
    assert_eq!((list["entries"][1]["folder"].clone(), list["entries"][1]["files"].clone()), (json!(true), json!(4)));
    let left = list["left_out"].to_string();
    assert!(left.contains("files/home/tools/keys") && !left.contains(".git"), "{left}");

    data(&desktop, &["own-files", "remove", "~/tools"]);
    assert_eq!(data(&desktop, &["own-files", "list"])["entries"].as_array().unwrap().len(), 1);
    assert_eq!(refused(&desktop, &["own-files", "remove", "~/tools"], 5), "not-found");
}

#[test]
fn an_entry_that_is_gone_stays_listed_and_is_named_as_staying_here() {
    let desktop = with_own_files();
    std::fs::remove_dir_all(desktop.path("home/tools")).unwrap();
    std::fs::remove_file(desktop.path("home/notes.txt")).unwrap();
    // A file where the folder was is not the file either.
    desktop.write("home/.config/nvim/init.lua", "x\n");
    data(&desktop, &["own-files", "add", "~/.config/nvim/init.lua"]);
    std::fs::remove_dir_all(desktop.path("home/.config/nvim")).unwrap();
    desktop.write("home/.config/nvim", "a file now\n");

    let list = data(&desktop, &["own-files", "list"]);
    let entries = list["entries"].as_array().unwrap();
    assert_eq!(entries.len(), 3, "{list}");
    assert!(entries.iter().all(|entry| entry["missing"] == true && entry["bytes"] == 0), "{list}");

    let file = desktop.path("gone.andromeda-setup");
    let exported = data(&desktop, &["export", "--parts", "look,files", file.to_str().unwrap()]);
    let left = exported["left_out"].as_array().unwrap();
    for path in ["files/home/tools", "files/home/notes.txt", "files/home/.config/nvim/init.lua"] {
        assert!(left.iter().any(|item| item["path"] == path && item["reason"] == "missing"), "{path}: {exported}");
    }
    assert_eq!(data(&desktop, &["own-files", "list"]), list);
}

#[test]
fn your_own_files_travel_and_export_the_same_elsewhere() {
    let from = with_own_files();
    let file = from.path("own.andromeda-setup");
    let file = file.to_str().unwrap();
    let exported = data(&from, &["export", "--parts", "look,files", file]);
    let left = exported["left_out"].as_array().unwrap();
    let reason = |path: &str| left.iter().find(|item| item["path"] == path).map(|item| item["reason"].clone());
    assert_eq!(reason("files/home/tools/token"), Some(json!("secret")), "{exported}");
    assert_eq!(reason("files/home/tools/keys"), Some(json!("private")), "{exported}");
    // Without the part nothing of it is read or listed.
    let preview = data(&from, &["export", "--parts", PARTS, "--dry-run", file, "--force"]);
    assert!(!preview.to_string().contains("notes.txt"), "{preview}");

    let to = with_programs(Desktop::empty());
    to.write("home/notes.txt", "theirs\n");
    let dry = data(&to, &["apply", file, "--parts", "look", "--dry-run"]);
    assert_eq!(dry["commands"][1]["path"], "~/tools", "{dry}");
    assert_eq!((dry["commands"][1]["files"].clone(), dry["commands"][1]["taken"].clone()), (json!(3), json!(false)));
    assert_eq!(dry["commands"][0]["replaced"], 1, "{dry}");

    // One entry by name, and the other with the part.
    data(&to, &["apply", file, "--parts", "look", "--command", "files:~/tools", "--no-return"]);
    assert_eq!(to.read("home/notes.txt").unwrap(), "theirs\n");
    assert_eq!(to.read("home/tools/init.lua").unwrap(), "x = 1\n");
    data(&to, &["keep"]);
    data(&to, &["apply", file, "--parts", "files", "--no-return"]);
    for name in ["notes.txt", "tools/init.lua", "tools/bin/run.sh", "tools/.hidden"] {
        assert_eq!(to.read(&format!("home/{name}")), from.read(&format!("home/{name}")), "{name}");
    }
    let mode = |name: &str| std::fs::metadata(to.path(name)).unwrap().permissions().mode() & 0o100;
    assert_eq!((mode("home/tools/bin/run.sh"), mode("home/tools/init.lua")), (0o100, 0));
    assert!(!to.path("home/tools/token").exists() && !to.path("home/tools/.git").exists());
    data(&to, &["check", file]);

    data(&to, &["own-files", "add", "~/tools"]);
    data(&to, &["own-files", "add", "~/notes.txt"]);
    data(&from, &["export", "--parts", "files", "--folder", "first"]);
    data(&to, &["export", "--parts", "files", "--folder", "again"]);
    for name in ["files/home/notes.txt", "files/home/tools/init.lua", "files/home/tools/bin/run.sh"] {
        assert_eq!(to.read(&format!("again/{name}")), from.read(&format!("first/{name}")), "{name}");
    }
    let lock = to.read("again/setup.lock").unwrap();
    assert!(lock.starts_with("exec = [\"files/home/tools/bin/run.sh\"]\n"), "{lock}");

    // A change of the execute bit alone is one.
    std::fs::set_permissions(to.path("home/tools/bin/run.sh"), std::fs::Permissions::from_mode(0o644)).unwrap();
    assert_eq!(refused(&to, &["check", file], 1), "drift");
}

#[test]
fn own_files_over_the_limit_refuse_the_part_and_not_the_list() {
    let desktop = with_own_files();
    let big = std::fs::File::create(desktop.path("home/tools/big")).unwrap();
    big.set_len(51 << 20).unwrap();
    let file = desktop.path("big.andromeda-setup");
    let file = file.to_str().unwrap();
    assert_eq!(refused(&desktop, &["export", "--parts", "files", file], 1), "own-too-large");
    assert!(data(&desktop, &["own-files", "list"])["bytes"].as_u64().unwrap() > 50_000_000);
    data(&desktop, &["export", "--parts", PARTS, file]);
}

#[test]
fn a_path_that_would_pass_the_limit_is_not_added() {
    let desktop = with_own_files();
    let before = data(&desktop, &["own-files", "list"]);
    let room = 50_000_000 - before["bytes"].as_u64().unwrap();
    let big = std::fs::File::create(desktop.path("home/big")).unwrap();
    let refusal = |bytes: u64| {
        big.set_len(bytes).unwrap();
        let answer = answer(&desktop, &["own-files", "add", "~/big"], None, 1);
        assert_eq!(answer["error"]["code"], "own-too-large", "{answer}");
        answer["error"]["message"].as_str().unwrap().to_owned()
    };
    assert_eq!(refusal(room + 1), "With ~/big your own files would hold more than 50 MB.");
    assert_eq!(refusal(53_000_000), "With ~/big your own files would hold 53 MB; 50 MB at most.");
    assert_eq!(data(&desktop, &["own-files", "list"]), before);
    big.set_len(room).unwrap();
    assert_eq!(data(&desktop, &["own-files", "add", "~/big"])["bytes"], 50_000_000);
}

#[test]
fn a_folder_is_kept_until_something_else_changes_it() {
    let desktop = with_programs(Desktop::used());
    let off = json!({"path": null, "parts": [], "outside": [], "error": null, "watch": {"files": [], "folders": []}});
    assert_eq!(data(&desktop, &["folder", "status"]), off);
    assert_eq!(data(&desktop, &["folder", "write"]), json!({ "wrote": "off" }));

    let set = data(&desktop, &["folder", "set", "repo", "--parts", PARTS]);
    assert_eq!(set["outside"], false, "{set}");
    assert_eq!(data(&desktop, &["folder", "write"]), json!({ "wrote": "same" }));
    let watch = data(&desktop, &["folder", "status"])["watch"].clone();
    let lock = json!(desktop.path("repo/setup.lock"));
    assert!(watch["files"].as_array().unwrap().contains(&lock), "{watch}");

    let setup = desktop.read("repo/setup.toml").unwrap();
    desktop.write("repo/setup.toml", &format!("{setup}<<<<<<< ours\n"));
    let status = data(&desktop, &["folder", "status"]);
    assert_eq!(status["outside"], json!(["setup.toml"]));
    assert_eq!(status["error"]["code"], "merge-marks", "{status}");
    assert!(status["error"]["message"].as_str().unwrap().contains("setup.toml"), "{status}");
    assert_eq!(data(&desktop, &["folder", "write"]), json!({ "wrote": "outside" }));

    desktop.write("repo/setup.toml", &format!("{setup}# pulled\n"));
    data(&desktop, &["folder", "take"]);
    assert_eq!(data(&desktop, &["folder", "status"])["outside"], json!([]));
    assert_eq!(data(&desktop, &["folder", "write"]), json!({ "wrote": "written" }));

    // Mine wins, also over a lock with merge marks.
    desktop.write("repo/setup.lock", "<<<<<<< ours\n");
    assert_eq!(data(&desktop, &["folder", "write", "--force"]), json!({ "wrote": "written" }));
    assert_eq!(data(&desktop, &["folder", "status"])["outside"], json!([]));

    data(&desktop, &["folder", "off"]);
    assert!(desktop.read("systemd.log").is_none(), "the folder asks systemd for nothing");
    assert!(desktop.read("repo/setup.toml").is_some());
    assert_eq!(refused(&desktop, &["folder", "take"], 1), "folder-off");

    // A folder that holds a setup is left as it is until the user picks.
    let there = desktop.read("repo/setup.toml").unwrap();
    assert_eq!(data(&desktop, &["folder", "set", "repo", "--parts", PARTS])["outside"], true);
    assert_eq!(desktop.read("repo/setup.toml").unwrap(), there);
    assert!(data(&desktop, &["folder", "status"])["outside"].to_string().contains("setup.lock"));

    desktop.write("junk/file", "mine\n");
    assert_eq!(refused(&desktop, &["folder", "set", "junk"], 1), "folder-not-empty");
}

#[test]
fn an_import_of_the_kept_folder_is_taken_by_keep_and_not_by_undo() {
    let from = source();
    let to = with_programs(Desktop::used());
    data(&to, &["folder", "set", "repo", "--parts", PARTS]);
    let repo = to.path("repo");
    data(&from, &["export", "--parts", PARTS, "--force", "--folder", repo.to_str().unwrap()]);
    let outside = || data(&to, &["folder", "status"])["outside"].clone();
    assert_ne!(outside(), json!([]));
    let theirs = to.read("repo/setup.toml").unwrap();

    // The path as a user types it, read by the reader process.
    data(&to, &["apply", "repo", "--no-return"]);
    data(&to, &["undo"]);
    assert_ne!(outside(), json!([]), "an undo takes nothing");
    assert_eq!(data(&to, &["folder", "write"]), json!({ "wrote": "outside" }));
    assert_eq!(to.read("repo/setup.toml").unwrap(), theirs);

    data(&to, &["apply", "repo", "--no-return"]);
    data(&to, &["keep"]);
    assert_eq!(outside(), json!([]));
}

#[test]
fn a_kept_folder_inside_your_own_files_does_not_hold_itself() {
    let desktop = with_programs(Desktop::used());
    desktop.write("home/dotfiles/vimrc", "set nu\n");
    data(&desktop, &["own-files", "add", "~/dotfiles"]);
    data(&desktop, &["folder", "set", "home/dotfiles/setup", "--parts", "files"]);
    assert_eq!(desktop.read("home/dotfiles/setup/files/home/dotfiles/vimrc").unwrap(), "set nu\n");
    assert_eq!(data(&desktop, &["folder", "write"]), json!({ "wrote": "same" }));
    assert!(!desktop.path("home/dotfiles/setup/files/home/dotfiles/setup").exists());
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
