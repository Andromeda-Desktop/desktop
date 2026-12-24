#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use common::png;
use serde_json::Value;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};

const COMPOSITOR: &str =
    "[appearance]\ncorner_radius = 8\n[keybinds]\n\"Mod+Q\" = \"close\"\n\"Mod+T\" = \"spawn x\"\n";
const SHELL: &str = "[dock]\nposition = \"left\"\n[wallpaper]\ndefault = { path = \"~/wall.png\" }\n";
/// An export also takes the apps and the system by default, and this computer's are not a test's to read.
const PARTS: &str = "look,desktop,input,app";

/// A computer of its own: fake owners on PATH and empty XDG folders.
struct Desktop {
    dir: tempfile::TempDir,
}

impl Desktop {
    fn new() -> Desktop {
        let desktop = Desktop { dir: tempfile::tempdir().unwrap() };
        std::fs::create_dir_all(desktop.path("bin")).unwrap();
        std::fs::create_dir_all(desktop.path("home/.config/andromeda")).unwrap();
        for (program, owner) in [("andromeda", "compositor"), ("andromeda-shell", "shell")] {
            let script = format!(
                "#!/bin/sh\nif [ \"$1\" = --version ]; then echo 'andromeda v1.2.3 (dev)'; exit; fi\n\
                 if [ \"$2\" = chords ]; then shift 2; printf '%s\\n' \"$@\"; exit; fi\n\
                 exec /bin/cat '{}/{owner}-'\"$3\"\n",
                desktop.dir.path().display()
            );
            let path = desktop.path("bin").join(program);
            std::fs::write(&path, script).unwrap();
            std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        desktop.owner("compositor", COMPOSITOR);
        desktop.owner("shell", SHELL);
        desktop.picture("picture");
        desktop.write("home/.config/andromeda/theme-overrides.toml", "accent = 'one'\n");
        desktop.write("home/.config/andromeda/terminal.toml", "[text]\nsize = 12\n");
        desktop
    }

    fn path(&self, name: &str) -> PathBuf {
        self.dir.path().join(name)
    }

    fn write(&self, name: &str, text: &str) {
        std::fs::write(self.path(name), text).unwrap();
    }

    fn picture(&self, pixels: &str) {
        std::fs::write(self.path("home/wall.png"), png(pixels)).unwrap();
    }

    /// The defaults an app installs, under `share` or `home/.local/share`.
    fn defaults(&self, folder: &str, app: &str, settings: &str) {
        let folder = self.path(folder).join("andromeda/settings-defaults");
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join(format!("{app}.toml")), settings).unwrap();
    }

    fn owner(&self, owner: &str, settings: &str) {
        for form in ["merged", "full"] {
            self.write(&format!("{owner}-{form}"), settings);
        }
    }

    fn run(&self, args: &[&str]) -> Output {
        // Only the fake owners: an installed Andromeda must not answer for a missing one.
        Command::new(env!("CARGO_BIN_EXE_andromeda-setup"))
            .args(args)
            .current_dir(self.dir.path())
            .env_clear()
            .env("PATH", self.path("bin"))
            .env("HOME", self.path("home"))
            .env("XDG_DATA_DIRS", self.path("share"))
            .output()
            .unwrap()
    }

    fn json(&self, args: &[&str], exit: i32) -> Value {
        let output = self.run(&[&["--json"], args].concat());
        let text = String::from_utf8_lossy(&output.stdout);
        assert_eq!(output.status.code(), Some(exit), "{args:?}: {text}{}", String::from_utf8_lossy(&output.stderr));
        serde_json::from_str(&text).unwrap()
    }
}

#[test]
fn export_show_check_and_drift() {
    let desktop = Desktop::new();
    let exported = desktop.json(&["export", "--parts", PARTS], 0);
    let data = &exported["data"];
    assert_eq!(data["path"], "./my-setup.andromeda-setup");
    assert_eq!(data["images"], 1);
    assert_eq!(data["parts"]["app"], serde_json::json!({ "settings": 1, "files": 0 }));
    assert_eq!(data["parts"]["look"]["files"], 1);
    assert_eq!(data["left_out"][0]["reason"], "command");
    assert!(data["parts"].get("command").is_none() && data["parts"].get("machine").is_none());
    let size = std::fs::metadata(desktop.path("my-setup.andromeda-setup")).unwrap().len();
    assert_eq!(data["bytes"], size);

    assert_eq!(desktop.json(&["export", "--parts", PARTS], 1)["error"]["code"], "exists");
    desktop.json(&["export", "--parts", PARTS, "--force"], 0);
    desktop.json(&["export", "--folder", "repo", "--parts", "all"], 0);

    for setup in ["my-setup.andromeda-setup", "repo"] {
        let shown = desktop.json(&["show", setup], 0);
        assert_eq!(shown["data"]["setup"]["andromeda"], "andromeda v1.2.3");
        assert_eq!(shown["data"]["setup"]["name"], "My setup");
        assert!(shown["data"]["setup"]["created"].as_str().unwrap().ends_with('Z'));
        assert_eq!(desktop.json(&["check", setup], 0)["ok"], true);
        assert_eq!(desktop.run(&["check", setup]).status.code(), Some(0));
    }

    desktop.owner("compositor", &COMPOSITOR.replace("= 8", "= 9"));
    for setup in ["my-setup.andromeda-setup", "repo"] {
        let failed = desktop.json(&["check", setup], 1);
        assert_eq!(failed["error"]["code"], "drift");
        assert!(failed["error"]["message"].as_str().unwrap().contains("appearance.corner_radius"), "{failed}");
        let text = desktop.run(&["check", setup]);
        assert_eq!(text.status.code(), Some(1));
        assert!(String::from_utf8_lossy(&text.stdout).contains("appearance.corner_radius: file 8, here 9"));
        let differences = desktop.json(&["diff", setup], 0);
        assert_eq!(differences["data"]["parts"]["look"][0]["here"], 9);
    }
    desktop.owner("compositor", COMPOSITOR);

    desktop.picture("another picture");
    assert!(desktop.json(&["check", "repo"], 1)["error"]["message"].as_str().unwrap().contains("wallpaper.default"));
    desktop.picture("picture");
    desktop.write("home/.config/andromeda/theme-overrides.toml", "accent = 'two'\n");
    let message = desktop.json(&["check", "repo"], 1)["error"]["message"].clone();
    assert!(message.as_str().unwrap().contains("files files/config/theme-overrides.toml"), "{message}");
}

#[test]
fn hand_edits_of_a_folder_are_shown_and_a_forced_export_names_them() {
    let desktop = Desktop::new();
    let export = ["export", "--parts", PARTS, "--folder", "repo"];
    assert_eq!(desktop.json(&export, 0)["data"]["edited"], serde_json::json!([]));
    assert_eq!(desktop.json(&["show", "repo"], 0)["data"]["edited"], serde_json::json!([]));
    desktop.write("repo/files/config/theme-overrides.toml", "accent = 'mine'\n");

    let edited = serde_json::json!(["files/config/theme-overrides.toml"]);
    for command in ["show", "diff"] {
        assert_eq!(desktop.json(&[command, "repo"], 0)["data"]["edited"], edited, "{command}");
        let text = desktop.run(&[command, "repo"]);
        let text = String::from_utf8_lossy(&text.stdout);
        assert!(text.contains("Changed by hand: files/config/theme-overrides.toml"), "{command}: {text}");
    }
    assert_eq!(desktop.json(&[&export[..], &["--force"]].concat(), 0)["data"]["edited"], edited);
}

#[test]
fn dot_names_in_a_listed_folder_are_not_gathered() {
    let desktop = Desktop::new();
    let themes = desktop.path("home/.local/share/andromeda/themes");
    std::fs::create_dir_all(themes.join("one/.claude")).unwrap();
    std::fs::write(themes.join("one/theme.toml"), "a = 1\n").unwrap();
    std::fs::write(themes.join("one/.claude/settings.local.json"), "{}").unwrap();
    std::fs::write(themes.join(".hidden"), "x").unwrap();
    let exported = desktop.json(&["export", "--parts", PARTS, "--folder", "repo"], 0);
    assert_eq!(exported["data"]["parts"]["look"]["files"], 2);
    let report = exported["data"]["left_out"].to_string();
    assert!(!report.contains(".claude") && !report.contains(".hidden"), "{report}");
    assert!(!desktop.path("repo/files/data/themes/one/.claude").exists());
    assert_eq!(desktop.json(&["check", "repo"], 0)["ok"], true);
}

#[test]
fn an_apps_installed_defaults_fill_the_lock_where_the_user_chose_nothing() {
    let desktop = Desktop::new();
    desktop.defaults("share", "terminal", "[text]\nsize = 10\nfont = 'system'\n[keybindings]\ncopy = ''\n");
    desktop.defaults("share", "player", "[subtitles]\nsize = 30\n");
    // The user's own data folder is asked first.
    desktop.defaults("home/.local/share", "player", "[subtitles\n");
    let exported = desktop.json(&["export", "--parts", PARTS, "--folder", "repo"], 0);
    let unread = serde_json::json!(
        { "owner": "app.player", "path": "settings-defaults/player.toml", "reason": "unreadable" }
    );
    assert!(exported["data"]["left_out"].as_array().unwrap().contains(&unread), "{exported}");
    let lock: toml::Table = toml::from_str(&std::fs::read_to_string(desktop.path("repo/setup.lock")).unwrap()).unwrap();
    let apps: toml::Table =
        toml::from_str("terminal = { text = { font = 'system' }, keybindings = { copy = '' } }").unwrap();
    assert_eq!(lock["app"].as_table().unwrap(), &apps);
    assert_eq!(desktop.json(&["check", "repo"], 0)["ok"], true);

    desktop.defaults("share", "terminal", "[text]\nsize = 11\nfont = 'other'\n[keybindings]\ncopy = ''\n");
    let differences = desktop.json(&["diff", "repo"], 0)["data"].clone();
    assert_eq!(differences["defaults"], 1, "{differences}");
    assert_eq!(differences["parts"]["app"][0]["path"], "text.font");
    assert_eq!(differences["parts"]["app"].as_array().unwrap().len(), 1);
}

#[test]
fn a_missing_or_failing_owner_writes_nothing() {
    let desktop = Desktop::new();
    std::fs::remove_file(desktop.path("shell-full")).unwrap();
    let failed = desktop.json(&["export", "out"], 1);
    assert_eq!(failed["error"]["code"], "owner-failed");
    assert!(failed["error"]["message"].as_str().unwrap().contains("shell-full"), "{failed}");

    desktop.owner("shell", "not settings [");
    assert_eq!(desktop.json(&["export", "out"], 1)["error"]["code"], "owner-output");

    desktop.owner("shell", SHELL);
    let shell = desktop.path("bin/andromeda-shell");
    std::fs::rename(&shell, desktop.path("away")).unwrap();
    assert_eq!(desktop.json(&["export", "out"], 1)["error"]["code"], "owner-missing");
    std::fs::rename(desktop.path("away"), shell).unwrap();

    desktop.write("home/.config/andromeda/terminal.toml", "[text\n");
    let failed = desktop.json(&["export", "out"], 1);
    assert_eq!(failed["error"]["code"], "app-settings");
    assert!(failed["error"]["message"].as_str().unwrap().contains("terminal.toml"), "{failed}");
    assert!(!Path::new(&desktop.path("out")).exists());
}

#[test]
fn exit_codes() {
    let desktop = Desktop::new();
    assert_eq!(desktop.json(&["show", "nothing"], 5)["error"]["code"], "not-found");
    assert_eq!(desktop.json(&["export", "--parts", "never"], 2)["error"]["code"], "usage");
    desktop.write("junk", "junk");
    assert_eq!(desktop.json(&["check", "junk"], 1)["error"]["code"], "damaged");
}
