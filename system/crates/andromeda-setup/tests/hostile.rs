#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::disk::Disk;
use andromeda_setup::file;
use andromeda_setup::gather::sha256;
use andromeda_setup::switch::{Apply, Parts};
use andromeda_setup::{Fail, Part, Reason};
use common::desktop::Desktop;
use common::{all, built, chosen, code, png, read, table};
use std::path::{Path, PathBuf};
use tar::{EntryType, Header};

const HEAD: &str = "[setup]\nformat = 1\nname = 'x'\nandromeda = 'andromeda v1'\nparts = ['look']\n[setup.version]\n";

fn lock(files: &[(&str, &[u8])]) -> Vec<u8> {
    let lines: Vec<String> =
        files.iter().map(|(name, bytes)| format!("\"{name}\" = \"{}\"\n", sha256(bytes))).collect();
    format!("[files]\n{}", lines.concat()).into_bytes()
}

fn header(kind: EntryType, size: u64) -> Header {
    let mut header = Header::new_gnu();
    header.set_entry_type(kind);
    header.set_size(size);
    header.set_mode(0o644);
    header
}

/// Writes an entry whose name is put in the header as it is, however wrong.
fn raw_entry(builder: &mut tar::Builder<Vec<u8>>, name: &[u8], kind: EntryType, bytes: &[u8]) {
    let mut header = header(kind, bytes.len() as u64);
    header.as_mut_bytes()[..name.len()].copy_from_slice(name);
    header.set_cksum();
    builder.append(&header, bytes).unwrap();
}

fn save(dir: &Path, bytes: &[u8]) -> PathBuf {
    let path = dir.join("hostile.andromeda-setup");
    std::fs::write(&path, bytes).unwrap();
    path
}

/// A setup that is right in every way, with `extra` entries listed in the lock.
fn tar_of(head: &str, extra: &[(&str, &[u8])]) -> Vec<u8> {
    let mut listed: Vec<(&str, &[u8])> = vec![("setup.toml", head.as_bytes())];
    listed.extend(extra);
    let lock = lock(&listed);
    let mut builder = tar::Builder::new(Vec::new());
    raw_entry(&mut builder, b"setup.toml", EntryType::Regular, head.as_bytes());
    raw_entry(&mut builder, b"setup.lock", EntryType::Regular, &lock);
    for (name, bytes) in extra {
        builder.append_data(&mut header(EntryType::Regular, bytes.len() as u64), name, *bytes).unwrap();
    }
    builder.into_inner().unwrap()
}

fn with_entry(name: &[u8], kind: EntryType, bytes: &[u8]) -> Vec<u8> {
    let mut tar = tar_of(HEAD, &[]);
    tar.truncate(tar.len() - 1024);
    let mut builder = tar::Builder::new(tar);
    raw_entry(&mut builder, name, kind, bytes);
    builder.into_inner().unwrap()
}

#[track_caller]
fn refused(bytes: &[u8], expected: &str) {
    let dir = tempfile::tempdir().unwrap();
    assert_eq!(code(&save(dir.path(), bytes)), expected);
}

const OWN_HEAD: &str =
    "[setup]\nformat = 1\nname = 'x'\nandromeda = 'andromeda v1'\nparts = ['files']\n[setup.version]\n";

fn only_own_files() -> Apply {
    Apply { parts: Parts::Named([Part::Files].into()), ..Apply::default() }
}

/// A setup with these own files, written beside home.
fn own_setup_of(desktop: &Desktop, names: &[&str]) -> PathBuf {
    let files: Vec<(&str, &[u8])> = names.iter().map(|name| (*name, &b"theirs\n"[..])).collect();
    let path = desktop.path("own.andromeda-setup");
    std::fs::write(&path, tar_of(OWN_HEAD, &files)).unwrap();
    path
}

#[test]
fn own_files_stay_out_of_private_places_and_never_go_through_a_link() {
    let desktop = Desktop::empty();
    desktop.write("home/.ssh/config", "mine\n");
    desktop.write("elsewhere/a", "mine\n");
    std::os::unix::fs::symlink(desktop.path("home/.ssh"), desktop.path("home/keys")).unwrap();
    std::os::unix::fs::symlink(desktop.path("elsewhere"), desktop.path("home/away")).unwrap();
    desktop.write("home/stuff/a", "mine\n");
    std::os::unix::fs::symlink(desktop.path("home/stuff"), desktop.path("home/inside")).unwrap();
    let path = own_setup_of(
        &desktop,
        &[
            "files/home/.ssh/config",
            "files/home/.config/andromeda/release-key",
            "files/home/.config/autostart/x.desktop",
            "files/home/.config/environment.d/x.conf",
            "files/home/.local/share/dbus-1/services/x.service",
            "files/home/.local/share/systemd/user/x.service.d/override.conf",
            "files/home/keys/config",
            "files/home/away/a",
            "files/home/inside/a",
            "files/home/x/.git/hooks/post-commit",
            "files/home/fine.txt",
            "files/home/.claude/settings.json",
            "files/home/.config/gh/hosts.yml",
            "files/home/vault.KDBX",
            "files/home/work/id_ed25519_work",
            "files/home/work/id_ed25519.pub",
        ],
    );
    let disk = Disk::default();
    let report = desktop.setups(&disk).apply(&path, &only_own_files()).unwrap();
    let left: Vec<(&str, Reason)> = report.left_out.iter().map(|item| (item.path.as_str(), item.reason)).collect();
    assert_eq!(
        left,
        [
            ("files/home/.claude/settings.json", Reason::Private),
            ("files/home/.config/andromeda/release-key", Reason::Private),
            ("files/home/.config/autostart/x.desktop", Reason::Private),
            ("files/home/.config/environment.d/x.conf", Reason::Private),
            ("files/home/.config/gh/hosts.yml", Reason::Private),
            ("files/home/.local/share/dbus-1/services/x.service", Reason::Private),
            ("files/home/.local/share/systemd/user/x.service.d/override.conf", Reason::Private),
            ("files/home/.ssh/config", Reason::Private),
            // What it leads to is outside home.
            ("files/home/away/a", Reason::Private),
            ("files/home/inside/a", Reason::Link),
            ("files/home/keys/config", Reason::Private),
            ("files/home/vault.KDBX", Reason::Private),
            ("files/home/work/id_ed25519_work", Reason::Private),
            ("files/home/x/.git/hooks/post-commit", Reason::Private),
        ]
    );
    // The public half of a key is no key.
    assert_eq!(desktop.read("home/work/id_ed25519.pub").unwrap(), "theirs\n");
    assert_eq!(desktop.read("home/.ssh/config").unwrap(), "mine\n");
    assert_eq!(desktop.read("elsewhere/a").unwrap(), "mine\n");
    assert_eq!(desktop.read("home/stuff/a").unwrap(), "mine\n");
    assert!(!desktop.path("home/.config/andromeda/release-key").exists());
    assert!(!desktop.path("home/.config/autostart").exists() && !desktop.path("home/x").exists());
    assert_eq!(desktop.read("home/fine.txt").unwrap(), "theirs\n");
}

#[test]
fn a_file_where_a_folder_is_stops_the_import_before_it_writes() {
    let desktop = Desktop::empty();
    desktop.write("home/tools", "a file\n");
    desktop.write("home/notes/inside", "a folder\n");
    for name in ["files/home/tools/init.lua", "files/home/notes"] {
        let path = own_setup_of(&desktop, &["files/home/aaa", name]);
        let disk = Disk::default();
        let error = desktop.setups(&disk).apply(&path, &only_own_files()).unwrap_err();
        assert_eq!(error.downcast_ref::<Fail>().map(|fail| fail.code), Some("managed"), "{error:#}");
        assert!(!desktop.path("home/aaa").exists() && desktop.numbers().is_empty(), "{name}");
    }
}

#[test]
fn a_name_no_disk_can_hold_or_that_leaves_home() {
    let desktop = Desktop::empty();
    assert_eq!(code(&own_setup_of(&desktop, &["files/home/a", "files/home/a/b"])), "bad-name");
    for name in ["files/home/../x", "files/home/a/../../x", "files/home//x", "files/home/./x"] {
        refused(&with_entry(name.as_bytes(), EntryType::Regular, b"x"), "bad-name");
    }
}

#[test]
fn a_correct_setup_is_read() {
    let dir = tempfile::tempdir().unwrap();
    let long = format!("files/data/themes/{}/{}.toml", "d".repeat(110), "f".repeat(90));
    let setup = read(&save(dir.path(), &tar_of(HEAD, &[(&long, b"a = 1\n")]))).unwrap();
    assert_eq!(setup.files.keys().collect::<Vec<_>>(), [&long]);
}

#[test]
fn names_outside_the_four_kinds() {
    for name in [
        "../escape",
        "/etc/passwd",
        "files/config/../../escape",
        "files/config/./a",
        "files//a",
        "files/config//a",
        "files/var/a",
        "files/config",
        "images/short.png",
        "images/0123456789abcdef",
        "images/a/0123456789abcdef.png",
        "README",
        "setup.toml/",
        "files/config/a\nb",
        "files/config/a",
        "files/config/hooks",
        "files/config/link.toml",
        "files/config/hooks/.x",
        "files/data/themes/.claude/settings.local.json",
    ] {
        refused(&with_entry(name.as_bytes(), EntryType::Regular, b"x"), "bad-name");
    }
    refused(&with_entry(b"files/config/\xff", EntryType::Regular, b"x"), "bad-name");
    for long in [format!("files/config/{}", "a".repeat(230)), "files/config/a\0b".to_owned()] {
        let mut tar = tar_of(HEAD, &[]);
        tar.truncate(tar.len() - 1024);
        let mut builder = tar::Builder::new(tar);
        raw_entry(&mut builder, b"././@LongLink", EntryType::GNULongName, long.as_bytes());
        raw_entry(&mut builder, b"files/config/a", EntryType::Regular, b"x");
        refused(&builder.into_inner().unwrap(), "bad-name");
    }
}

#[test]
fn anything_but_plain_files() {
    for kind in [EntryType::Symlink, EntryType::Link] {
        refused(&with_entry(b"files/config/a", kind, b""), "link");
    }
    for kind in [EntryType::Fifo, EntryType::Char, EntryType::Block, EntryType::GNUSparse, EntryType::XHeader] {
        refused(&with_entry(b"files/config/a", kind, b""), "special-file");
    }
}

#[test]
fn folders_in_a_tar_are_passed_over() {
    let dir = tempfile::tempdir().unwrap();
    assert!(read(&save(dir.path(), &with_entry(b"files/", EntryType::Directory, b""))).is_ok());
}

#[test]
fn one_name_twice() {
    refused(&with_entry(b"setup.toml", EntryType::Regular, HEAD.as_bytes()), "duplicate");
    refused(&tar_of(HEAD, &[("files/config/hooks/a", b"1"), ("files/config/hooks/a", b"1")]), "duplicate");
}

#[test]
fn too_many_and_too_large() {
    let mut tar = tar_of(HEAD, &[]);
    tar.truncate(tar.len() - 1024);
    let mut builder = tar::Builder::new(tar);
    for index in 0..4999 {
        raw_entry(&mut builder, format!("files/config/{index}").as_bytes(), EntryType::Regular, b"");
    }
    refused(&builder.into_inner().unwrap(), "too-many");

    let big = format!("{HEAD}# {}\n", "x".repeat(4 << 20));
    refused(&tar_of(&big, &[]), "too-large");
    for size in [(600 << 20) + 1, u64::MAX >> 1] {
        let mut tar = tar_of(HEAD, &[]);
        tar.truncate(tar.len() - 1024);
        let mut claimed = header(EntryType::Regular, size);
        claimed.set_path("files/config/a").unwrap();
        claimed.set_cksum();
        tar.extend_from_slice(claimed.as_bytes());
        tar.extend_from_slice(&[0; 1024]);
        refused(&tar, "too-large");
    }
}

#[test]
fn checksums_and_the_list_of_files() {
    let file: (&str, &[u8]) = ("files/config/hooks/a", b"one");
    let good = tar_of(HEAD, &[file]);
    let mut tampered = good.clone();
    let at = tampered.windows(3).position(|w| w == b"one").unwrap();
    tampered[at] = b'O';
    refused(&tampered, "checksum");
    refused(&tar_of(HEAD, &[("images/0123456789abcdef.png", b"not that picture")]), "checksum");
    refused(&with_entry(b"files/config/hooks/b", EntryType::Regular, b"x"), "extra-file");

    let lock = lock(&[("setup.toml", HEAD.as_bytes()), file]);
    let mut builder = tar::Builder::new(Vec::new());
    raw_entry(&mut builder, b"setup.toml", EntryType::Regular, HEAD.as_bytes());
    raw_entry(&mut builder, b"setup.lock", EntryType::Regular, &lock);
    refused(&builder.into_inner().unwrap(), "missing-file");
}

#[test]
fn documents_that_cannot_be_taken() {
    refused(&tar_of(&HEAD.replace("format = 1", "format = 2"), &[]), "newer-format");
    let marks = format!("{HEAD}<<<<<<< ours\n");
    refused(&tar_of(&marks, &[]), "merge-marks");
    refused(&tar_of(HEAD, &[("files/config/hooks/a.toml", b"a = 1\n<<<<<<< HEAD\n")]), "merge-marks");
    let deep = format!("{HEAD}[shell.{}]\n", ["a"; 33].join("."));
    refused(&tar_of(&deep, &[]), "too-deep");
    refused(&tar_of("[setup\n", &[]), "bad-toml");
    refused(&tar_of(&format!("{HEAD}[shell]\na = {}{}\n", "[".repeat(5000), "]".repeat(5000)), &[]), "bad-toml");
    refused(&tar_of("[setup]\nformat = 1\n", &[]), "bad-setup");
    refused(&tar_of(&HEAD.replace("'look'", "'everything'"), &[]), "newer-format");
    refused(&tar_of(&HEAD.replace("'look'", "7"), &[]), "bad-setup");
    refused(&tar_of(&format!("{HEAD}[other]\n"), &[]), "bad-setup");

    let mut builder = tar::Builder::new(Vec::new());
    raw_entry(&mut builder, b"setup.toml", EntryType::Regular, HEAD.as_bytes());
    refused(&builder.into_inner().unwrap(), "no-lock");
    refused(&tar::Builder::new(Vec::new()).into_inner().unwrap(), "not-a-setup");
}

#[test]
fn damaged_and_missing() {
    let mut bytes = tar_of(HEAD, &[]);
    bytes[0] ^= 1;
    refused(&bytes, "damaged");
    refused(&[7; 4096], "damaged");
    let dir = tempfile::tempdir().unwrap();
    assert_eq!(code(&dir.path().join("nothing")), "not-found");
    assert_eq!(code(Path::new("/dev/null")), "not-a-setup");
}

#[test]
fn cut_off_anywhere() {
    let dir = tempfile::tempdir().unwrap();
    let shell = table("[dock]\nposition = 'left'");
    let (setup, _) = built(dir.path(), &chosen(&[("shell", shell)]), all());
    let whole = dir.path().join("whole");
    file::write_tar(&setup, &whole, false).unwrap();
    let bytes = std::fs::read(&whole).unwrap();
    assert!(read(&whole).is_ok());
    for length in (0..bytes.len()).step_by(512).chain([1, bytes.len() - 1]) {
        assert!(read(&save(dir.path(), &bytes[..length])).is_err(), "cut at {length} of {}", bytes.len());
    }
}

/// A folder form on disk that reads cleanly.
fn folder() -> (tempfile::TempDir, PathBuf) {
    let dir = tempfile::tempdir().unwrap();
    let folder = dir.path().join("folder");
    let mut inputs = chosen(&[("shell", table("dock.enabled = true"))]);
    inputs.files = vec![andromeda_setup::filter::RawFile {
        name: "files/data/themes/one/theme.toml".into(),
        bytes: b"a = 1\n".to_vec(),
    }];
    let (setup, _) = built(dir.path(), &inputs, all());
    file::write_folder(&setup, &folder, false).unwrap();
    assert!(read(&folder).is_ok());
    (dir, folder)
}

#[test]
fn a_folder_is_read_as_warily() {
    let (dir, path) = folder();
    let link = path.join("files/link");
    std::os::unix::fs::symlink("/etc/hostname", &link).unwrap();
    assert_eq!(code(&path), "link");
    std::fs::remove_file(&link).unwrap();

    for name in ["files/data/extra", "files/data/themes/one/.swp"] {
        std::fs::write(path.join(name), "x").unwrap();
        assert_eq!(code(&path), "bad-name", "{name}");
        std::fs::remove_file(path.join(name)).unwrap();
    }

    let _socket = std::os::unix::net::UnixListener::bind(path.join("files/s")).unwrap();
    assert_eq!(code(&path), "special-file");
    std::fs::remove_file(path.join("files/s")).unwrap();

    std::fs::rename(path.join("files"), dir.path().join("moved")).unwrap();
    std::os::unix::fs::symlink(dir.path().join("moved"), path.join("files")).unwrap();
    assert_eq!(code(&path), "link");
}

const THEME: &str = "files/data/themes/one/theme.toml";

#[test]
fn a_folder_that_was_edited_by_hand_is_read_and_the_edits_are_named() {
    let (_dir, path) = folder();
    assert_eq!(read(&path).unwrap().edited, Vec::<String>::new());

    std::fs::write(path.join(THEME), "a = 2\n").unwrap();
    assert_eq!(read(&path).unwrap().edited, [THEME]);

    std::fs::write(path.join("files/data/themes/added.txt"), "new").unwrap();
    let setup = std::fs::read_to_string(path.join("setup.toml")).unwrap();
    std::fs::write(path.join("setup.toml"), setup.replace("enabled = true", "enabled = false")).unwrap();
    let read_back = read(&path).unwrap();
    assert_eq!(read_back.edited, ["files/data/themes/added.txt", THEME, "setup.toml"]);
    assert_eq!(read_back.trees["shell"], table("dock.enabled = false"));

    std::fs::remove_file(path.join(THEME)).unwrap();
    std::fs::remove_file(path.join("files/data/themes/added.txt")).unwrap();
    assert_eq!(read(&path).unwrap().edited, [THEME, "setup.toml"]);

    std::fs::write(path.join(THEME), "<<<<<<< ours\n").unwrap();
    assert_eq!(code(&path), "merge-marks");
}

#[test]
fn a_changed_picture_in_a_folder_is_still_refused() {
    let (_dir, path) = folder();
    std::fs::create_dir(path.join("images")).unwrap();
    std::fs::write(path.join("images/0123456789abcdef.png"), "not that picture").unwrap();
    assert_eq!(code(&path), "checksum");
}

#[test]
fn a_forced_export_names_the_edits_it_replaces() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("repo");
    let both = [("files/config/hooks/a", "a\n"), ("files/config/hooks/b", "b\n"), ("files/config/hooks/c", "c\n")];
    let first = small(&both, dir.path());
    let second = small(&[("files/config/hooks/a", "a\n"), ("files/config/hooks/b", "new b\n")], dir.path());
    let export = |setup| file::write_folder(setup, &target, true).unwrap().edited;
    assert_eq!(export(&first), Vec::<String>::new());
    assert_eq!(export(&second), Vec::<String>::new(), "a change of the desktop is no edit");

    assert_eq!(export(&first), Vec::<String>::new());
    let write = |name: &str, text: &str| std::fs::write(target.join(name), text).unwrap();
    write("files/config/hooks/a", "mine\n");
    // An edit that already says what the desktop says loses nothing.
    write("files/config/hooks/b", "new b\n");
    write("files/config/hooks/c", "mine\n");
    let setup = std::fs::read_to_string(target.join("setup.toml")).unwrap();
    write("setup.toml", &format!("{setup}# mine\n"));
    assert_eq!(export(&second), ["files/config/hooks/a", "files/config/hooks/c", "setup.toml"]);
    assert!(read(&target).unwrap().edited.is_empty());

    std::fs::remove_file(target.join("files/config/hooks/a")).unwrap();
    assert_eq!(export(&second), ["files/config/hooks/a"]);
}

#[test]
fn a_folder_export_that_did_not_finish_is_refused_until_it_is_run_again() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("repo");
    let picture = dir.path().join("a.png");
    std::fs::write(&picture, png("pixels")).unwrap();
    let shell = table("wallpaper.default.path = '~/a.png'");
    let (setup, _) = built(dir.path(), &chosen(&[("shell", shell)]), all());
    // The picture is gone by the time it is copied, so the export stops part way: first into an empty folder,
    // then over an export that did finish.
    for force in [false, true] {
        std::fs::remove_file(&picture).unwrap();
        assert!(file::write_folder(&setup, &target, force).is_err());
        assert_eq!(code(&target), "unfinished");
        std::fs::write(&picture, png("pixels")).unwrap();
        assert_eq!(file::write_folder(&setup, &target, true).unwrap().edited, Vec::<String>::new());
        assert!(read(&target).unwrap().edited.is_empty());
    }
}

#[test]
fn a_folder_with_only_dot_names_is_empty_to_the_first_export() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("repo");
    std::fs::create_dir_all(target.join(".git")).unwrap();
    std::fs::write(target.join(".gitignore"), "mine").unwrap();
    let setup = small(&[("files/config/hooks/x", "x\n")], dir.path());
    file::write_folder(&setup, &target, false).unwrap();
    assert_eq!(std::fs::read_to_string(target.join(".gitignore")).unwrap(), "mine");
    assert_eq!(std::fs::read_dir(target.join(".git")).unwrap().count(), 0);
    assert!(read(&target).is_ok());
}

#[test]
fn the_users_own_files_at_the_top_of_a_folder_are_not_part_of_the_setup() {
    let (_dir, path) = folder();
    std::fs::create_dir(path.join(".git")).unwrap();
    std::fs::write(path.join("README.md"), "mine").unwrap();
    assert!(read(&path).is_ok());
}

fn small(files: &[(&str, &str)], home: &Path) -> andromeda_setup::file::Setup {
    let mut inputs = chosen(&[("shell", table("dock.enabled = true"))]);
    inputs.files = files
        .iter()
        .map(|(name, text)| andromeda_setup::filter::RawFile {
            name: (*name).to_owned(),
            bytes: text.as_bytes().to_vec(),
        })
        .collect();
    built(home, &inputs, all()).0
}

#[test]
fn a_folder_export_touches_only_what_an_export_wrote() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("repo");
    let first = small(&[("files/data/themes/old/a.toml", "a = 1\n"), ("files/config/hooks/x", "x\n")], dir.path());
    let second = small(&[("files/config/hooks/x", "y\n")], dir.path());

    std::fs::create_dir(&target).unwrap();
    std::fs::write(target.join("notes"), "mine").unwrap();
    assert!(file::write_folder(&first, &target, true).is_err(), "a folder of the user's own was used");
    std::fs::remove_file(target.join("notes")).unwrap();

    file::write_folder(&first, &target, false).unwrap();
    std::fs::write(target.join("notes"), "mine").unwrap();
    assert!(file::write_folder(&second, &target, false).is_err(), "replaced without --force");
    file::write_folder(&second, &target, true).unwrap();
    assert_eq!(std::fs::read_to_string(target.join("notes")).unwrap(), "mine");
    assert!(!target.join("files/data").exists(), "a file of the earlier export stayed");
    assert_eq!(read(&target).unwrap().files.len(), 1);

    std::fs::create_dir_all(target.join("files/data/themes/old")).unwrap();
    std::fs::write(target.join("files/data/themes/old/a.toml"), "mine = 2\n").unwrap();
    assert!(file::write_folder(&first, &target, true).is_err(), "a file of the user's own was replaced");
    assert_eq!(std::fs::read_to_string(target.join("files/data/themes/old/a.toml")).unwrap(), "mine = 2\n");
}

#[test]
fn a_folder_that_was_changed_cannot_send_a_write_elsewhere() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("repo");
    let setup = small(&[("files/config/hooks/x", "x\n")], dir.path());
    file::write_folder(&setup, &target, false).unwrap();

    let victim = dir.path().join("victim");
    std::fs::write(&victim, "keep").unwrap();
    let lock = std::fs::read_to_string(target.join("setup.lock")).unwrap();
    std::fs::write(
        target.join("setup.lock"),
        format!("{lock}\"../victim\" = ''\n\"files/config/../../../victim\" = ''\n"),
    )
    .unwrap();
    file::write_folder(&setup, &target, true).unwrap();
    assert_eq!(std::fs::read_to_string(&victim).unwrap(), "keep");

    let outside = dir.path().join("outside");
    std::fs::create_dir(&outside).unwrap();
    std::fs::remove_dir_all(target.join("files/config")).unwrap();
    std::os::unix::fs::symlink(&outside, target.join("files/config")).unwrap();
    assert!(file::write_folder(&setup, &target, true).is_err());
    assert_eq!(std::fs::read_dir(&outside).unwrap().count(), 0);
}
