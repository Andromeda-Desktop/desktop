//! Stands in for `andromeda` and `andromeda-shell` in tests. It reads what they read: the hand-written files, the
//! setup layer in use or on trial, and the settings files the owner writes (`protocol/setup_layer.h`).
//! The tests of `apply` call `export` directly; the command line tests put this program on PATH under both names.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use toml::{Table, Value};

pub struct Places {
    pub config: PathBuf,
    pub state: PathBuf,
    /// Holds `fake/<owner>.toml`, the defaults of each owner.
    pub shared: PathBuf,
    /// `ANDROMEDA_SETUP_DIR`.
    pub trial: Option<PathBuf>,
}

fn read(path: &Path) -> Result<Table, String> {
    match std::fs::read_to_string(path) {
        Ok(text) => toml::from_str(&text).map_err(|e| format!("{}: {}", path.display(), e.message())),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Table::new()),
        Err(e) => Err(format!("{}: {e}", path.display())),
    }
}

fn merge(base: &mut Table, over: Table) {
    for (key, value) in over {
        match (base.get_mut(&key), value) {
            (Some(Value::Table(base)), Value::Table(over)) => merge(base, over),
            (_, value) => drop(base.insert(key, value)),
        }
    }
}

/// Each shortcut as `config export` spells it: the modifiers in one order and case, a single letter in lower case.
/// Text that is no chord stays as it is.
pub fn chord(text: &str) -> String {
    const MODIFIERS: [&str; 5] = ["Mod", "Super", "Ctrl", "Alt", "Shift"];
    let mut parts: Vec<&str> = text.split('+').collect();
    let key = parts.pop().unwrap_or_default();
    let held: Option<BTreeSet<usize>> =
        parts.iter().map(|part| MODIFIERS.iter().position(|name| name.eq_ignore_ascii_case(part))).collect();
    let Some(held) = held.filter(|_| !key.is_empty()) else { return text.to_owned() };
    let key = if key.len() == 1 { key.to_ascii_lowercase() } else { key.to_owned() };
    held.into_iter().map(|at| MODIFIERS[at]).chain([key.as_str()]).collect::<Vec<_>>().join("+")
}

fn spelled(mut table: Table) -> Table {
    if let Some(Value::Table(keybinds)) = table.get_mut("keybinds") {
        *keybinds = std::mem::take(keybinds).into_iter().map(|(key, value)| (chord(&key), value)).collect();
    }
    table
}

fn remove(base: &mut Table, path: &[&str]) {
    let Some((first, rest)) = path.split_first() else { return };
    if rest.is_empty() {
        base.remove(*first);
    } else if let Some(Value::Table(inner)) = base.get_mut(*first) {
        remove(inner, rest);
        if inner.is_empty() {
            base.remove(*first);
        }
    }
}

impl Places {
    /// The file an owner writes itself; a trial reads the setup's text of it.
    fn own(&self, entry: &str) -> PathBuf {
        if let Some(trial) = &self.trial {
            return trial.join("new").join(entry);
        }
        let (root, path) = entry.split_once('/').unwrap_or_default();
        let root = if root == "state" { &self.state } else { &self.config };
        root.join("andromeda").join(path)
    }

    pub fn export(&self, owner: &str, full: bool) -> Result<Table, String> {
        let hand = self.config.join("andromeda");
        let mut merged = if owner == "compositor" {
            let mut merged = spelled(read(&hand.join("config.toml"))?);
            merge(&mut merged, read(&hand.join("displays.toml"))?);
            merged
        } else {
            read(&hand.join("shell/config.toml"))?
        };

        let in_use = self.state.join("andromeda/setups/current");
        let layer = read(&self.trial.as_ref().unwrap_or(&in_use).join(format!("{owner}.toml")))?;
        let mut named = Vec::new();
        for path in layer.get("drop").and_then(Value::as_array).into_iter().flatten() {
            let path: Vec<&str> = path.as_array().into_iter().flatten().filter_map(Value::as_str).collect();
            remove(&mut merged, &path);
            if path.len() > 1 && path[0] == "output" {
                named.push(path[1].to_owned());
            }
        }
        if let Some(settings) = layer.get("settings").and_then(Value::as_table) {
            let outputs = settings.get("output").and_then(Value::as_table);
            named.extend(outputs.into_iter().flat_map(|outputs| outputs.keys().cloned()));
            let mut settings = settings.clone();
            settings.remove("config_version");
            merge(&mut merged, spelled(settings));
        }

        if owner == "compositor" {
            // Display changes saved after an import win over its layer.
            let mut saved = read(&self.own("config/displays.toml"))?;
            if let Some(Value::Table(outputs)) = saved.remove("output") {
                let kept: Table = outputs.into_iter().filter(|(name, _)| named.contains(name)).collect();
                if !kept.is_empty() {
                    merge(&mut merged, Table::from_iter([("output".to_owned(), Value::Table(kept))]));
                }
            }
            merge(&mut merged, spelled(read(&self.own("config/settings.toml"))?));
        } else {
            let mut overrides = read(&self.own("state/shell/overrides.toml"))?;
            overrides.remove("config_version");
            merge(&mut merged, overrides);
        }

        let defaults = self.shared.join(format!("fake/{owner}.toml"));
        let mut out = if full { spelled(read(&defaults)?) } else { Table::new() };
        merge(&mut out, merged);
        if owner == "shell" && full {
            // Like the shell, the full form does not name the wallpaper in use.
            remove(&mut out, &["wallpaper", "default"]);
        }
        if owner == "shell" {
            out.insert("config_version".to_owned(), Value::Integer(1));
        }
        Ok(out)
    }
}

fn main() -> std::process::ExitCode {
    let mut args = std::env::args();
    let program = args.next().unwrap_or_default();
    let args: Vec<String> = args.collect();
    if args == ["--version"] {
        println!("andromeda v1.2.3 (fake)");
        return std::process::ExitCode::SUCCESS;
    }
    if args.len() > 2 && args[..2] == ["config", "chords"] {
        args[2..].iter().for_each(|text| println!("{}", chord(text)));
        return std::process::ExitCode::SUCCESS;
    }
    let folder = |name: &str, below: &str| {
        let home = PathBuf::from(std::env::var_os("HOME").unwrap_or_default());
        std::env::var_os(name).map_or_else(|| home.join(below), PathBuf::from)
    };
    let places = Places {
        config: folder("XDG_CONFIG_HOME", ".config"),
        state: folder("XDG_STATE_HOME", ".local/state"),
        shared: folder("XDG_DATA_DIRS", "share"),
        trial: std::env::var_os("ANDROMEDA_SETUP_DIR").map(PathBuf::from),
    };
    let owner = if program.ends_with("andromeda-shell") { "shell" } else { "compositor" };
    let full = args.last().is_some_and(|form| form == "full");
    match places.export(owner, full).and_then(|table| toml::to_string(&table).map_err(|e| e.to_string())) {
        Ok(text) => {
            print!("{text}");
            std::process::ExitCode::SUCCESS
        }
        Err(message) => {
            eprintln!("error: {message}");
            std::process::ExitCode::FAILURE
        }
    }
}
