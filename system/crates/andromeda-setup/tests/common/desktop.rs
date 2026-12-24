//! A computer in a temp folder: owner files, fake owners, a fake timer, clock and screens.

#![allow(dead_code, clippy::unwrap_used, clippy::expect_used)]

use andromeda_setup::Part;
use andromeda_setup::disk::Disk;
use andromeda_setup::file::{self, Setup};
use andromeda_setup::filter::{Inputs, RawFile};
use andromeda_setup::gather::{Dirs, Owners};
use andromeda_setup::host::Host;
use andromeda_setup::scopes::Scopes;
use andromeda_setup::switch::{Apply, Parts, Setups};
use anyhow::{Context, Result};
use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};

#[path = "../../examples/fake_owner.rs"]
pub mod fake;

pub struct TestHost {
    shared: PathBuf,
    config: PathBuf,
    state: PathBuf,
    drm: PathBuf,
    /// The setups whose timer is running.
    pub timers: RefCell<BTreeSet<u64>>,
    pub boot: Cell<u64>,
    pub clock: Cell<u64>,
    pub free: Cell<u64>,
    pub timer_fails: Cell<bool>,
    /// Text a "settings app" writes to `settings.toml` while the trial runs, this many times.
    pub writes_under_us: RefCell<Vec<String>>,
    /// Files something writes right after an export read the settings, one per export.
    pub writes_mid_export: RefCell<Vec<(PathBuf, String)>>,
    /// The computer's root folder: its locale, zone and package database.
    pub root: PathBuf,
    /// What the sync databases list; `None`: `pacman` does not answer.
    pub sync: RefCell<Option<Vec<String>>>,
    /// What `flatpak list` prints; `Ok(None)`: no such program, `Err`: it does not answer.
    pub flatpaks: RefCell<Result<Option<String>, ()>>,
}

impl Host for TestHost {
    fn read(&self, path: &Path, stopped: bool) -> Result<Setup> {
        let read = if stopped { file::read_stopped } else { file::read_whole };
        read(file::open(path)?, &Scopes::load()?)
    }

    fn version(&self) -> Result<String> {
        Ok("andromeda v1".to_owned())
    }

    fn owners(&self, trial: Option<&Path>) -> Result<Owners> {
        if trial.is_some()
            && let Some(text) = self.writes_under_us.borrow_mut().pop()
        {
            std::fs::write(self.config.join("andromeda/settings.toml"), text).unwrap();
        }
        let places = fake::Places {
            config: self.config.clone(),
            state: self.state.clone(),
            shared: self.shared.clone(),
            trial: trial.map(Path::to_owned),
        };
        let mut owners = Owners { andromeda: "andromeda v1".to_owned(), ..Owners::default() };
        for owner in ["compositor", "shell"] {
            for (form, trees) in [(false, &mut owners.merged), (true, &mut owners.full)] {
                trees.insert(owner.to_owned(), places.export(owner, form).map_err(anyhow::Error::msg)?);
            }
        }
        if trial.is_none()
            && let Some((path, text)) = self.writes_mid_export.borrow_mut().pop()
        {
            std::fs::write(path, text).unwrap();
        }
        Ok(owners)
    }

    fn start_return(&self, number: u64) -> Result<()> {
        anyhow::ensure!(!self.timer_fails.get(), "no user manager");
        anyhow::ensure!(self.timers.borrow_mut().insert(number), "the unit exists already");
        Ok(())
    }

    fn stop_return(&self, number: u64) -> Result<()> {
        self.timers.borrow_mut().remove(&number);
        Ok(())
    }

    fn chords(&self, keys: &[String]) -> Result<Vec<String>> {
        Ok(keys.iter().map(|key| fake::chord(key)).collect())
    }

    fn drm(&self) -> &Path {
        &self.drm
    }

    fn root(&self) -> &Path {
        &self.root
    }

    fn sync_names(&self) -> Result<HashSet<String>> {
        let sync = self.sync.borrow();
        let names = sync.as_ref().context("pacman did not answer")?;
        Ok(names.iter().cloned().collect())
    }

    fn flatpaks(&self) -> Result<Option<String>> {
        self.flatpaks.borrow().clone().map_err(|()| anyhow::anyhow!("flatpak did not answer"))
    }

    fn boot_id(&self) -> Result<String> {
        Ok(format!("boot-{}", self.boot.get()))
    }

    fn now(&self) -> u64 {
        self.clock.get()
    }

    fn free_bytes(&self, _: &Path) -> Result<u64> {
        Ok(self.free.get())
    }
}

/// Every file and link below home, and what the fake systemd and clock hold.
#[derive(Clone)]
pub struct Dump {
    entries: Vec<(PathBuf, Entry)>,
    timers: BTreeSet<u64>,
    boot: u64,
    clock: u64,
    /// The one file of the computer that running a step changes.
    locale: Option<String>,
}

#[derive(Clone)]
enum Entry {
    Folder,
    /// The bytes, and whether the owner may run it.
    File(Vec<u8>, bool),
    Link(PathBuf),
}

/// What the owners read: their files, the link and the layers behind it.
pub type Snapshot = BTreeMap<String, String>;

pub struct Desktop {
    pub dir: tempfile::TempDir,
    pub dirs: Dirs,
    pub scopes: Scopes,
    pub host: TestHost,
}

pub const HAND: [&str; 2] = ["home/.config/andromeda/config.toml", "home/.config/andromeda/shell/config.toml"];

fn walk(root: &Path, at: &Path, out: &mut Vec<(PathBuf, Entry)>) {
    let mut children: Vec<PathBuf> = std::fs::read_dir(at).unwrap().map(|e| e.unwrap().path()).collect();
    children.sort();
    for path in children {
        let relative = path.strip_prefix(root).unwrap().to_owned();
        let meta = std::fs::symlink_metadata(&path).unwrap();
        if meta.file_type().is_symlink() {
            out.push((relative, Entry::Link(std::fs::read_link(&path).unwrap())));
        } else if meta.is_dir() {
            out.push((relative, Entry::Folder));
            walk(root, &path, out);
        } else {
            let runs = meta.permissions().mode() & 0o100 != 0;
            out.push((relative, Entry::File(std::fs::read(&path).unwrap(), runs)));
        }
    }
}

impl Desktop {
    pub fn empty() -> Desktop {
        let dir = tempfile::tempdir().unwrap();
        let root = dir.path().to_owned();
        let home = root.join("home");
        let dirs = Dirs {
            config: home.join(".config"),
            data: home.join(".local/share"),
            state: home.join(".local/state"),
            shared: vec![root.join("share")],
            home: home.clone(),
        };
        let host = TestHost {
            shared: root.join("share"),
            config: dirs.config.clone(),
            state: dirs.state.clone(),
            drm: root.join("drm"),
            timers: RefCell::default(),
            boot: Cell::new(1),
            clock: Cell::new(1_000_000),
            free: Cell::new(u64::MAX),
            timer_fails: Cell::new(false),
            writes_under_us: RefCell::new(Vec::new()),
            writes_mid_export: RefCell::new(Vec::new()),
            root: root.join("root"),
            sync: RefCell::new(Some(Vec::new())),
            flatpaks: RefCell::new(Ok(Some(String::new()))),
        };
        std::fs::create_dir_all(&home).unwrap();
        let desktop = Desktop { dirs, scopes: Scopes::load().unwrap(), host, dir };
        for screen in ["eDP-1", "HDMI-A-1"] {
            desktop.write(&format!("drm/card1-{screen}/status"), "connected\n");
        }
        desktop.write("drm/card1-DP-1/status", "disconnected\n");
        desktop.write("share/fake/compositor.toml", COMPOSITOR_DEFAULTS);
        desktop.write("share/fake/shell.toml", SHELL_DEFAULTS);
        desktop.write("share/andromeda/settings-defaults/terminal.toml", "[text]\nsize = 10\n");
        desktop
    }

    /// A desktop with hand-written files and choices of its own.
    pub fn used() -> Desktop {
        let desktop = Desktop::empty();
        for (name, text) in [
            (HAND[0], "# mine\n[appearance]\ncorner_radius = 4\n[keybinds]\n\"Mod+q\" = \"close\"\n"),
            (HAND[1], "# mine\n[dock]\nposition = \"bottom\"\n"),
            ("home/.config/andromeda/displays.toml", "[output.eDP-1]\nscale = 1.5\n"),
            (
                "home/.config/andromeda/settings.toml",
                "# Written by Andromeda\n\n[appearance]\nborder_width = 3\n\n[layout]\ngap = 6\n",
            ),
            ("home/.local/state/andromeda/shell/overrides.toml", "config_version = 1\n\n[dock]\nenabled = true\n"),
            ("home/.config/andromeda/terminal.toml", "[text]\nsize = 11\n"),
            ("home/.config/andromeda/theme-overrides.toml", "accent = 'mine'\n"),
            ("home/.local/share/andromeda/themes/mine/theme.toml", "name = 'mine'\n"),
        ] {
            desktop.write(name, text);
        }
        desktop
    }

    /// A used desktop with something in every part that `used` leaves out: commands, a display, lists whose entries
    /// hold settings of several parts, a hook, a wallpaper and files of its own.
    pub fn rich() -> Desktop {
        let desktop = Desktop::used();
        desktop.write(
            "home/.config/andromeda/displays.toml",
            "[output.eDP-1]\nscale = 2.0\n[output.HDMI-A-1]\nscale = 1.0\n",
        );
        desktop.write(
            "home/.config/andromeda/settings.toml",
            "[appearance]\nborder_width = 5\n[keybinds]\n'Mod+x' = 'spawn foot'\n\
             [[workspace]]\nname = 'web'\noutput = 'eDP-1'\n[[workspace]]\nname = 'mail'\n\
             [[window_rule]]\nmatch = { app_id = 'foot' }\ndefault_floating = true\ndefault_output = 'HDMI-A-1'\n\
             [[scratchpad]]\nname = 'notes'\nspawn_when_empty = 'foot'\n",
        );
        desktop.write(
            "home/.local/state/andromeda/shell/overrides.toml",
            "config_version = 1\n[dock]\nposition = 'left'\n[wallpaper]\ndefault = { path = '~/wall.png' }\n\
             [[shell.session.actions]]\naction = 'lock'\nenabled = true\n\
             [[shell.session.actions]]\naction = 'command'\ncommand = 'foot -e htop'\nlabel = 'Top'\n",
        );
        std::fs::write(desktop.path("home/wall.png"), png("rich")).unwrap();
        desktop.write("home/.config/andromeda/hooks/start.sh", "#!/bin/sh\necho start\n");
        desktop.write("home/tools/run.sh", "#!/bin/sh\necho run\n");
        std::fs::set_permissions(desktop.path("home/tools/run.sh"), std::fs::Permissions::from_mode(0o755)).unwrap();
        desktop.setups(&Disk::default()).own_add(&desktop.path("home"), "tools").unwrap();
        desktop
    }

    pub fn path(&self, name: &str) -> PathBuf {
        self.dir.path().join(name)
    }

    pub fn write(&self, name: &str, text: &str) {
        let path = self.path(name);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, text).unwrap();
    }

    pub fn read(&self, name: &str) -> Option<String> {
        std::fs::read_to_string(self.path(name)).ok()
    }

    /// Installs a package as pacman keeps it, which the sync databases list: with a menu entry an app, else a tool.
    pub fn install(&self, name: &str, app: bool) {
        let mut files = format!("%FILES%\nusr/bin/{name}\n");
        if app {
            let entry = format!("usr/share/applications/{name}.desktop");
            self.write(&format!("root/{entry}"), "[Desktop Entry]\n");
            files = format!("{files}{entry}\n");
        }
        let entry = format!("root/var/lib/pacman/local/{name}-1");
        self.write(&format!("{entry}/desc"), &format!("%NAME%\n{name}\n\n"));
        self.write(&format!("{entry}/files"), &files);
        self.host.sync.borrow_mut().get_or_insert_default().push(name.to_owned());
    }

    /// Removes an installed package, which the sync databases still list.
    pub fn remove(&self, name: &str) {
        std::fs::remove_dir_all(self.path(&format!("root/var/lib/pacman/local/{name}-1"))).unwrap();
    }

    /// Sets the language and time zone of this computer, which knows two of each.
    pub fn system(&self, language: &str, zone: &str) {
        self.write("root/usr/share/i18n/SUPPORTED", "en_US.UTF-8 UTF-8\nde_DE.UTF-8 UTF-8\n");
        for zone in ["Europe/Berlin", "Asia/Kolkata"] {
            self.write(&format!("root/usr/share/zoneinfo/{zone}"), "TZif2");
        }
        self.write("root/etc/locale.conf", &format!("LANG={language}\n"));
        let link = self.path("root/etc/localtime");
        drop(std::fs::remove_file(&link));
        std::os::unix::fs::symlink(format!("../usr/share/zoneinfo/{zone}"), link).unwrap();
    }

    pub fn setups<'a>(&'a self, disk: &'a Disk) -> Setups<'a> {
        Setups::new(&self.scopes, &self.dirs, disk, &self.host)
    }

    pub fn state_of(&self, number: u64) -> Option<String> {
        self.read(&format!("home/.local/state/andromeda/setups/{number}/state"))
    }

    pub fn current(&self) -> Option<u64> {
        let link = std::fs::read_link(self.path("home/.local/state/andromeda/setups/current")).ok()?;
        link.to_str()?.parse().ok()
    }

    pub fn numbers(&self) -> Vec<u64> {
        let Ok(entries) = std::fs::read_dir(self.path("home/.local/state/andromeda/setups")) else { return Vec::new() };
        let mut numbers: Vec<u64> =
            entries.filter_map(|entry| entry.unwrap().file_name().to_str()?.parse().ok()).collect();
        numbers.sort_unstable();
        numbers
    }

    pub fn dump(&self) -> Dump {
        let mut entries = Vec::new();
        let home = self.path("home");
        walk(&home, &home, &mut entries);
        Dump {
            entries,
            timers: self.host.timers.borrow().clone(),
            boot: self.host.boot.get(),
            clock: self.host.clock.get(),
            locale: self.read("root/etc/locale.conf"),
        }
    }

    pub fn restore_dump(&self, dump: &Dump) {
        let home = self.path("home");
        std::fs::remove_dir_all(&home).unwrap();
        std::fs::create_dir_all(&home).unwrap();
        for (path, entry) in &dump.entries {
            let path = home.join(path);
            match entry {
                Entry::Folder => std::fs::create_dir(path).unwrap(),
                Entry::File(bytes, runs) => {
                    std::fs::write(&path, bytes).unwrap();
                    let mode = if *runs { 0o755 } else { 0o644 };
                    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(mode)).unwrap();
                }
                Entry::Link(target) => std::os::unix::fs::symlink(target, path).unwrap(),
            }
        }
        self.host.timers.borrow_mut().clone_from(&dump.timers);
        self.host.boot.set(dump.boot);
        self.host.clock.set(dump.clock);
        if let Some(locale) = &dump.locale {
            self.write("root/etc/locale.conf", locale);
        }
    }

    pub fn snapshot(&self) -> Snapshot {
        let setups = Path::new(".local/state/andromeda/setups");
        let mut out = Snapshot::new();
        for (path, entry) in self.dump().entries {
            let name = path.to_string_lossy().into_owned();
            // What a stopped write leaves beside a file is removed by the next one.
            let temporary = name.ends_with(".andromeda-setup-tmp") || name.ends_with(".andromeda-setup.tmp");
            if path.starts_with(setups) || temporary {
                continue;
            }
            match entry {
                Entry::Folder => {}
                Entry::File(bytes, runs) => {
                    let mark = if runs { " (runs)" } else { "" };
                    out.insert(name, format!("{}{mark}", String::from_utf8_lossy(&bytes)));
                }
                Entry::Link(target) => drop(out.insert(name, format!("-> {}", target.display()))),
            }
        }
        if let Some(current) = self.current() {
            out.insert("current".to_owned(), current.to_string());
            for owner in ["compositor", "shell"] {
                let layer = self.read(&format!("home/.local/state/andromeda/setups/current/{owner}.toml"));
                out.insert(format!("current/{owner}"), layer.expect("the layer in use"));
            }
        }
        out
    }

    /// What the owners say is in effect.
    pub fn effective(&self) -> Owners {
        self.host.owners(None).unwrap()
    }
}

pub const COMPOSITOR_DEFAULTS: &str = "\
[appearance]
corner_radius = 8
border_width = 1
[layout]
gap = 4
[input.keyboard]
layout = 'us'
";

pub const SHELL_DEFAULTS: &str = "\
[dock]
position = 'bottom'
enabled = true
[[shell.session.actions]]
action = 'lock'
command = ''
enabled = true
";

fn png(pixels: &str) -> Vec<u8> {
    super::png(pixels)
}

/// A setup made on another computer, written to `name` beside home.
pub fn export(desktop: &Desktop, name: &str, inputs: &Inputs, parts: &[Part], pictures: &str) -> PathBuf {
    let exporter = desktop.path("exporter");
    std::fs::create_dir_all(&exporter).unwrap();
    std::fs::write(exporter.join("wall.png"), png(pictures)).unwrap();
    let (setup, _) = super::built(&exporter, inputs, parts.iter().copied().collect());
    let path = desktop.path(name);
    file::write_tar(&setup, &path, true).unwrap();
    path
}

fn theme(accent: &str) -> Vec<RawFile> {
    [
        ("files/config/theme-overrides.toml".to_owned(), format!("accent = '{accent}'\n")),
        (format!("files/data/themes/{accent}/theme.toml"), format!("name = '{accent}'\ndir = '~/{accent}'\n")),
    ]
    .into_iter()
    .map(|(name, text)| RawFile { name, bytes: text.into_bytes() })
    .collect()
}

/// Two setups that change the same things in different ways; the first one changes input too.
pub fn two_setups(desktop: &Desktop) -> (PathBuf, PathBuf) {
    let a = super::chosen(&[
        (
            "compositor",
            super::table(
                "appearance.corner_radius = 12\nkeybinds.'Mod+t' = 'close'\nkeybinds.'Mod+q' = 'toggle-floating'\n\
                 input.keyboard.layout = 'de'\n",
            ),
        ),
        ("shell", super::table("dock.position = 'left'\nwallpaper.default.path = '~/wall.png'\n")),
        ("app.terminal", super::table("text.size = 14\n")),
    ]);
    let b = super::chosen(&[
        ("compositor", super::table("appearance.corner_radius = 2\nlayout.gap = 9\n")),
        ("shell", super::table("dock.position = 'right'\nwallpaper.default.path = '~/wall.png'\n")),
    ]);
    let inputs = |mut inputs: Inputs, accent: &str| {
        inputs.files = theme(accent);
        inputs
    };
    (
        export(desktop, "a.andromeda-setup", &inputs(a, "one"), &Part::DEFAULT, "first"),
        export(desktop, "b.andromeda-setup", &inputs(b, "two"), &[Part::Look, Part::Desktop], "second"),
    )
}

/// A setup with your own files: a file that replaces one here, and a new folder with a program in it.
pub fn own_setup(desktop: &Desktop) -> PathBuf {
    desktop.write("home/notes.txt", "mine\n");
    let mut inputs = super::chosen(&[("compositor", super::table("layout.gap = 7\n"))]);
    inputs.own = vec!["notes.txt".to_owned(), "tools".to_owned()];
    inputs.files = [
        ("notes.txt", "theirs\n"),
        ("tools/.hidden", "h\n"),
        ("tools/bin/run.sh", "#!/bin/sh\necho hi\n"),
        ("tools/init.lua", "x = 1\n"),
    ]
    .map(|(name, text)| RawFile { name: format!("files/home/{name}"), bytes: text.into() })
    .into();
    inputs.exec = BTreeSet::from(["files/home/tools/bin/run.sh".to_owned()]);
    export(desktop, "own.andromeda-setup", &inputs, &Part::ALL, "own")
}

/// The default parts and your own files.
pub fn with_own_files() -> Apply {
    let parts = Part::DEFAULT.into_iter().chain([Part::Files]).collect();
    Apply { parts: Parts::Named(parts), ..Apply::default() }
}

pub fn options(add: bool) -> Apply {
    let mode = if add { andromeda_setup::plan::Mode::Add } else { andromeda_setup::plan::Mode::Replace };
    Apply { mode, parts: Parts::Default, ..Apply::default() }
}
