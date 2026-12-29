#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::filter::{RawFile, secret};
use andromeda_setup::{LeftOut, Part, Reason};
use common::{all, all_bytes, built, chosen, default_parts, holds, png, table};
use std::collections::BTreeSet;
use std::path::Path;
use toml::{Table, Value};

/// One made-up value of every kind, put together here so no scanner takes the source for a leak.
fn secrets() -> Vec<String> {
    let tail = "Zq7Zq7Zq7Zq7Zq7Zq7Zq7Zq7Zq7Zq7Zq7Zq7";
    let mut all = vec![
        format!("-----BEGIN OPENSSH PRIVATE {}-----\nplanted", "KEY"),
        format!("-----BEGIN RSA PRIVATE {}-----", "KEY"),
        format!("AKIA{}", "Q7".repeat(8)),
        format!("ASIA{}", "Q7".repeat(8)),
        format!("AGE-SECRET-KEY-1{}", "Q7".repeat(20)),
        format!("eyJ{}.eyJ{}.{}", "hbGciOiJIUzI1NiJ9", "zdWIiOiIxIn0", "c2lnbmF0dXJl"),
        format!("https://someone:{}@example.com/repo", "hunter22"),
        format!("password={}", "hunter22"),
        format!("passwd: {}", "hunter22"),
        format!("TOKEN = \"{}\"", "hunter22"),
        format!("secret:{}", "hunter22"),
        format!("api_key={}", "hunter22"),
        format!("apikey: {}", "hunter22"),
        format!("access_key={}", "hunter22"),
        format!("run --token {}", "hunter22"),
        "wJalrXUtnFEMI/K7MDENG/bPxRfiCYzq7EXAMPLEKEY".to_owned(),
        format!("Ab3{}", "x".repeat(40)),
    ];
    for prefix in
        ["ghp_", "gho_", "ghs_", "ghu_", "github_pat_", "glpat-", "sk-", "xoxa-", "xoxb-", "xoxp-", "xoxs-", "ya29."]
    {
        all.push(format!("{prefix}{tail}"));
    }
    all.push(format!("AIza{tail}"));
    all
}

#[test]
fn every_kind_of_secret_is_found() {
    for value in secrets() {
        assert!(secret(&value), "missed: {value}");
        assert!(secret(&format!("spawn run '{value}' now")), "missed inside a command: {value}");
    }
}

#[test]
fn ordinary_values_pass() {
    for value in [
        "JetBrainsMono Nerd Font",
        "Inter Variable 11",
        "#ff8800aa",
        "#AABBCC",
        "~/Pictures/Wallpapers/Nature Set/Mountain Lake 2024.jpg",
        "/usr/share/backgrounds/andromeda/AVeryLongWallpaperFileName2024Edition.png",
        "~/Pictures/AVeryLongWallpaperFileNameWithNoSpaces2024Edition",
        "Wallpapers/AVeryLongWallpaperFileNameWithNoSpaces2024Edition.png",
        "$HOME/Projects/AVeryLongProjectFolderName2024WithManyWords/run",
        "setup:images/0123456789abcdef.png",
        "0123456789abcdef0123456789abcdef01234567",
        "crt-scanlines",
        "Mod+Shift+Return",
        "spawn sh -c 'grim -g \"$(slurp)\" - | wl-copy'",
        "sk-SK",
        "disk-usage-and-a-rather-long-widget-name",
        "ASIA",
        "cat /etc/passwd",
        "secret-tool lookup service mail",
        "token_file=~/x",
        "https://example.com/a/b?c=d",
        "mail@example.com",
        "-----BEGIN CERTIFICATE-----",
        "Password: ask",
        "date │ time",
        "Grüße — 漢字",
    ] {
        assert!(!secret(value), "taken for a secret: {value}");
    }
}

fn text(value: &str) -> Value {
    Value::String(value.to_owned())
}

fn one(key: &str, value: Value) -> Table {
    Table::from_iter([(key.to_owned(), value)])
}

#[test]
fn no_planted_secret_reaches_either_form() {
    for planted in secrets() {
        let dir = tempfile::tempdir().unwrap();
        let mut shell = table("[dock]\nposition = 'left'\n[shell.launcher]\nwidth = 600");
        shell.insert("lockscreen".to_owned(), Value::Table(one("greeting_text", text(&planted))));
        shell["shell"]["launcher"]
            .as_table_mut()
            .unwrap()
            .insert("pinned".to_owned(), Value::Array(vec![text("kept.desktop"), text(&planted)]));
        shell.insert(
            "widget".to_owned(),
            Value::Table(one(&planted, Value::Table(one("capsule", Value::Boolean(true))))),
        );
        shell.insert(
            "calendar".to_owned(),
            Value::Table(one("account", Value::Table(one("w", Value::Table(one("username", text("never-marker"))))))),
        );
        let mut inputs = chosen(&[("shell", shell)]);
        let whole = toml::to_string(&one(
            "colors",
            Value::Table(Table::from_iter([
                ("accent".to_owned(), text("#112233")),
                ("note".to_owned(), text(&planted)),
            ])),
        ))
        .unwrap();
        let file = |name: &str, text: String| RawFile { name: name.to_owned(), bytes: text.into_bytes() };
        inputs.files = vec![
            file("files/config/theme-overrides.toml", whole),
            file("files/data/themes/plain.txt", format!("start\n{planted}\nend\n")),
            file("files/data/themes/a.json", serde_json::json!({ "keep": "yes", "note": planted }).to_string()),
            file("files/data/themes/comment.toml", format!("a = 1\n# {}\n", planted.replace('\n', " "))),
        ];
        let (setup, left) = built(dir.path(), &inputs, all());
        let bytes = all_bytes(&setup, dir.path());
        for part in planted.lines() {
            assert!(!holds(&bytes, part), "{planted} was written");
        }
        assert!(!holds(&bytes, "hunter22") && !holds(&bytes, "never-marker"), "{planted}");
        for kept in ["kept.desktop", "#112233", "\"keep\": \"yes\"", "a = 1"] {
            assert!(holds(&bytes, kept), "{planted} took {kept} with it");
        }
        let report = serde_json::to_string(&left).unwrap();
        assert!(!report.contains(planted.lines().next().unwrap()) && !report.contains("never-marker"), "{report}");
        let secret_at = |owner: &str, path: &str| {
            let found = LeftOut { owner: owner.to_owned(), path: path.to_owned(), reason: Reason::Secret };
            assert!(left.contains(&found), "{found:?} not in {left:?}");
        };
        secret_at("shell", "lockscreen.greeting_text");
        secret_at("shell", "shell.launcher.pinned[1]");
        secret_at("shell", "widget.<key>");
        secret_at("files", "files/config/theme-overrides.toml#colors.note");
        secret_at("files", "files/data/themes/plain.txt");
        assert_eq!(left.iter().filter(|item| item.reason == Reason::Private).count(), 1);
    }
}

#[test]
fn a_secret_named_by_its_key_is_left_out() {
    let dir = tempfile::tempdir().unwrap();
    let compositor = table("[environment]\nGITHUB_TOKEN = 'abcdefgh'\nEDITOR = 'vim'");
    let (setup, _) = built(dir.path(), &chosen(&[("compositor", compositor)]), all());
    assert_eq!(setup.trees["compositor"], table("environment.EDITOR = 'vim'"));
}

fn compositor_commands() -> Table {
    table(
        r#"
        [keybinds]
        "Mod+Return" = "spawn kitty"
        "Mod+Q" = "close"
        "Mod+E" = { action = "spawn nautilus", repeat = true }
        "Mod+F" = { action = "fullscreen", repeat = false }
        [hot_corners.top_left]
        action = "exec notify"
        delay_ms = 90
        enabled = true
        [environment]
        LANG_MARK = "planted-environment"
        "#,
    )
}

#[test]
fn commands_are_off_unless_named_and_take_their_shortcut_along() {
    let dir = tempfile::tempdir().unwrap();
    let mut inputs = chosen(&[("compositor", compositor_commands())]);
    let (setup, left) = built(dir.path(), &inputs, default_parts());
    let expected = table("[keybinds]\n'Mod+Q' = 'close'\n'Mod+F' = { action = 'fullscreen', repeat = false }");
    assert_eq!(setup.trees["compositor"], expected);
    // The same settings as shipped defaults: the lock leaves the commands out too.
    inputs.merged.clear();
    assert_eq!(built(dir.path(), &inputs, default_parts()).0.lock["compositor"], expected);
    inputs.merged = inputs.full.clone();
    let commands: Vec<&str> =
        left.iter().filter(|item| item.reason == Reason::Command).map(|item| item.path.as_str()).collect();
    assert_eq!(
        commands,
        ["environment.LANG_MARK", "hot_corners.top_left.action", "keybinds.Mod+E.action", "keybinds.Mod+Return"]
    );
    let bytes = all_bytes(&setup, dir.path());
    for word in ["spawn", "exec", "planted-environment"] {
        assert!(!holds(&bytes, word), "{word}");
    }

    let (setup, _) = built(dir.path(), &inputs, all());
    assert_eq!(setup.trees["compositor"], compositor_commands());
}

#[test]
fn a_message_to_our_own_shell_is_not_a_command() {
    let own = [
        "spawn:noctalia msg volume-up",
        "spawn:andromeda-shell msg panel-toggle launcher",
        "spawn noctalia msg  brightness-up 5% a.b:c+d_e",
        "shell:panel-toggle launcher",
        "submap:resize",
    ];
    let commands = [
        "spawn:noctalia msg volume-up; rm x",
        "spawn:noctalia msg config-set a b",
        "spawn:/tmp/noctalia msg volume-up",
        "spawn:noctalia msg volume-up && x",
        "spawn:noctalia msg volume-up | x",
        "spawn:noctalia msg volume-up $X",
        "spawn:noctalia msg volume-up ~/x",
        "spawn:noctalia msg volume-up '1'",
        "spawn:noctalia msg volume-up \"1\"",
        "spawn:noctalia msg volume-up\nx",
        "spawn:noctalia msg volume-up\tx",
        "spawn:noctalia\tmsg volume-up",
        "spawn:noctalia volume-up",
        "spawn:noctalia msg",
        "spawn:kitty msg volume-up",
        "spawn:sh -c noctalia",
        "exec:noctalia msg volume-up",
        "shell:config-set hooks.started x",
        "shell:plugins enable x",
        "shell:volume-up; x",
        "shell:",
        "focus-or-spawn:org.example.App x",
    ];
    let dir = tempfile::tempdir().unwrap();
    for (actions, kept) in [(own.as_slice(), true), (commands.as_slice(), false)] {
        for action in actions {
            let compositor = one("keybinds", Value::Table(one("Mod+N", text(action))));
            let (setup, left) = built(dir.path(), &chosen(&[("compositor", compositor.clone())]), default_parts());
            if kept {
                assert_eq!(setup.trees["compositor"], compositor, "{action:?}");
                assert_eq!(left, [], "{action:?}");
            } else {
                assert!(setup.trees.is_empty(), "{action:?} was carried");
                assert_eq!(left.iter().map(|item| item.reason).collect::<Vec<_>>(), [Reason::Command], "{action:?}");
            }
        }
    }
}

#[test]
fn a_bar_gesture_with_an_unlisted_message_is_a_command() {
    let dir = tempfile::tempdir().unwrap();
    for (action, kept) in [
        ("none", true),
        ("panel-toggle control-center detail-wifi", true),
        ("volume-up", true),
        ("exec x", false),
        ("config-set hooks.started x", false),
        ("plugins enable x", false),
        ("volume-up\nplugins enable x", false),
    ] {
        for owner in ["bar", "widget"] {
            let gestures = one("actions", Value::Table(one("left_click", text(action))));
            let shell = one(owner, Value::Table(one("main", Value::Table(gestures))));
            let (setup, left) = built(dir.path(), &chosen(&[("shell", shell.clone())]), default_parts());
            assert_eq!(setup.trees.get("shell"), kept.then_some(&shell), "{owner} {action:?}");
            let reasons: Vec<_> = left.iter().map(|item| item.reason).collect();
            assert_eq!(reasons, if kept { vec![] } else { vec![Reason::Command] }, "{owner} {action:?}");
        }
    }
}

#[test]
fn a_command_goes_whole_or_not_at_all() {
    let dir = tempfile::tempdir().unwrap();
    let token = format!("ghp_{}", "Zq7".repeat(12));
    let argv = |last: &str| {
        let list = Value::Array(vec![text("upload"), text("--with"), text(last), text("file")]);
        one("shell", Value::Table(one("clipboard_image_action_command", list)))
    };
    let (setup, _) = built(dir.path(), &chosen(&[("shell", argv("care"))]), all());
    assert_eq!(setup.trees["shell"], argv("care"));
    let (setup, left) = built(dir.path(), &chosen(&[("shell", argv(&token))]), all());
    assert!(setup.trees.is_empty() && setup.lock.is_empty(), "a shorter command was carried: {:?}", setup.trees);
    assert_eq!(left.iter().map(|item| item.reason).collect::<Vec<_>>(), [Reason::Secret]);
}

#[test]
fn a_table_whose_action_is_refused_goes_with_it() {
    let dir = tempfile::tempdir().unwrap();
    let home = dir.path().join("zeldauser");
    std::fs::create_dir(&home).unwrap();
    for (action, reason) in
        [(format!("focus {}/x", home.display()), Reason::Home), ("focus password=hunter22".to_owned(), Reason::Secret)]
    {
        let bind =
            Table::from_iter([("action".to_owned(), text(&action)), ("repeat".to_owned(), Value::Boolean(true))]);
        let mut keybinds = one("Mod+X", Value::Table(bind));
        keybinds.insert("Mod+Q".to_owned(), text("close"));
        let compositor = one("keybinds", Value::Table(keybinds));
        let (setup, left) = built(&home, &chosen(&[("compositor", compositor)]), all());
        assert_eq!(setup.trees["compositor"], table("keybinds.'Mod+Q' = 'close'"));
        assert_eq!(left.iter().map(|item| item.reason).collect::<Vec<_>>(), [reason]);
    }
}

#[test]
fn the_lock_holds_only_what_the_user_did_not_choose() {
    let dir = tempfile::tempdir().unwrap();
    let token = format!("ghp_{}", "Zq7".repeat(12));
    let chosen_by_user = format!(
        r#"
        [appearance]
        corner_radius = 8
        [layout]
        extent_presets = [1]
        [keybinds]
        "Mod+Return" = "spawn kitty"
        "Mod+F" = {{ action = "fullscreen" }}
        [environment]
        EDITOR = "{token}"
        "#
    );
    let defaults = r#"
        [appearance]
        border_width = 2
        [keybinds]
        "Mod+Q" = "close"
        [hot_corners.top_left]
        delay_ms = 90
        "#;
    let mut full = table(&chosen_by_user);
    for (name, value) in table(defaults) {
        match (full.get_mut(&name), value) {
            (Some(Value::Table(held)), Value::Table(more)) => held.extend(more),
            (_, value) => drop(full.insert(name, value)),
        }
    }
    let mut inputs = chosen(&[("compositor", table(&chosen_by_user))]);
    inputs.full = common::trees(&[("compositor", full)]);
    let (setup, _) = built(dir.path(), &inputs, default_parts());
    assert_eq!(setup.lock["compositor"], table(defaults));
    let carried = "appearance.corner_radius = 8\nlayout.extent_presets = [1]\nkeybinds.'Mod+F'.action = 'fullscreen'";
    assert_eq!(setup.trees["compositor"], table(carried));
}

#[test]
fn a_choice_is_taken_out_of_the_lock_under_its_own_screen_name() {
    let dir = tempfile::tempdir().unwrap();
    let mut inputs = chosen(&[("compositor", table("output.eDP-1.scale = 2"))]);
    inputs.full = common::trees(&[("compositor", table("output.eDP-1 = { scale = 2, focus_at_startup = true }"))]);
    let (setup, _) = built(dir.path(), &inputs, all());
    assert_eq!(setup.lock["compositor"], table("output.'screen:built-in'.focus_at_startup = true"));
}

#[test]
fn the_shells_version_travels_in_the_head_and_the_full_form_need_not_name_it() {
    let dir = tempfile::tempdir().unwrap();
    let mut inputs = chosen(&[("shell", table("config_version = 26\ndock.enabled = true"))]);
    inputs.full = common::trees(&[("shell", table("dock.enabled = true\ndock.position = 'left'"))]);
    let (setup, left) = built(dir.path(), &inputs, all());
    assert_eq!(setup.head.version["shell"], 26);
    assert_eq!(setup.trees["shell"], table("dock.enabled = true"));
    assert_eq!(setup.lock["shell"], table("dock.position = 'left'"));
    assert_eq!(left, []);
}

fn base64(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::new();
    for group in bytes.chunks(3) {
        let bits = (0..3).fold(0, |bits, at| bits << 8 | usize::from(group.get(at).copied().unwrap_or(0)));
        for at in 0..4 {
            out.push(if at <= group.len() { char::from(DIGITS[bits >> (18 - 6 * at) & 63]) } else { '=' });
        }
    }
    out
}

/// Gives the SVG as a wallpaper and as a theme file, and says why each stayed behind.
fn svg_left_out(svg: &str) -> Vec<Reason> {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.svg"), svg).unwrap();
    let mut inputs = chosen(&[("shell", table("wallpaper.default.path = '~/a.svg'"))]);
    inputs.files = vec![RawFile { name: "files/data/themes/b.svg".into(), bytes: svg.as_bytes().to_vec() }];
    let (setup, left) = built(dir.path(), &inputs, all());
    assert_eq!(setup.files.len() + left.len(), 2, "{svg}: {left:?}");
    left.iter().map(|item| item.reason).collect()
}

#[test]
fn an_svg_is_carried_only_with_pictures_inside_that_carry_no_details() {
    let image = |data: &str| format!("<svg><image href=\"data:image/png;base64,{data}\"/></svg>");
    let clean_png = png("pixel data: Sample 0123456789 of some Length");
    let data = base64(&clean_png);
    // Base64 of picture data reads like a random key.
    assert!(secret(&data));
    let jfif = [&[0xFF, 0xD8, 0xFF, 0xE0, 0, 16][..], b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0", &[0xFF, 0xD9]].concat();
    let lines: Vec<&str> = data.as_bytes().chunks(20).map(|line| std::str::from_utf8(line).unwrap()).collect();
    let wrapped = format!("data:image/png;base64,{}\n  {}", lines[0], lines[1..].join("&#10;\n\t"));
    for svg in [
        image(&data),
        image(&base64(&jfif)),
        format!("<svg><image xlink:href='{wrapped}'/></svg>"),
        format!("<svg><style>a {{ b: url(data:image/png;charset=utf-8;base64,{data}) }}</style></svg>"),
    ] {
        assert_eq!(svg_left_out(&svg), [], "{svg}");
    }

    let exif = [&[0xFF, 0xD8, 0xFF, 0xE1, 0, 12][..], b"Exif\0\0here", &[0xFF, 0xD9]].concat();
    let named = [&clean_png[..33], &common::chunk(*b"tEXt", b"taken here"), &clean_png[33..]].concat();
    for hidden in [exif, named, clean_png[..40].to_vec()] {
        let hidden = base64(&hidden);
        let (start, end) = hidden.split_at(hidden.len() / 2);
        for svg in [image(&hidden), image(&format!("{start}\n {end}"))] {
            assert_eq!(svg_left_out(&svg), [Reason::Details; 2], "{svg}");
        }
    }

    let token = format!("ghp_{}", "Zq7".repeat(12));
    let unknown = base64(b"wOF2 Font bytes 0123456789 no Picture at all, of some Length");
    for svg in [
        format!("<svg><image href=\"data:image/png;base64,{data}\" id=\"{token}\"/></svg>"),
        format!("<svg><image href=\"data:image/png;base64,{data} {token}\"/></svg>"),
        format!("<svg><desc>data:image/png;base64,{data}\n{token}</desc></svg>"),
        format!("<svg><desc>{data}</desc></svg>"),
        format!("<svg><style>a {{ b: url(data:font/woff2;base64,{unknown}) }}</style></svg>"),
        image(&base64(format!("<svg><desc>{data}</desc></svg>").as_bytes())),
    ] {
        assert_eq!(svg_left_out(&svg), [Reason::Secret; 2], "{svg}");
    }
}

#[test]
fn a_shortcut_goes_with_its_release_action() {
    let dir = tempfile::tempdir().unwrap();
    let compositor = table(
        r#"
        [keybinds]
        "Mod+V" = { action = "spawn:noctalia msg mic-mute", release_action = "spawn unmute" }
        "Mod+Q" = "close"
        "#,
    );
    let inputs = chosen(&[("compositor", compositor.clone())]);
    let (setup, _) = built(dir.path(), &inputs, default_parts());
    assert_eq!(setup.trees["compositor"], table("keybinds.'Mod+Q' = 'close'"));
    let (setup, _) = built(dir.path(), &inputs, all());
    assert_eq!(setup.trees["compositor"], compositor);
}

/// Entries that run their `command`, beside entries that do not need one.
fn command_entries(command: &str) -> Table {
    table(&format!(
        r#"
        [hot_corners.top_left]
        action = "command"
        command = "{command}"
        [idle.behavior.away]
        action = "command"
        command = "{command}"
        timeout = 60
        [idle.behavior.empty]
        action = "command"
        command = ""
        timeout = 30
        [idle.behavior.absent]
        action = "command"
        timeout = 40
        [idle.behavior.off]
        action = "lock"
        command = "{command}"
        timeout = 90
        [[shell.session.actions]]
        action = "command"
        command = "{command}"
        label = "run"
        [[shell.session.actions]]
        action = "lock"
        label = "lock"
        "#
    ))
}

#[test]
fn an_entry_that_runs_a_command_goes_without_it() {
    let dir = tempfile::tempdir().unwrap();
    let without = table(
        r#"
        [idle.behavior.empty]
        action = "command"
        timeout = 30
        [idle.behavior.absent]
        action = "command"
        timeout = 40
        [idle.behavior.off]
        action = "lock"
        timeout = 90
        [[shell.session.actions]]
        action = "lock"
        label = "lock"
        "#,
    );
    let no_commands: BTreeSet<Part> = Part::ALL.into_iter().filter(|&part| part != Part::Command).collect();
    let inputs = chosen(&[("shell", command_entries("notify-send hi"))]);
    let (setup, _) = built(dir.path(), &inputs, no_commands);
    assert_eq!(setup.trees["shell"], without);
    let (setup, _) = built(dir.path(), &inputs, all());
    assert_eq!(setup.trees["shell"], command_entries("notify-send hi"));

    // A refused command does the same as commands that are off.
    let inputs = chosen(&[("shell", command_entries("login password=hunter22"))]);
    let (setup, _) = built(dir.path(), &inputs, all());
    let mut kept = without;
    kept["idle"]["behavior"]["empty"].as_table_mut().unwrap().insert("command".to_owned(), text(""));
    assert_eq!(setup.trees["shell"], kept);
}

#[test]
fn an_unknown_key_is_left_out_and_named() {
    let dir = tempfile::tempdir().unwrap();
    let shell = table("[dock]\nposition = 'left'\nbrand_new = 'planted-unknown'");
    let (setup, left) = built(dir.path(), &chosen(&[("shell", shell)]), all());
    assert_eq!(setup.trees["shell"], table("dock.position = 'left'"));
    let unknown = LeftOut { owner: "shell".into(), path: "dock.brand_new".into(), reason: Reason::Unknown };
    assert_eq!(left, [unknown]);
    assert!(!holds(&all_bytes(&setup, dir.path()), "planted-unknown"));
}

fn home_setup(home: &Path) -> (Table, Table) {
    let home = home.to_str().unwrap();
    let compositor = table(&format!(
        r#"
        [output.eDP-1]
        scale = 2
        [output.DP-10]
        scale = 1
        [output.DP-2]
        scale = 1
        focus_at_startup = true
        [[window_rule]]
        default_workspace = "one"
        [window_rule.match]
        title = "notes in {home}/x"
        [keybinds]
        "Mod+Return" = "spawn {home}/bin/run"
        "#
    ));
    let shell = table(&format!(
        r#"
        [hooks]
        started = "{home}/bin/run --dir={home}/work {home}"
        [dock.monitor.first]
        match = "eDP-1"
        [dock.monitor."DP-2"]
        match = "DP-10"
        [shell.screenshot]
        directory = "{home}/Shots"
        [lockscreen]
        greeting_text = "see {home}/x"
        [lockscreen_widgets]
        widget_order = ["lockscreen-login-box@eDP-1"]
        [lockscreen_widgets.widget."lockscreen-login-box@eDP-1"]
        id = "lockscreen-login-box@eDP-1"
        output = "DP-2"
        "#
    ));
    (compositor, shell)
}

#[test]
fn screens_get_roles_and_the_home_folder_is_a_tilde() {
    let dir = tempfile::tempdir().unwrap();
    let home = dir.path().join("zeldauser");
    std::fs::create_dir(&home).unwrap();
    let (compositor, shell) = home_setup(&home);
    let inputs = chosen(&[("compositor", compositor), ("shell", shell)]);
    let (setup, left) = built(&home, &inputs, all());

    let compositor = &setup.trees["compositor"];
    let outputs: Vec<&String> = compositor["output"].as_table().unwrap().keys().collect();
    assert_eq!(outputs, ["screen:built-in", "screen:other-1", "screen:other-2"]);
    assert_eq!(compositor["output"]["screen:other-1"]["focus_at_startup"].as_bool(), Some(true));
    assert_eq!(compositor["keybinds"]["Mod+Return"].as_str(), Some("spawn $HOME/bin/run"));
    let shell = &setup.trees["shell"];
    assert_eq!(shell["hooks"]["started"].as_str(), Some("~/bin/run --dir=$HOME/work $HOME"));
    let monitors = &shell["dock"]["monitor"];
    assert_eq!(monitors["first"]["match"].as_str(), Some("screen:built-in"));
    assert_eq!(monitors["screen:other-1"]["match"].as_str(), Some("screen:other-2"));
    assert_eq!(shell["shell"]["screenshot"]["directory"].as_str(), Some("~/Shots"));
    let login = "lockscreen-login-box@screen:built-in";
    assert_eq!(shell["lockscreen_widgets"]["widget_order"][0].as_str(), Some(login));
    assert_eq!(shell["lockscreen_widgets"]["widget"][login]["id"].as_str(), Some(login));
    assert_eq!(shell["lockscreen_widgets"]["widget"][login]["output"].as_str(), Some("screen:other-1"));
    assert_eq!(setup.head.screens["screen:built-in"], "eDP-1");
    assert_eq!(setup.head.screens["screen:other-1"], "DP-2");

    let at_home: Vec<&str> =
        left.iter().filter(|item| item.reason == Reason::Home).map(|item| item.path.as_str()).collect();
    assert_eq!(at_home, ["window_rule[0].match.title", "lockscreen.greeting_text"]);
    let bytes = all_bytes(&setup, dir.path());
    assert!(!holds(&bytes, home.to_str().unwrap()) && !holds(&bytes, "zeldauser"));

    let (setup, _) = built(&home, &inputs, default_parts());
    assert!(setup.head.screens.is_empty(), "screen names travel only with this computer");
}

#[test]
fn without_a_built_in_screen_the_first_one_is_main() {
    let dir = tempfile::tempdir().unwrap();
    let compositor = table("[output.HDMI-A-1]\nscale = 1\n[output.DP-1]\nscale = 1");
    let (setup, _) = built(dir.path(), &chosen(&[("compositor", compositor)]), [Part::Machine].into());
    assert_eq!(setup.head.screens["screen:main"], "DP-1");
    assert_eq!(setup.head.screens["screen:other-1"], "HDMI-A-1");
}

#[test]
fn pictures_under_home_are_packed_once() {
    let dir = tempfile::tempdir().unwrap();
    let home = dir.path().join("zeldauser");
    let pictures = home.join("Pictures");
    std::fs::create_dir_all(&pictures).unwrap();
    std::fs::write(pictures.join("a.png"), png("same picture")).unwrap();
    std::fs::write(pictures.join("copy.PNG"), png("same picture")).unwrap();
    std::fs::write(pictures.join("drawing.svg"), format!("<svg name='{}'/>", home.display())).unwrap();
    std::fs::File::create(pictures.join("huge.png")).unwrap().set_len((50 << 20) + 1).unwrap();
    std::fs::write(dir.path().join("outside.png"), "not under home").unwrap();
    std::os::unix::fs::symlink(dir.path().join("outside.png"), pictures.join("way-out.png")).unwrap();
    let at = |name: &str| format!("{}/Pictures/{name}", home.display());
    let shell = table(&format!(
        r#"
        [wallpaper]
        default = {{ path = "{}" }}
        favorite = ["~/Pictures/copy.PNG", "{}", "{}", "{}", "{}"]
        "#,
        at("a.png"),
        at("drawing.svg"),
        at("huge.png"),
        at("way-out.png"),
        at("gone.png"),
    ));
    let (setup, left) = built(&home, &chosen(&[("shell", shell)]), all());
    let images: Vec<&String> = setup.files.keys().collect();
    assert_eq!(images.len(), 1);
    let packed = format!("setup:{}", images[0]);
    let wallpaper = &setup.trees["shell"]["wallpaper"];
    assert_eq!(wallpaper["default"]["path"].as_str(), Some(packed.as_str()));
    let favorite: Vec<&str> = wallpaper["favorite"].as_array().unwrap().iter().filter_map(Value::as_str).collect();
    assert_eq!(favorite, [packed.as_str(), "~/Pictures/way-out.png", "~/Pictures/gone.png"]);
    let reasons: Vec<Reason> = left.iter().map(|item| item.reason).collect();
    assert_eq!(reasons, [Reason::Home, Reason::TooLarge]);
    let bytes = all_bytes(&setup, dir.path());
    assert!(holds(&bytes, "same picture") && !holds(&bytes, "not under home") && !holds(&bytes, "zeldauser"));
}

#[test]
fn a_whole_file_keeps_its_bytes_unless_something_must_go() {
    let dir = tempfile::tempdir().unwrap();
    let home = dir.path().join("zeldauser");
    std::fs::create_dir(&home).unwrap();
    let plain = "# my colours\naccent = '#112233'\n";
    let pathy = format!("dir = '{0}/themes'\nbad = 'x {0}'\n", home.display());
    let mut inputs = chosen(&[]);
    let file = |name: &str, text: &str| RawFile { name: name.to_owned(), bytes: text.as_bytes().to_vec() };
    inputs.files = vec![
        file("files/config/theme-overrides.toml", plain),
        file("files/data/themes/paths.toml", &pathy),
        file("files/data/themes/notes.txt", &pathy),
        file("files/config/system-rules.toml", "a = 1\n"),
    ];
    let (setup, _) = built(&home, &inputs, default_parts());
    let names: Vec<&String> = setup.files.keys().collect();
    assert_eq!(names, ["files/config/theme-overrides.toml", "files/data/themes/paths.toml"]);
    let bytes = all_bytes(&setup, dir.path());
    assert!(holds(&bytes, plain) && holds(&bytes, "dir = \"~/themes\""));
    assert!(!holds(&bytes, "zeldauser"));
}
