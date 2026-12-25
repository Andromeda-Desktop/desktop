#![allow(clippy::unwrap_used)]

use andromeda_setup::Fail;
use andromeda_setup::apps::{Apps, Here, MAX_NAMES, flatpak_list, missing};
use std::collections::{BTreeSet, HashSet};
use std::fmt::Write as _;
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::time::Duration;
use toml::{Table, Value};

#[derive(Default)]
struct Package<'a> {
    name: &'a str,
    reason: Option<&'a str>,
    depends: &'a [&'a str],
    provides: &'a [&'a str],
    files: &'a [&'a str],
}

/// Writes a package as pacman keeps it, with its files; a `.desktop` file is a visible entry.
fn install(root: &Path, package: &Package) {
    let entry = root.join("var/lib/pacman/local").join(format!("{}-1.0-1", package.name));
    std::fs::create_dir_all(&entry).unwrap();
    let mut desc = format!("%NAME%\n{}\n\n%VERSION%\n1.0-1\n\n", package.name);
    for (key, values) in [("DEPENDS", package.depends), ("PROVIDES", package.provides)] {
        if !values.is_empty() {
            write!(desc, "%{key}%\n{}\n\n", values.join("\n")).unwrap();
        }
    }
    if let Some(reason) = package.reason {
        write!(desc, "%REASON%\n{reason}\n\n").unwrap();
    }
    std::fs::write(entry.join("desc"), desc).unwrap();
    std::fs::write(entry.join("files"), format!("%FILES%\n{}\n\n", package.files.join("\n"))).unwrap();
    for file in package.files.iter().filter(|f| f.ends_with(".desktop")) {
        write(root, file, "[Desktop Entry]\nName=x\n[Desktop Action new]\nNoDisplay=true\n");
    }
}

fn write(root: &Path, file: &str, text: &str) {
    let path = root.join(file);
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, text).unwrap();
}

fn names(items: &[&str]) -> BTreeSet<String> {
    items.iter().map(|s| (*s).to_owned()).collect()
}

fn sync(items: &[&str]) -> HashSet<String> {
    items.iter().map(|s| (*s).to_owned()).collect()
}

fn command<'a>(name: &'a str, files: &'a [&'a str]) -> Package<'a> {
    Package { name, files, ..Package::default() }
}

#[test]
fn lists_the_apps_and_tools_installed_on_purpose() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let gimp = &["usr/bin/gimp", "usr/share/applications/gimp.desktop"];
    install(root, &command("gimp", gimp));
    let htop = &["usr/bin/", "usr/bin/htop", "usr/share/applications/htop.desktop"];
    install(root, &Package { reason: Some("0"), ..command("htop", htop) });
    write(root, "usr/share/applications/htop.desktop", "[Desktop Entry]\nName=htop\nNoDisplay=true\n");
    install(root, &Package { reason: Some("1"), ..command("pulled", &["usr/share/applications/pulled.desktop"]) });
    install(root, &command("ttf-nice", &["usr/bin/", "usr/share/fonts/nice.ttf"]));
    install(root, &command("nested-only", &["usr/share/applications/kde/x.desktop"]));
    install(root, &command("my-helper", &["usr/bin/my-helper"]));
    install(root, &command("my-app", &["usr/share/applications/my-app.desktop"]));
    install(root, &command("my-font", &["usr/share/fonts/mine.ttf"]));
    install(root, &command("Shouting", &["usr/bin/shouting"]));

    let listing = "org.gimp.GIMP\tflathub\ncom.example.Beta\tflathub-beta\norg.odd\tflathub\n";
    let here = Here::read(root, listing).unwrap();
    let found = here.apps(&sync(&["gimp", "htop", "pulled", "ttf-nice", "nested-only", "Shouting"])).unwrap();
    assert!(here.arch());
    assert_eq!(found.apps.repo, names(&["gimp"]));
    assert_eq!(found.apps.tools, names(&["htop"]));
    assert_eq!(found.apps.aur, names(&["my-app", "my-helper"]));
    assert_eq!(found.apps.flatpak, names(&["org.gimp.GIMP"]));
    assert_eq!(found.unusable, names(&["Shouting", "org.odd"]));
}

#[test]
fn leaves_out_andromeda_the_base_system_and_what_belongs_to_the_computer() {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    let bin = &["usr/bin/x"];
    install(root, &Package { name: "andromeda", depends: &["shell-part>=2", "player=1"], ..Package::default() });
    install(root, &Package { depends: &["deep"], ..command("shell-part", bin) });
    install(root, &command("deep", bin));
    install(root, &Package { provides: &["player=1"], ..command("mpv", bin) });
    install(root, &Package { name: "base", depends: &["bash"], ..Package::default() });
    install(root, &command("bash", bin));
    install(root, &Package { name: "base-devel", depends: &["gcc"], ..Package::default() });
    install(root, &command("gcc", bin));
    install(root, &command("andromeda-extra", bin));
    for name in [
        "linux-zen",
        "intel-ucode",
        "v4l2loopback-dkms",
        "nvidia-utils",
        "mesa-utils",
        "vulkan-tools",
        "xf86-video-intel",
        "sof-firmware",
        "grub",
        "limine-tools",
        "systemd-bootctl-helper",
        "efibootmgr",
        "mkinitcpio",
        "dracut-hook",
    ] {
        install(root, &command(name, bin));
    }
    install(root, &command("kept", bin));

    let found = Here::read(root, "").unwrap().apps(&sync(&[])).unwrap();
    assert_eq!(found.apps, Apps { aur: names(&["kept"]), ..Apps::default() });
}

#[test]
fn missing_is_what_neither_a_package_nor_a_provision_covers() {
    let dir = tempfile::tempdir().unwrap();
    install(dir.path(), &Package { provides: &["vim=9.1"], ..command("gvim", &[]) });
    install(dir.path(), &Package { reason: Some("1"), ..command("jq", &[]) });
    let here = Here::read(dir.path(), "org.gimp.GIMP\tfedora\n").unwrap();
    let file = Apps {
        repo: names(&["vim", "gimp"]),
        tools: names(&["jq", "ripgrep"]),
        aur: names(&["gvim", "paru"]),
        flatpak: names(&["org.gimp.GIMP", "org.blender.Blender"]),
    };
    let expected = Apps {
        repo: names(&["gimp"]),
        tools: names(&["ripgrep"]),
        aur: names(&["paru"]),
        flatpak: names(&["org.blender.Blender"]),
    };
    assert_eq!(missing(&file, &here), expected);
}

#[test]
fn without_pacman_only_flatpak_is_read() {
    let dir = tempfile::tempdir().unwrap();
    let here = Here::read(dir.path(), "org.gimp.GIMP\tflathub\n").unwrap();
    assert!(!here.arch());
    let found = here.apps(&sync(&[])).unwrap();
    assert_eq!(found.apps, Apps { flatpak: names(&["org.gimp.GIMP"]), ..Apps::default() });
    let file = Apps { repo: names(&["gimp"]), ..Apps::default() };
    assert_eq!(missing(&file, &here), file);
}

#[test]
fn a_missing_flatpak_program_is_told_apart_from_one_that_fails_or_does_not_answer() {
    let dir = tempfile::tempdir().unwrap();
    let limit = Duration::from_secs(10);
    assert_eq!(flatpak_list(&dir.path().join("flatpak"), limit).unwrap(), None);
    assert!(flatpak_list(Path::new("false"), limit).is_err());
    let slow = dir.path().join("slow");
    std::fs::write(&slow, "#!/bin/sh\nexec sleep 5\n").unwrap();
    std::fs::set_permissions(&slow, std::fs::Permissions::from_mode(0o755)).unwrap();
    let error = flatpak_list(&slow, Duration::from_millis(100)).unwrap_err();
    assert_eq!(error.downcast::<Fail>().unwrap().code, "owner-timeout");
}

fn list(key: &str, items: Vec<Value>) -> Table {
    Table::from_iter([(key.to_owned(), Value::Array(items))])
}

fn refused(table: &Table) -> &'static str {
    Apps::from_table(table).unwrap_err().code
}

#[test]
fn takes_the_lists_of_a_file_and_refuses_any_other_name() {
    let table: Table = toml::from_str(
        "repo = ['zed', 'gtk4', 'libc++', 'gimp']\ntools = ['a@1.2_x']\naur = []\nflatpak = ['org.gimp.GIMP', 'a-b.c_d.E2']",
    )
    .unwrap();
    let apps = Apps::from_table(&table).unwrap();
    assert_eq!(apps.repo.iter().collect::<Vec<_>>(), ["gimp", "gtk4", "libc++", "zed"]);
    assert_eq!(apps.tools, names(&["a@1.2_x"]));
    assert_eq!(apps.flatpak, names(&["org.gimp.GIMP", "a-b.c_d.E2"]));

    let long = "a".repeat(129);
    for key in ["repo", "tools", "aur"] {
        for name in ["", "-Syu", ".x", "core/bash", "../x", "a b", "a;b", "a\nb", "Gimp", "https://x", &long] {
            assert_eq!(refused(&list(key, vec![name.into()])), "bad-setup", "{key} {name}");
        }
    }
    for id in ["", "org.gimp", "org..GIMP", "org.gimp.", "org.gimp.GIMP/x86_64", "org.gimp.GIMP --system", "a.b.ç"] {
        assert_eq!(refused(&list("flatpak", vec![id.into()])), "bad-setup", "{id}");
    }
    let many = |n: usize| (0..n).map(|i| Value::String(format!("p{i}"))).collect::<Vec<_>>();
    assert_eq!(Apps::from_table(&list("repo", many(MAX_NAMES))).unwrap().repo.len(), 2000);
    assert_eq!(refused(&list("repo", many(MAX_NAMES + 1))), "bad-setup");
    assert_eq!(refused(&list("repo", vec![1.into()])), "bad-setup");
    assert_eq!(refused(&Table::from_iter([("repo".to_owned(), "gimp".into())])), "bad-setup");
    assert_eq!(refused(&list("snap", vec![])), "bad-setup");
}
