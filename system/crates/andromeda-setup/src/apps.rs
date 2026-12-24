//! The apps of a setup: what is installed here on purpose, and which names of a file are not.

use crate::{Fail, gather};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Duration;
use toml::{Table, Value};

pub const MAX_NAMES: usize = 2000;
const MAX_PACKAGE_NAME: usize = 128;
const FLATHUB: &str = "flathub";

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Apps {
    pub repo: BTreeSet<String>,
    pub tools: BTreeSet<String>,
    pub aur: BTreeSet<String>,
    pub flatpak: BTreeSet<String>,
}

pub(crate) fn package_name(name: &str) -> bool {
    (1..=MAX_PACKAGE_NAME).contains(&name.len())
        && !name.starts_with(['-', '.'])
        && name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b"@._+-".contains(&b))
}

pub(crate) fn app_id(id: &str) -> bool {
    let part = |p: &str| !p.is_empty() && p.bytes().all(|b| b.is_ascii_alphanumeric() || b"_-".contains(&b));
    !id.starts_with('-') && id.split('.').count() >= 3 && id.split('.').all(part)
}

fn bad_setup(message: String) -> Fail {
    Fail::new("bad-setup", message, "Export the setup again.")
}

impl Apps {
    /// Each list with its name in a setup file.
    pub fn lists(&self) -> [(&'static str, &BTreeSet<String>); 4] {
        [("repo", &self.repo), ("tools", &self.tools), ("aur", &self.aur), ("flatpak", &self.flatpak)]
    }

    pub fn is_empty(&self) -> bool {
        self.lists().iter().all(|(_, names)| names.is_empty())
    }

    /// Every name in any list.
    pub fn names(&self) -> BTreeSet<&str> {
        self.lists().into_iter().flat_map(|(_, names)| names).map(String::as_str).collect()
    }

    /// Both sets of lists, list by list.
    #[must_use]
    pub fn union(&self, other: &Apps) -> Apps {
        let join = |a: &BTreeSet<String>, b: &BTreeSet<String>| a | b;
        Apps {
            repo: join(&self.repo, &other.repo),
            tools: join(&self.tools, &other.tools),
            aur: join(&self.aur, &other.aur),
            flatpak: join(&self.flatpak, &other.flatpak),
        }
    }

    /// The `[apps]` table of a setup file, without the lists that hold nothing.
    pub fn to_table(&self) -> Table {
        let array = |names: &BTreeSet<String>| Value::Array(names.iter().cloned().map(Value::String).collect());
        let held = self.lists().into_iter().filter(|(_, names)| !names.is_empty());
        held.map(|(key, names)| (key.to_owned(), array(names))).collect()
    }

    /// The `[apps]` table of a setup file, which is a stranger's.
    pub fn from_table(table: &Table) -> Result<Apps, Fail> {
        let mut apps = Apps::default();
        for (key, value) in table {
            let (list, allowed): (_, fn(&str) -> bool) = match key.as_str() {
                "repo" => (&mut apps.repo, package_name),
                "tools" => (&mut apps.tools, package_name),
                "aur" => (&mut apps.aur, package_name),
                "flatpak" => (&mut apps.flatpak, app_id),
                _ => return Err(bad_setup("The list of apps holds a kind of app that is not known.".into())),
            };
            let shape = || bad_setup("The list of apps is not a list of names.".into());
            let names = value.as_array().ok_or_else(shape)?;
            if names.len() > MAX_NAMES {
                return Err(bad_setup(format!("The list of apps holds more than {MAX_NAMES} names.")));
            }
            for name in names {
                let name = name.as_str().ok_or_else(shape)?;
                if !allowed(name) {
                    let shown: String = name.chars().take(80).collect();
                    return Err(bad_setup(format!("The list of apps holds a name that is not allowed: {shown:?}")));
                }
                list.insert(name.to_owned());
            }
        }
        Ok(apps)
    }
}

/// What `flatpak` lists from both installations within `limit`; `None` when there is no such program.
pub fn flatpak_list(program: &Path, limit: Duration) -> Result<Option<String>> {
    let mut command = Command::new(program);
    command.args(["list", "--app", "--columns=application,origin"]).env("LC_ALL", "C");
    match gather::output(command, limit) {
        Ok(text) => Ok(Some(text)),
        Err(e) if e.downcast_ref::<Fail>().is_some_and(|fail| fail.code == "owner-missing") => Ok(None),
        Err(e) => Err(e),
    }
}

#[derive(Debug)]
struct Package {
    entry: PathBuf,
    on_purpose: bool,
    depends: Vec<String>,
    provides: Vec<String>,
}

/// What is installed on this computer.
#[derive(Debug)]
pub struct Here {
    root: PathBuf,
    arch: bool,
    packages: BTreeMap<String, Package>,
    /// Application id and the remote it came from.
    flatpaks: Vec<(String, String)>,
}

#[derive(Debug, Default, PartialEq, Eq)]
pub struct Installed {
    pub apps: Apps,
    /// Installed names that a setup file cannot hold.
    pub unusable: BTreeSet<String>,
}

/// What a computer has, as far as it can be read.
#[derive(Debug, Default)]
pub struct Present {
    /// The apps a setup can list; the lists of a kind that cannot be read are empty.
    pub installed: Installed,
    /// Every package here, however it got here; `None` when the package lists cannot be read.
    pub packages: Option<BTreeSet<String>>,
    /// Every Flatpak app here; `None` when `flatpak` does not say.
    pub flatpaks: Option<BTreeSet<String>>,
}

/// One list of the kept folder after a write: our names, and those of `theirs` that stay. `listed`: our names of this
/// kind, in whatever list.
fn follow(
    ours: &BTreeSet<String>,
    theirs: &BTreeSet<String>,
    was: &BTreeSet<&str>,
    listed: &BTreeSet<&str>,
    present: Option<&BTreeSet<String>>,
    alone: bool,
) -> BTreeSet<String> {
    let Some(present) = present else { return theirs.clone() };
    let stays = |name: &&String| {
        !alone && !listed.contains(name.as_str()) && (!was.contains(name.as_str()) || present.contains(*name))
    };
    ours.iter().chain(theirs.iter().filter(stays)).cloned().collect()
}

impl Present {
    /// The names of our package lists and of our Flatpak list.
    fn listed(apps: &Apps) -> [BTreeSet<&str>; 2] {
        let packages = [&apps.repo, &apps.tools, &apps.aur].into_iter().flatten().map(String::as_str).collect();
        [packages, apps.flatpak.iter().map(String::as_str).collect()]
    }

    /// The lists of the kept folder after a write from here. `theirs` stands there now; `base` was here when this
    /// computer last wrote or kept the folder. An app leaves it only when it is in `base` and is here no longer; a
    /// list that cannot be read here stays as it is. `alone`: what only the folder lists goes too.
    pub fn merged(&self, theirs: &Apps, base: &Apps, alone: bool) -> Apps {
        let ours = &self.installed.apps;
        let [packages, flatpak] = Self::listed(ours);
        let [packages_were, flatpak_were] = Self::listed(base);
        let package = |ours, theirs| follow(ours, theirs, &packages_were, &packages, self.packages.as_ref(), alone);
        Apps {
            repo: package(&ours.repo, &theirs.repo),
            tools: package(&ours.tools, &theirs.tools),
            aur: package(&ours.aur, &theirs.aur),
            flatpak: follow(&ours.flatpak, &theirs.flatpak, &flatpak_were, &flatpak, self.flatpaks.as_ref(), alone),
        }
    }

    /// What `base` becomes: the apps here, and those of before that are still here without counting as one. A list
    /// that cannot be read keeps what it had.
    pub fn base(&self, base: &Apps) -> Apps {
        let ours = &self.installed.apps;
        let [packages, flatpak] = Self::listed(ours);
        let next = |ours: &BTreeSet<String>,
                    base: &BTreeSet<String>,
                    listed: &BTreeSet<&str>,
                    present: Option<&BTreeSet<String>>| {
            let Some(present) = present else { return base.clone() };
            let still = base.iter().filter(|name| present.contains(*name) && !listed.contains(name.as_str()));
            ours.iter().chain(still).cloned().collect()
        };
        let package = |ours, base| next(ours, base, &packages, self.packages.as_ref());
        Apps {
            repo: package(&ours.repo, &base.repo),
            tools: package(&ours.tools, &base.tools),
            aur: package(&ours.aur, &base.aur),
            flatpak: next(&ours.flatpak, &base.flatpak, &flatpak, self.flatpaks.as_ref()),
        }
    }
}

/// The lines under `%name%` in a file of the pacman database.
fn section<'a>(text: &'a str, name: &'a str) -> impl Iterator<Item = &'a str> {
    text.lines()
        .skip_while(move |line| line.strip_prefix('%').and_then(|l| l.strip_suffix('%')) != Some(name))
        .skip(1)
        .take_while(|line| !line.is_empty())
}

/// A dependency or provision without its version.
fn bare(dependency: &str) -> &str {
    dependency.find(['<', '>', '=']).map_or(dependency, |at| &dependency[..at])
}

fn text(path: &Path) -> Result<String> {
    let bytes = std::fs::read(path).with_context(|| format!("{} cannot be read", path.display()))?;
    Ok(String::from_utf8_lossy(&bytes).into_owned())
}

fn package(entry: PathBuf) -> Result<(String, Package)> {
    let desc = text(&entry.join("desc"))?;
    let name = section(&desc, "NAME").next().with_context(|| format!("{} names no package", entry.display()))?;
    let list = |key| section(&desc, key).map(|line| bare(line).to_owned()).collect();
    let package = Package {
        on_purpose: section(&desc, "REASON").next().is_none_or(|reason| reason == "0"),
        depends: list("DEPENDS"),
        provides: list("PROVIDES"),
        entry,
    };
    Ok((name.to_owned(), package))
}

/// Hardware and boot belong to a computer.
fn of_this_computer(name: &str) -> bool {
    ["linux", "nvidia", "mesa", "vulkan-", "xf86-", "limine", "mkinitcpio", "dracut"]
        .iter()
        .any(|start| name.starts_with(start))
        || ["-ucode", "-dkms", "-firmware"].iter().any(|end| name.ends_with(end))
        || name.contains("bootctl")
        || name == "grub"
        || name == "efibootmgr"
}

fn hidden(desktop: &str) -> bool {
    desktop
        .lines()
        .map(str::trim)
        .skip_while(|line| *line != "[Desktop Entry]")
        .skip(1)
        .take_while(|line| !line.starts_with('['))
        .filter_map(|line| line.split_once('='))
        .any(|(key, value)| key.trim() == "NoDisplay" && value.trim() == "true")
}

enum Kind {
    App,
    Tool,
    Neither,
}

impl Here {
    /// Only the Flatpak apps, as on a computer without pacman; `list` is what `flatpak_list` gave.
    pub fn flatpaks(list: &str) -> Here {
        let flatpaks = list
            .lines()
            .filter_map(|line| {
                let mut columns = line.split('\t').map(str::trim);
                let id = columns.next().filter(|id| !id.is_empty())?;
                Some((id.to_owned(), columns.next().unwrap_or_default().to_owned()))
            })
            .collect();
        Here { root: PathBuf::new(), arch: false, packages: BTreeMap::new(), flatpaks }
    }

    /// Reads the pacman database below `root`, none where there is no pacman; `flatpaks` is what `flatpak_list` gave.
    pub fn read(root: &Path, flatpaks: &str) -> Result<Here> {
        let local = root.join("var/lib/pacman/local");
        let mut here = Here { root: root.to_owned(), ..Here::flatpaks(flatpaks) };
        let entries = match std::fs::read_dir(&local) {
            Err(e) if e.kind() == ErrorKind::NotFound => return Ok(here),
            entries => entries.with_context(|| format!("{} cannot be read", local.display()))?,
        };
        here.arch = true;
        for entry in entries {
            let entry = entry?;
            if entry.file_type()?.is_dir() {
                let (name, package) = package(entry.path())?;
                here.packages.insert(name, package);
            }
        }
        Ok(here)
    }

    /// False where only the Flatpak apps can be read.
    pub fn arch(&self) -> bool {
        self.arch
    }

    pub fn packages(&self) -> BTreeSet<String> {
        self.packages.keys().cloned().collect()
    }

    pub fn flatpak_ids(&self) -> BTreeSet<String> {
        self.flatpaks.iter().map(|(id, _)| id.clone()).collect()
    }

    /// Andromeda, `base`, `base-devel` and everything they depend on.
    fn system(&self) -> HashSet<&str> {
        let mut providers: BTreeMap<&str, Vec<&str>> = BTreeMap::new();
        for (name, package) in &self.packages {
            for provided in &package.provides {
                providers.entry(provided).or_default().push(name);
            }
        }
        let mut found = HashSet::new();
        let mut left = vec!["andromeda", "base", "base-devel"];
        while let Some(name) = left.pop() {
            let Some(package) = self.packages.get(name) else { continue };
            if !found.insert(name) {
                continue;
            }
            for dependency in &package.depends {
                if self.packages.contains_key(dependency) {
                    left.push(dependency);
                } else if let Some(names) = providers.get(dependency.as_str()) {
                    left.extend(names);
                }
            }
        }
        found
    }

    fn kind(&self, package: &Package) -> Result<Kind> {
        let files = text(&package.entry.join("files"))?;
        let mut tool = false;
        for file in section(&files, "FILES") {
            let desktop = file.strip_prefix("usr/share/applications/");
            if desktop.is_some_and(|name| !name.contains('/') && name.ends_with(".desktop")) {
                let path = self.root.join(file);
                match std::fs::read(&path) {
                    Ok(bytes) if !hidden(&String::from_utf8_lossy(&bytes)) => return Ok(Kind::App),
                    Ok(_) => {}
                    // A file that was removed after the install shows in no menu.
                    Err(e) if e.kind() == ErrorKind::NotFound => {}
                    Err(e) => return Err(e).with_context(|| format!("{} cannot be read", path.display())),
                }
            }
            tool |= file.strip_prefix("usr/bin/").is_some_and(|name| !name.is_empty() && !name.ends_with('/'));
        }
        Ok(if tool { Kind::Tool } else { Kind::Neither })
    }

    /// The apps the user installed; `sync` holds every name the sync databases list.
    pub fn apps(&self, sync: &HashSet<String>) -> Result<Installed> {
        let mut out = Installed::default();
        let system = self.system();
        for (name, package) in &self.packages {
            if !package.on_purpose
                || name.starts_with("andromeda")
                || system.contains(name.as_str())
                || of_this_computer(name)
            {
                continue;
            }
            let list = match self.kind(package)? {
                Kind::Neither => continue,
                _ if !sync.contains(name) => &mut out.apps.aur,
                Kind::App => &mut out.apps.repo,
                Kind::Tool => &mut out.apps.tools,
            };
            let list = if package_name(name) { list } else { &mut out.unusable };
            list.insert(name.clone());
        }
        for (id, origin) in &self.flatpaks {
            if origin == FLATHUB {
                let list = if app_id(id) { &mut out.apps.flatpak } else { &mut out.unusable };
                list.insert(id.clone());
            }
        }
        Ok(out)
    }
}

/// The names of `file` that are not installed here, per list.
pub fn missing(file: &Apps, here: &Here) -> Apps {
    let packages: HashSet<&str> = here
        .packages
        .iter()
        .flat_map(|(name, package)| std::iter::once(name).chain(&package.provides))
        .map(String::as_str)
        .collect();
    let flatpaks: HashSet<&str> = here.flatpaks.iter().map(|(id, _)| id.as_str()).collect();
    let absent = |names: &BTreeSet<String>, have: &HashSet<&str>| {
        names.iter().filter(|name| !have.contains(name.as_str())).cloned().collect()
    };
    Apps {
        repo: absent(&file.repo, &packages),
        tools: absent(&file.tools, &packages),
        aur: absent(&file.aur, &packages),
        flatpak: absent(&file.flatpak, &flatpaks),
    }
}
