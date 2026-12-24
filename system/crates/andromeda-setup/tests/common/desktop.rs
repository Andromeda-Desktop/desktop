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
use anyhow::Result;
use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, BTreeSet};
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
}

impl Host for TestHost {
    fn read(&self, path: &Path) -> Result<Setup> {
        file::read_whole(file::open(path)?, &Scopes::load()?)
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
}

#[derive(Clone)]
enum Entry {
    Folder,
    File(Vec<u8>),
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
            out.push((relative, Entry::File(std::fs::read(&path).unwrap())));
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
                Entry::File(bytes) => std::fs::write(path, bytes).unwrap(),
                Entry::Link(target) => std::os::unix::fs::symlink(target, path).unwrap(),
            }
        }
        self.host.timers.borrow_mut().clone_from(&dump.timers);
        self.host.boot.set(dump.boot);
        self.host.clock.set(dump.clock);
    }

    pub fn snapshot(&self) -> Snapshot {
        let setups = Path::new(".local/state/andromeda/setups");
        let mut out = Snapshot::new();
        for (path, entry) in self.dump().entries {
            let name = path.to_string_lossy().into_owned();
            if path.starts_with(setups) || name.ends_with(".andromeda-setup-tmp") {
                continue;
            }
            match entry {
                Entry::Folder => {}
                Entry::File(bytes) => drop(out.insert(name, String::from_utf8_lossy(&bytes).into_owned())),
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

pub fn options(add: bool) -> Apply {
    let mode = if add { andromeda_setup::plan::Mode::Add } else { andromeda_setup::plan::Mode::Replace };
    Apply { mode, parts: Parts::Default, ..Apply::default() }
}
