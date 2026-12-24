//! What applying a setup would change. Nothing is written; the disk is asked only whether a path into another home
//! exists.
//!
//! A unit is what is replaced or dropped whole: a shortcut or a hot corner with all its keys, else one listed path
//! (an array is one unit).

use crate::compare::same;
use crate::file::{Data, Setup, Trees};
use crate::filter::{Home, Inputs, Options, RawFile, admit, admit_picture, built_in, natural};
use crate::gather::{Pictures, sha256};
use crate::scopes::{Nodes, Scopes, Seg, all_tables, show_path};
use crate::switch::managed;
use crate::{Fail, LeftOut, Part, Reason, own};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use toml::{Table, Value};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Mode {
    /// A chosen part ends up as the file has it.
    Replace,
    /// Only what the file holds is added.
    Add,
}

/// A path of table keys.
pub type Key = Vec<String>;

/// The owners that read a setup layer.
pub const LAYERS: [&str; 2] = ["compositor", "shell"];
/// The compositor's own settings file, by `<root>/<path>`.
pub const SETTINGS: &str = "config/settings.toml";
/// The files those owners write themselves, by `<root>/<path>`.
pub const OWNER_FILES: [(&str, &str); 3] =
    [("compositor", SETTINGS), ("compositor", "config/displays.toml"), ("shell", "state/shell/overrides.toml")];
/// Of this file the compositor reads only the screens.
const DISPLAYS: &str = "config/displays.toml";
const COMPOSITOR: &str = "compositor";
const KEYBINDS: &str = "keybinds";
const SHELL_VERSION: &str = "config_version";

pub fn app_file(app: &str) -> String {
    format!("config/{app}.toml")
}

/// The parts a setup can change. The system part is not applied yet.
fn applied(parts: impl IntoIterator<Item = Part>) -> BTreeSet<Part> {
    parts.into_iter().filter(|&part| part != Part::System).collect()
}

#[derive(Debug)]
pub struct Choice {
    pub parts: BTreeSet<Part>,
    /// Command units taken one by one, as `(owner, path)`.
    pub commands: BTreeSet<(String, String)>,
    pub mode: Mode,
}

impl Choice {
    fn takes(&self, owner: &str, path: &str) -> bool {
        self.parts.contains(&Part::Command) || self.commands.contains(&(owner.to_owned(), path.to_owned()))
    }
}

#[derive(Debug)]
pub struct Here<'a> {
    /// What is chosen here by the compositor and the shell.
    pub merged: &'a Trees,
    /// The layers in use, per owner.
    pub layers: &'a Trees,
    /// The text of every file the plan may write, by `<root>/<path>` or `home/<path>`; `None` when there is none.
    pub own: &'a BTreeMap<String, Option<Vec<u8>>>,
    /// How each `home/<path>` of `own` stands.
    pub home: &'a BTreeMap<String, HomeFile>,
    /// The spelling of each shortcut the compositor's settings file writes.
    pub chords: &'a Forms,
}

/// Why one of your own files cannot be written here.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Block {
    Left(Reason),
    /// A file where a folder should be, or a folder where the file should be.
    Managed(PathBuf),
}

/// One of your own files as it stands here.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct HomeFile {
    pub exists: bool,
    pub exec: bool,
    /// The folders above it that are not there, outermost first.
    pub missing: Vec<String>,
    pub blocked: Option<Block>,
}

impl Here<'_> {
    fn text(&self, entry: &str) -> Option<&[u8]> {
        self.own.get(entry).and_then(Option::as_deref)
    }

    fn change(&self, entry: &str, new: Option<Vec<u8>>) -> Change {
        Change { old: self.text(entry).map(<[u8]>::to_vec), new, own: None }
    }

    /// `path` and, for a shortcut of the compositor, every other spelling of it that `document` writes.
    fn spellings(&self, owner: &str, document: &Table, path: &Key) -> Vec<Key> {
        let mut out = vec![path.clone()];
        if owner == COMPOSITOR
            && let [table, chord] = path.as_slice()
            && table == KEYBINDS
        {
            let same = keybinds(Some(document)).filter(|key| self.chords.get(*key) == Some(chord));
            out.extend(same.map(|key| vec![table.clone(), key.clone()]));
        }
        out
    }
}

/// Each shortcut by how it is written, under the spelling `config export` gives it.
pub type Forms = BTreeMap<String, String>;

/// Asks `spell` for each of `keys` once. One with a control character is no shortcut and would break its line.
pub fn forms<'a>(
    keys: impl IntoIterator<Item = &'a String>,
    spell: impl FnOnce(&[String]) -> Result<Vec<String>>,
) -> Result<Forms> {
    let asked: BTreeSet<&String> = keys.into_iter().filter(|key| !key.chars().any(char::is_control)).collect();
    if asked.is_empty() {
        return Ok(Forms::new());
    }
    let asked: Vec<String> = asked.into_iter().cloned().collect();
    let spelled = spell(&asked)?;
    Ok(asked.into_iter().zip(spelled).collect())
}

/// The shortcuts a compositor document names, as written.
pub fn keybinds(document: Option<&Table>) -> impl Iterator<Item = &String> {
    let table = document.and_then(|document| document.get(KEYBINDS)).and_then(Value::as_table);
    table.into_iter().flat_map(Table::keys)
}

/// The shortcuts a setup names, as written.
pub fn shortcuts(setup: &Setup) -> impl Iterator<Item = &String> {
    keybinds(setup.trees.get(COMPOSITOR)).chain(keybinds(setup.lock.get(COMPOSITOR)))
}

/// Writes every shortcut of `setup` as `forms` spells it; of two spellings of one the last wins.
pub fn respell(setup: &mut Setup, forms: &Forms) {
    for trees in [&mut setup.trees, &mut setup.lock] {
        let document = trees.get_mut(COMPOSITOR);
        let Some(Value::Table(table)) = document.and_then(|document| document.get_mut(KEYBINDS)) else { continue };
        let written = std::mem::take(table);
        for (key, value) in written {
            table.insert(forms.get(&key).cloned().unwrap_or(key), value);
        }
    }
}

#[derive(Debug)]
pub struct Local<'a> {
    pub home: &'a Path,
    /// Where pictures of setups are kept.
    pub images: &'a Path,
    /// Connector names of the connected screens.
    pub screens: &'a [String],
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Change {
    pub old: Option<Vec<u8>>,
    pub new: Option<Vec<u8>>,
    /// Set for one of your own files.
    pub own: Option<OwnChange>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OwnChange {
    /// Whether the owner may run the file, before and after.
    pub exec: (bool, bool),
    /// The folders that are there only for this file: they go with it when nothing else is in them.
    pub made: Vec<String>,
}

impl Change {
    pub fn unchanged(&self) -> bool {
        self.old == self.new && self.own.as_ref().is_none_or(|own| own.exec.0 == own.exec.1)
    }
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize)]
pub struct CommandUnit {
    pub owner: String,
    pub path: String,
    pub text: String,
    pub taken: bool,
    #[serde(flatten)]
    pub own: Option<OwnUnit>,
}

/// What an entry of your own files brings.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize)]
pub struct OwnUnit {
    pub folder: bool,
    pub files: usize,
    /// How many of them are here already.
    pub replaced: usize,
}

#[derive(Debug, PartialEq)]
pub struct Plan {
    /// The new layer of each owner in `LAYERS`.
    pub layers: Trees,
    /// Every owner file of the compositor and the shell, and each other file that changes, by `<root>/<path>`.
    pub files: BTreeMap<String, Change>,
    /// Pictures the new values name, by file name.
    pub images: BTreeMap<String, Vec<u8>>,
    /// The values this setup sets, as this computer writes them.
    pub set: Trees,
    pub left_out: Vec<LeftOut>,
    pub commands: Vec<CommandUnit>,
    /// Per part, how many values come from the lock because a shipped default changed.
    pub defaults: BTreeMap<Part, usize>,
}

fn empty(value: &Value) -> bool {
    match value {
        Value::String(text) => text.is_empty(),
        Value::Array(array) => array.is_empty(),
        Value::Table(table) => table.is_empty(),
        _ => false,
    }
}

struct Unit<'s, 't> {
    value: &'t Value,
    nodes: Nodes<'s>,
}

fn walk_units<'s, 't>(table: &'t Table, nodes: &Nodes<'s>, path: &mut Key, out: &mut BTreeMap<Key, Unit<'s, 't>>) {
    for (key, value) in table {
        let nodes = nodes.key(key);
        path.push(key.clone());
        let unit = match value {
            Value::Table(inner) if nodes.has_keys() && !nodes.holds_action() => {
                walk_units(inner, &nodes, path, out);
                false
            }
            Value::Table(_) if nodes.holds_action() => true,
            Value::Array(array) if nodes.has_items() && all_tables(array) => true,
            _ => nodes.listed().is_some(),
        };
        if unit {
            out.insert(path.clone(), Unit { value, nodes });
        }
        path.pop();
    }
}

fn units<'s, 't>(scopes: &'s Scopes, owner: &str, tree: Option<&'t Table>) -> BTreeMap<Key, Unit<'s, 't>> {
    let mut out = BTreeMap::new();
    if let Some(tree) = tree {
        walk_units(tree, &scopes.root(owner), &mut Vec::new(), &mut out);
    }
    out
}

fn segments(path: &[String]) -> Vec<Seg> {
    path.iter().cloned().map(Seg::Key).collect()
}

/// What a unit holds: the parts of its values, whether any of them runs a program, and whether the unit does
/// nothing without it.
#[derive(Debug, Default)]
struct Facts {
    parts: BTreeSet<Part>,
    command: bool,
    breaks: bool,
}

impl Facts {
    fn visit(&mut self, scopes: &Scopes, nodes: &Nodes<'_>, value: &Value) {
        match value {
            Value::Table(table) if nodes.has_keys() => {
                for (key, value) in table {
                    self.visit(scopes, &nodes.key(key), value);
                }
            }
            Value::Array(array) if nodes.has_items() && all_tables(array) => {
                let items = nodes.items();
                for (key, value) in array.iter().filter_map(Value::as_table).flatten() {
                    self.visit(scopes, &items.key(key), value);
                }
            }
            _ => {
                let part = nodes.listed().and_then(|(class, _)| scopes.part_of(class, value));
                if let Some(part) = part {
                    self.parts.insert(part);
                    self.command |= part == Part::Command && !empty(value);
                }
            }
        }
    }

    fn of(scopes: &Scopes, unit: &Unit<'_, '_>) -> Facts {
        let mut facts = Facts::default();
        facts.visit(scopes, &unit.nodes, unit.value);
        if let Some(table) = unit.value.as_table().filter(|_| unit.nodes.holds_action()) {
            let runs = ["action", "release_action"].iter().any(|key| {
                table.get(*key).is_some_and(|value| {
                    let part = unit.nodes.key(key).listed().and_then(|(class, _)| scopes.part_of(class, value));
                    part == Some(Part::Command) && !empty(value)
                })
            });
            let command = table.get("action").and_then(Value::as_str) == Some("command")
                && table.get("command").is_some_and(|command| !empty(command));
            facts.breaks = runs || command;
        }
        facts
    }

    /// The parts that replace this unit. An array or a corner with some keys of another part goes with its main one.
    fn home(&self) -> BTreeSet<Part> {
        if self.breaks {
            return [Part::Command].into();
        }
        let main: BTreeSet<Part> = self.parts.iter().copied().filter(|part| Part::DEFAULT.contains(part)).collect();
        if !main.is_empty() {
            return main;
        }
        let others: BTreeSet<Part> = self.parts.iter().copied().filter(|&part| part != Part::Command).collect();
        if others.is_empty() { self.parts.clone() } else { others }
    }

    fn replaced_by(&self, parts: &BTreeSet<Part>) -> bool {
        self.home().iter().any(|part| parts.contains(part))
    }
}

pub(crate) fn lookup<'t>(table: Option<&'t Table>, path: &[String]) -> Option<&'t Value> {
    let (leaf, folders) = path.split_last()?;
    let mut table = table?;
    for key in folders {
        table = table.get(key)?.as_table()?;
    }
    table.get(leaf)
}

pub(crate) fn insert(table: &mut Table, path: &[String], value: Value) {
    let Some((first, rest)) = path.split_first() else { return };
    if rest.is_empty() {
        table.insert(first.clone(), value);
        return;
    }
    let slot = table.entry(first.clone()).or_insert_with(|| Value::Table(Table::new()));
    if !slot.is_table() {
        *slot = Value::Table(Table::new());
    }
    if let Value::Table(inner) = slot {
        insert(inner, rest, value);
    }
}

/// Removes `path` and every table that leaves empty.
pub(crate) fn remove(table: &mut Table, path: &[String]) {
    let Some((first, rest)) = path.split_first() else { return };
    if rest.is_empty() {
        table.remove(first);
        return;
    }
    let Some(Value::Table(inner)) = table.get_mut(first) else { return };
    let held = !inner.is_empty();
    remove(inner, rest);
    if held && inner.is_empty() {
        table.remove(first);
    }
}

/// `over` laid on `base`: tables merge, every other value replaces.
pub fn overlay(base: &mut Table, over: &Table) {
    for (key, value) in over {
        match (base.get_mut(key), value) {
            (Some(Value::Table(base)), Value::Table(over)) => overlay(base, over),
            _ => drop(base.insert(key.clone(), value.clone())),
        }
    }
}

/// Which connector each screen role of a setup is here. The inverse of how an export names them.
struct Screens<'a> {
    built: Vec<&'a str>,
    external: Vec<&'a str>,
    /// The external screens that `main` takes before the others are counted.
    skip: usize,
}

enum Role<'a> {
    Not,
    /// A role this computer has no screen for.
    Missing,
    Is(&'a str),
}

impl<'a> Screens<'a> {
    fn new(connected: &'a [String], names_main: bool) -> Screens<'a> {
        let mut all: Vec<&str> = connected.iter().map(String::as_str).collect();
        all.sort_by(|a, b| natural(a, b));
        let (built, external): (Vec<&str>, Vec<&str>) = all.into_iter().partition(|name| built_in(name));
        let skip = usize::from(names_main || built.is_empty());
        Screens { built, external, skip }
    }

    fn role(&self, text: &str) -> Role<'a> {
        let Some(name) = text.strip_prefix("screen:") else { return Role::Not };
        let number = |prefix: &str| name.strip_prefix(prefix)?.parse::<usize>().ok().filter(|&n| n >= 1);
        let main = self.external.first().or(self.built.first()).copied();
        let found = if name == "main" {
            main
        } else if name == "built-in" {
            self.built.first().copied().or(main)
        } else if let Some(n) = number("built-in-") {
            self.built.get(n - 1).copied()
        } else if let Some(n) = number("other-") {
            self.external.get(self.skip + n - 1).copied()
        } else {
            return Role::Not;
        };
        found.map_or(Role::Missing, Role::Is)
    }

    /// `text` with a whole or `@` screen role as a connector; `None` when it names no screen role.
    fn connect(&self, text: &str) -> Result<Option<String>, Reason> {
        let (before, role) = match text.rsplit_once('@') {
            Some((before, role)) if role.starts_with("screen:") => (Some(before), role),
            _ => (None, text),
        };
        match self.role(role) {
            Role::Not => Ok(None),
            Role::Missing => Err(Reason::NoScreen),
            Role::Is(connector) => {
                Ok(Some(before.map_or_else(|| connector.to_owned(), |before| format!("{before}@{connector}"))))
            }
        }
    }

    /// `text` with its screen role as a connector; a role this computer lacks stays.
    fn name(&self, text: &str) -> String {
        self.connect(text).ok().flatten().unwrap_or_else(|| text.to_owned())
    }

    fn named(&self, value: &Value) -> Value {
        match value {
            Value::String(text) => Value::String(self.name(text)),
            Value::Array(array) => Value::Array(array.iter().map(|v| self.named(v)).collect()),
            Value::Table(table) => Value::Table(table.iter().map(|(k, v)| (self.name(k), self.named(v))).collect()),
            other => other.clone(),
        }
    }
}

fn mentions(tree: &Table, text: &str) -> bool {
    fn within(value: &Value, text: &str) -> bool {
        match value {
            Value::String(found) => found.ends_with(text),
            Value::Array(array) => array.iter().any(|value| within(value, text)),
            Value::Table(table) => mentions(table, text),
            _ => false,
        }
    }
    tree.iter().any(|(key, value)| key.ends_with(text) || within(value, text))
}

/// Turns the values of a setup back into this computer's: `~`, screen roles and packed pictures.
struct Localize<'a> {
    scopes: &'a Scopes,
    file: &'a Setup,
    home: &'a str,
    checked_home: Home,
    images_dir: &'a Path,
    screens: Screens<'a>,
    images: BTreeMap<String, Vec<u8>>,
    left: BTreeSet<LeftOut>,
}

impl Localize<'_> {
    fn leave(&mut self, owner: &str, path: &[Seg], reason: Reason) {
        self.left.insert(LeftOut { owner: owner.to_owned(), path: show_path(path), reason });
    }

    fn picture(&mut self, name: &str) -> Result<String, Reason> {
        let blob = self.file.files.get(name).filter(|_| name.starts_with("images/"));
        let Some(Data::Bytes(bytes)) = blob.map(|blob| &blob.data) else { return Err(Reason::Unreadable) };
        let extension = name.rsplit('.').next().unwrap_or_default();
        let cleaned = admit_picture(extension, bytes, &self.checked_home)?;
        let local = format!("{}.{extension}", &sha256(&cleaned)[..16]);
        let path = self.images_dir.join(&local).to_str().map(str::to_owned).ok_or(Reason::Unreadable)?;
        self.images.insert(local, cleaned);
        Ok(path)
    }

    fn string(&mut self, text: &str, command: bool) -> Result<String, Reason> {
        if let Some(name) = text.strip_prefix("setup:")
            && name.starts_with("images/")
        {
            return self.picture(name);
        }
        if let Some(connected) = self.screens.connect(text)? {
            return Ok(connected);
        }
        match text.strip_prefix('~') {
            Some(rest) if !command && (rest.is_empty() || rest.starts_with('/')) => Ok(format!("{}{rest}", self.home)),
            _ => Ok(text.to_owned()),
        }
    }

    fn whole(&mut self, value: &Value, command: bool) -> Result<Value, Reason> {
        Ok(match value {
            Value::String(text) => Value::String(self.string(text, command)?),
            Value::Array(array) => {
                Value::Array(array.iter().map(|v| self.whole(v, command)).collect::<Result<_, _>>()?)
            }
            Value::Table(table) => {
                let mut out = Table::new();
                for (key, value) in table {
                    // A key is never a path.
                    out.insert(self.string(key, true)?, self.whole(value, command)?);
                }
                Value::Table(out)
            }
            other => other.clone(),
        })
    }

    fn table(&mut self, owner: &str, nodes: &Nodes<'_>, table: &Table, at: &mut Vec<Seg>) -> Option<Table> {
        let mut out = Table::new();
        let mut broken = false;
        for (key, value) in table {
            at.push(Seg::Key(key.clone()));
            let found = match self.string(key, true) {
                Ok(name) => self.value(owner, &nodes.key(key), value, at).map(|value| (name, value)),
                Err(reason) => {
                    self.leave(owner, at, reason);
                    None
                }
            };
            match found {
                Some((name, value)) => drop(out.insert(name, value)),
                // A shortcut is broken without what it does.
                None => broken |= nodes.holds_action() && matches!(key.as_str(), "action" | "release_action"),
            }
            at.pop();
        }
        (!broken && (table.is_empty() || !out.is_empty())).then_some(out)
    }

    /// A listed value on this computer; `None` when nothing of it can be used here.
    fn value(&mut self, owner: &str, nodes: &Nodes<'_>, value: &Value, at: &mut Vec<Seg>) -> Option<Value> {
        match value {
            Value::Table(table) if nodes.has_keys() => self.table(owner, nodes, table, at).map(Value::Table),
            Value::Array(array) if nodes.has_items() && all_tables(array) => {
                let items = nodes.items();
                let mut out = Vec::new();
                for (index, table) in array.iter().filter_map(Value::as_table).enumerate() {
                    at.push(Seg::Index(index));
                    out.extend(self.table(owner, &items, table, at).map(Value::Table));
                    at.pop();
                }
                (array.is_empty() || !out.is_empty()).then_some(Value::Array(out))
            }
            _ => {
                let part = nodes.listed().and_then(|(class, _)| self.scopes.part_of(class, value));
                match self.whole(value, part == Some(Part::Command)) {
                    Ok(value) => Some(value),
                    Err(reason) => {
                        self.leave(owner, at, reason);
                        None
                    }
                }
            }
        }
    }

    fn path(&mut self, path: &[String]) -> Result<Key, Reason> {
        path.iter().map(|segment| self.string(segment, true)).collect()
    }

    /// The text of a whole file as this computer keeps it: `~` in JSON and TOML becomes the home folder.
    fn file_bytes(&self, name: &str, bytes: &[u8]) -> Vec<u8> {
        fn toml_value(value: &mut Value, home: &str) -> bool {
            match value {
                Value::String(text) => expand(text, home),
                Value::Array(array) => array.iter_mut().fold(false, |found, v| toml_value(v, home) | found),
                Value::Table(table) => table.iter_mut().fold(false, |found, (_, v)| toml_value(v, home) | found),
                _ => false,
            }
        }
        fn json_value(value: &mut serde_json::Value, home: &str) -> bool {
            use serde_json::Value as Json;
            match value {
                Json::String(text) => expand(text, home),
                Json::Array(array) => array.iter_mut().fold(false, |found, v| json_value(v, home) | found),
                Json::Object(object) => object.values_mut().fold(false, |found, v| json_value(v, home) | found),
                _ => false,
            }
        }
        fn expand(text: &mut String, home: &str) -> bool {
            let found = text == "~" || text.starts_with("~/");
            if found {
                text.replace_range(..1, home);
            }
            found
        }
        let rewritten = std::str::from_utf8(bytes).ok().and_then(|text| match name.rsplit('.').next() {
            Some("toml") => {
                let mut value = Value::Table(toml::from_str(text).ok()?);
                toml_value(&mut value, self.home).then(|| toml::to_string(&value).ok()).flatten()
            }
            Some("json") => {
                let mut value: serde_json::Value = serde_json::from_str(text).ok()?;
                let found = json_value(&mut value, self.home);
                found.then(|| serde_json::to_string_pretty(&value).ok().map(|out| out + "\n")).flatten()
            }
            _ => None,
        });
        rewritten.map_or_else(|| bytes.to_vec(), String::into_bytes)
    }
}

/// The comment lines at the top of a settings file.
fn header(text: &[u8]) -> &[u8] {
    let mut end = 0;
    for line in text.split_inclusive(|&b| b == b'\n') {
        let start = line.trim_ascii_start();
        if !(start.is_empty() || start.starts_with(b"#")) {
            break;
        }
        end += line.len();
    }
    &text[..end]
}

/// A settings file that now holds `after`. One whose settings stay the same keeps its bytes.
pub fn rewrite(old: Option<&[u8]>, before: &Table, after: &Table) -> Result<Option<Vec<u8>>> {
    if before == after {
        return Ok(old.map(<[u8]>::to_vec));
    }
    if old.is_none() && after.is_empty() {
        return Ok(None);
    }
    let mut out = header(old.unwrap_or_default()).to_vec();
    if !out.is_empty() && !out.ends_with(b"\n") {
        out.push(b'\n');
    }
    out.extend(toml::to_string(after).context("the settings cannot be written")?.into_bytes());
    Ok(Some(out))
}

/// The settings in a file of ours or of an owner; a missing file holds none.
pub fn document(entry: &str, text: Option<&[u8]>) -> Result<Table> {
    let Some(text) = text else { return Ok(Table::new()) };
    let parsed = std::str::from_utf8(text).ok().and_then(|text| toml::from_str(text).ok());
    parsed.ok_or_else(|| {
        let message = format!("{entry} cannot be read.");
        Fail::new("own-file", message, "Fix that file; nothing was written.").into()
    })
}

/// Both sets of values for every owner; `over` wins.
pub fn effective(over: &Trees, under: &Trees) -> Trees {
    let mut out = under.clone();
    for (owner, tree) in over {
        overlay(out.entry(owner.clone()).or_default(), tree);
    }
    out
}

/// A command as the review shows it, a plugin with where it comes from.
fn command_text(owner: &str, path: &[String], value: &Value, all: &Trees) -> String {
    let mut text = match value {
        Value::String(text) => text.clone(),
        other => other.to_string(),
    };
    let plugin = owner == "shell"
        && (path.first().is_some_and(|key| key == "plugin_settings") || path == ["plugins", "enabled"]);
    let sources = plugin.then(|| lookup(all.get("shell"), &["plugins".to_owned(), "source".to_owned()])).flatten();
    if let Some(sources) = sources {
        text.push_str("\nsources: ");
        text.push_str(&sources.to_string());
    }
    text
}

fn blob_bytes<'a>(setup: &'a Setup, name: &str) -> Option<&'a [u8]> {
    match &setup.files.get(name)?.data {
        Data::Bytes(bytes) => Some(bytes),
        Data::Path(_) | Data::Unread => None,
    }
}

/// The setup as the export rules let it in, for the parts given.
pub(crate) fn admitted(
    scopes: &Scopes,
    file: &Setup,
    parts: BTreeSet<Part>,
    home: &Path,
) -> Result<(Setup, Vec<LeftOut>)> {
    let mut files = Vec::new();
    for (name, blob) in file.files.iter().filter(|(name, _)| name.starts_with("files/")) {
        let Data::Bytes(bytes) = &blob.data else { anyhow::bail!("{name} was not read") };
        files.push(RawFile { name: name.clone(), bytes: bytes.clone() });
    }
    let inputs = Inputs {
        merged: file.trees.clone(),
        full: file.lock.clone(),
        andromeda: file.head.andromeda.clone(),
        files,
        left_out: Vec::new(),
        own: file.head.own.clone(),
        exec: file.files.iter().filter(|(_, blob)| blob.exec).map(|(name, _)| name.clone()).collect(),
    };
    let options = Options { parts, name: file.head.name.clone(), created: None };
    let mut pictures = Pictures::new(home);
    pictures.seal();
    Ok(admit(scopes, &inputs, &options, &mut pictures))
}

fn file_text(setup: &Setup, name: &str) -> String {
    blob_bytes(setup, name).map(|bytes| String::from_utf8_lossy(bytes).into_owned()).unwrap_or_default()
}

/// Every command of these settings and of the files `setup` carries, as a review shows it; none is taken.
pub fn command_units(scopes: &Scopes, trees: &Trees, setup: &Setup) -> Vec<CommandUnit> {
    let unit = |owner: &str, path: String, text: String| CommandUnit {
        owner: owner.to_owned(),
        path,
        text,
        taken: false,
        own: None,
    };
    let mut out = Vec::new();
    for (owner, tree) in trees {
        for (path, found) in units(scopes, owner, Some(tree)) {
            if Facts::of(scopes, &found).command {
                let text = command_text(owner, &path, found.value, trees);
                out.push(unit(owner, show_path(&segments(&path)), text));
            }
        }
    }
    let files = setup.files.keys().filter(|name| scopes.file_part(name) == Some(Part::Command));
    out.extend(files.map(|name| unit("files", name.clone(), file_text(setup, name))));
    out
}

/// Every command unit of the setup, as `(owner, path)`: what `--command` may name.
pub fn command_names(scopes: &Scopes, file: &Setup, home: &Path) -> Result<BTreeSet<(String, String)>> {
    let (all, _) = admitted(scopes, file, applied(Part::ALL), home)?;
    let units = command_units(scopes, &effective(&all.trees, &all.lock), &all);
    let own = own_units(&file.head.own, &all).into_keys().map(|entry| ("files".to_owned(), own_path(entry)));
    Ok(units.into_iter().map(|unit| (unit.owner, unit.path)).chain(own).collect())
}

/// Your own files in a setup by the entry each belongs to: the entry name and the path below home.
fn own_units<'s>(list: &'s [String], setup: &'s Setup) -> BTreeMap<&'s str, Vec<(&'s str, &'s str)>> {
    let mut units: BTreeMap<&str, Vec<(&str, &str)>> = BTreeMap::new();
    for name in setup.files.keys() {
        if let Some(relative) = name.strip_prefix(own::PREFIX) {
            units.entry(own::entry_of(list, relative)).or_default().push((name.as_str(), relative));
        }
    }
    units
}

/// How `--command files:PATH` and the list of commands name an entry.
fn own_path(entry: &str) -> String {
    format!("~/{entry}")
}

/// One command unit for each entry of your own files, and the changes of those that are taken.
fn own_files(
    admitted: &Admitted,
    choice: &Choice,
    here: &Here<'_>,
    list: &[String],
    picked: &mut Picked,
    files: &mut BTreeMap<String, Change>,
) -> Result<()> {
    let all = &admitted.all;
    let total: u64 =
        all.files.iter().filter(|(name, _)| name.starts_with(own::PREFIX)).map(|(_, blob)| blob.size).sum();
    for (entry, names) in own_units(list, all) {
        let path = own_path(entry);
        let taken =
            choice.parts.contains(&Part::Files) || choice.commands.contains(&("files".to_owned(), path.clone()));
        let (mut lines, mut replaced) = (Vec::new(), 0);
        for &(name, relative) in &names {
            let exists = here.home.get(&format!("home/{relative}")).is_some_and(|file| file.exists);
            replaced += usize::from(exists);
            let size = all.files.get(name).map_or(0, |blob| blob.size);
            lines.push(format!("~/{relative}, {size} bytes, {}", if exists { "replaced" } else { "new" }));
        }
        let folder = names.iter().any(|&(_, relative)| relative != entry);
        let own = Some(OwnUnit { folder, files: names.len(), replaced });
        let text = lines.join("\n");
        picked.commands.insert(CommandUnit { owner: "files".to_owned(), path: path.clone(), text, taken, own });
        if !taken {
            continue;
        }
        if total > own::LIMIT {
            return Err(own::too_large(total));
        }
        picked.taken.insert(("files".to_owned(), path));
        for (name, relative) in names {
            let local = format!("home/{relative}");
            let state = here.home.get(&local).with_context(|| format!("{local} was not looked at"))?;
            match &state.blocked {
                Some(Block::Left(reason)) => {
                    let left = LeftOut { owner: "files".to_owned(), path: name.to_owned(), reason: *reason };
                    picked.blocked.insert(left);
                }
                Some(Block::Managed(path)) => return Err(managed(path)),
                None => {
                    let Some(blob) = all.files.get(name) else { continue };
                    let new = blob_bytes(all, name).map(<[u8]>::to_vec);
                    let own = OwnChange { exec: (state.exec, blob.exec), made: state.missing.clone() };
                    let change = Change { old: here.text(&local).map(<[u8]>::to_vec), new, own: Some(own) };
                    if !change.unchanged() {
                        files.insert(local, change);
                    }
                }
            }
        }
    }
    Ok(())
}

/// The pictures the setup's settings name: `owner:path` to file name, and each file's cleaned bytes.
pub type Named = (BTreeMap<String, String>, BTreeMap<String, Vec<u8>>);

pub fn named_pictures(scopes: &Scopes, file: &Setup, home: &Path) -> Result<Named> {
    fn find<'v>(value: &'v Value, out: &mut Vec<&'v str>) {
        match value {
            Value::String(text) => out.extend(text.strip_prefix("setup:").filter(|name| name.starts_with("images/"))),
            Value::Array(array) => array.iter().for_each(|value| find(value, out)),
            Value::Table(table) => table.values().for_each(|value| find(value, out)),
            _ => {}
        }
    }
    let (all, _) = admitted(scopes, file, applied(Part::ALL), home)?;
    let home = Home::new(home);
    let (mut names, mut files) = (BTreeMap::new(), BTreeMap::new());
    for (owner, tree) in &effective(&all.trees, &all.lock) {
        for (path, (_, value)) in scopes.leaves(owner, tree) {
            let mut found = Vec::new();
            find(value, &mut found);
            for name in found {
                let extension = name.rsplit('.').next().unwrap_or_default();
                let Some(bytes) = blob_bytes(file, name) else { continue };
                let Ok(cleaned) = admit_picture(extension, bytes, &home) else { continue };
                let base = name.trim_start_matches("images/").to_owned();
                names.insert(format!("{owner}:{}", show_path(&path)), base.clone());
                files.insert(base, cleaned);
            }
        }
    }
    Ok((names, files))
}

/// The three ways the export rules let the setup in.
struct Admitted {
    /// Every part but the system: what there is, commands included.
    all: Setup,
    /// The chosen parts: what a unit that is not taken one by one gets.
    base: Setup,
    /// The chosen parts and everything a taken command needs.
    taken: Setup,
}

/// The units chosen here: those a replaced part removes, and those that stay.
#[derive(Default)]
struct Chosen {
    gone: BTreeMap<String, BTreeSet<Key>>,
    stays: BTreeMap<String, BTreeSet<Key>>,
}

fn chosen_here(scopes: &Scopes, here: &Here<'_>, parts: &BTreeSet<Part>, mode: Mode) -> Result<Chosen> {
    // The owners' answer, and each app's own file.
    let mut merged = here.merged.clone();
    for app in scopes.apps() {
        let entry = app_file(app);
        merged.insert(format!("app.{app}"), document(&entry, here.text(&entry))?);
    }
    let mut chosen = Chosen::default();
    for (owner, tree) in &merged {
        for (path, unit) in units(scopes, owner, Some(tree)) {
            let replaced = mode == Mode::Replace && Facts::of(scopes, &unit).replaced_by(parts);
            let list = if replaced { &mut chosen.gone } else { &mut chosen.stays };
            list.entry(owner.clone()).or_default().insert(path);
        }
    }
    Ok(chosen)
}

/// The values of one admitted setup with the lock values that count, and those lock values alone. `differs` marks the
/// lock values that are not this version's defaults.
fn with_lock(
    scopes: &Scopes,
    setup: &Setup,
    differs: Option<&Trees>,
    chosen_here: &Chosen,
    localize: &mut Localize<'_>,
) -> (Trees, Trees) {
    let mut lock = Trees::new();
    let Some(differs) = differs else { return (setup.trees.clone(), lock) };
    for (owner, tree) in &setup.lock {
        let mut changed = differs.get(owner).map(|mask| within(tree, mask)).unwrap_or_default();
        let in_setup = units(scopes, owner, setup.trees.get(owner));
        let kept: Vec<Key> = units(scopes, owner, Some(&changed))
            .into_keys()
            .filter(|path| !in_setup.contains_key(path))
            // A unit chosen here that no chosen part replaces stays as it is.
            .filter(|path| {
                let local = localize.path(path);
                local.is_ok_and(|local| chosen_here.stays.get(owner).is_some_and(|stays| stays.contains(&local)))
            })
            .collect();
        for path in &kept {
            remove(&mut changed, path);
        }
        if !changed.is_empty() {
            lock.insert(owner.clone(), changed);
        }
    }
    (effective(&setup.trees, &lock), lock)
}

/// The values of `tree` at the paths `mask` has.
fn within(tree: &Table, mask: &Table) -> Table {
    let mut out = Table::new();
    for (key, value) in tree {
        match (value, mask.get(key)) {
            (Value::Table(value), Some(Value::Table(mask))) => {
                let inner = within(value, mask);
                if !inner.is_empty() || value.is_empty() {
                    out.insert(key.clone(), Value::Table(inner));
                }
            }
            (value, Some(_)) => drop(out.insert(key.clone(), value.clone())),
            (_, None) => {}
        }
    }
    out
}

/// The values of `lock` that are not this version's defaults; a shortcut or a corner comes whole. `default` names
/// screens by connector, `lock` by role.
fn differing(nodes: &Nodes<'_>, lock: &Table, default: Option<&Table>, screens: &Screens<'_>) -> Table {
    let mut out = Table::new();
    for (key, value) in lock {
        let nodes = nodes.key(key);
        let default = default.and_then(|table| table.get(&screens.name(key)));
        match value {
            Value::Table(inner) if nodes.has_keys() => {
                let changed = differing(&nodes, inner, default.and_then(Value::as_table), screens);
                if !changed.is_empty() {
                    let whole = if nodes.holds_action() { inner.clone() } else { changed };
                    out.insert(key.clone(), Value::Table(whole));
                }
            }
            _ => {
                if !default.is_some_and(|default| same(&screens.named(value), default)) {
                    out.insert(key.clone(), value.clone());
                }
            }
        }
    }
    out
}

/// What the setup sets, and what was noted while choosing it.
#[derive(Default)]
struct Picked {
    set: Trees,
    units: BTreeMap<String, BTreeMap<Key, Value>>,
    commands: BTreeSet<CommandUnit>,
    taken: BTreeSet<(String, String)>,
    needs_part: BTreeSet<LeftOut>,
    /// Your own files that are taken but cannot be written here.
    blocked: BTreeSet<LeftOut>,
    defaults: BTreeMap<Part, usize>,
}

impl Picked {
    /// Counts the lock values inside the unit at `path`.
    fn count_defaults(&mut self, scopes: &Scopes, owner: &str, lock: Option<&Table>, path: &[String]) {
        for (leaf, (part, _)) in lock.map(|tree| scopes.leaves(owner, tree)).unwrap_or_default() {
            let keys = leaf.iter().map_while(|segment| match segment {
                Seg::Key(key) => Some(key),
                Seg::Index(_) => None,
            });
            if keys.take(path.len()).eq(path.iter()) {
                *self.defaults.entry(part).or_default() += 1;
            }
        }
    }
}

/// Goes through every unit of the setup and takes those the choice covers.
fn pick(
    scopes: &Scopes,
    admitted: &Admitted,
    choice: &Choice,
    defaults: Option<&Trees>,
    chosen_here: &Chosen,
    localize: &mut Localize<'_>,
) -> Picked {
    let parts = applied(choice.parts.iter().copied());
    // Decided on the file's whole lock, which holds what the defaults were exported as; a choice of parts takes keys
    // out of it.
    let differs: Option<Trees> = defaults.map(|defaults| {
        let owners = admitted.all.lock.iter();
        owners
            .map(|(owner, tree)| {
                let differs = differing(&scopes.root(owner), tree, defaults.get(owner), &localize.screens);
                (owner.clone(), differs)
            })
            .collect()
    });
    let (all, all_lock) = with_lock(scopes, &admitted.all, differs.as_ref(), chosen_here, localize);
    let (base, base_lock) = with_lock(scopes, &admitted.base, differs.as_ref(), chosen_here, localize);
    let (with_commands, _) = with_lock(scopes, &admitted.taken, differs.as_ref(), chosen_here, localize);
    let mut picked = Picked::default();
    for (owner, tree) in &all {
        for (path, unit) in units(scopes, owner, Some(tree)) {
            let facts = Facts::of(scopes, &unit);
            let at = segments(&path);
            let shown = show_path(&at);
            let taken = facts.command && choice.takes(owner, &shown);
            if facts.command {
                let text = command_text(owner, &path, unit.value, &all);
                let unit = CommandUnit { owner: owner.clone(), path: shown.clone(), text, taken, own: None };
                picked.commands.insert(unit);
            }
            let in_base = lookup(base.get(owner), &path);
            let value = if taken {
                picked.taken.insert((owner.clone(), shown));
                lookup(with_commands.get(owner), &path)
            } else if facts.replaced_by(&parts) {
                in_base
            } else {
                if in_base.is_some() {
                    let left = LeftOut { owner: owner.clone(), path: shown, reason: Reason::NeedsPart };
                    picked.needs_part.insert(left);
                }
                None
            };
            let Some(value) = value else { continue };
            let local = match localize.path(&path) {
                Ok(local) => local,
                Err(reason) => {
                    localize.leave(owner, &at, reason);
                    continue;
                }
            };
            let Some(value) = localize.value(owner, &unit.nodes, value, &mut at.clone()) else { continue };
            insert(picked.set.entry(owner.clone()).or_default(), &local, value.clone());
            picked.units.entry(owner.clone()).or_default().insert(local, value);
            let lock = if taken { all_lock.get(owner) } else { base_lock.get(owner) };
            picked.count_defaults(scopes, owner, lock, &path);
        }
    }
    picked
}

/// The paths a layer drops (`protocol/setup_layer.h`).
fn dropped_paths(layer: &Table) -> BTreeSet<Key> {
    let paths = layer.get("drop").and_then(Value::as_array).into_iter().flatten();
    paths
        .filter_map(Value::as_array)
        .map(|path| path.iter().filter_map(Value::as_str).map(str::to_owned).collect::<Key>())
        .filter(|path| !path.is_empty())
        .collect()
}

/// A layer file: no dropped path lies below another one.
fn layer(dropped: &BTreeSet<Key>, settings: Table) -> Table {
    let mut kept: Vec<&Key> = Vec::new();
    for path in dropped {
        if !kept.last().is_some_and(|above| path.starts_with(above)) {
            kept.push(path);
        }
    }
    let mut out = Table::new();
    if !kept.is_empty() {
        let paths = kept.into_iter().map(|path| Value::Array(path.iter().cloned().map(Value::String).collect()));
        out.insert("drop".to_owned(), Value::Array(paths.collect()));
    }
    if !settings.is_empty() {
        out.insert("settings".to_owned(), Value::Table(settings));
    }
    out
}

/// The layer in use without what goes, plus what is set.
fn new_layers(file: &Setup, here: &Here<'_>, gone: &BTreeMap<String, BTreeSet<Key>>, picked: &Picked) -> Trees {
    let mut layers = Trees::new();
    for owner in LAYERS {
        let old = here.layers.get(owner).cloned().unwrap_or_default();
        let mut settings = old.get("settings").and_then(Value::as_table).cloned().unwrap_or_default();
        let old_version = settings.get(SHELL_VERSION).and_then(Value::as_integer);
        let held = settings.keys().any(|key| key != SHELL_VERSION);
        let owner_gone = gone.get(owner).cloned().unwrap_or_default();
        for path in &owner_gone {
            remove(&mut settings, path);
        }
        let owner_set = picked.units.get(owner);
        for (path, value) in owner_set.into_iter().flatten() {
            insert(&mut settings, path, value.clone());
        }
        if owner == "shell"
            && owner_set.is_some()
            && let Some(&version) = file.head.version.get(owner)
        {
            // The shell migrates the layer as one: from the older version, so that nothing in it is skipped.
            let version = old_version.filter(|_| held).map_or(version, |old| old.min(version));
            settings.insert(SHELL_VERSION.to_owned(), Value::Integer(version));
        }
        let mut dropped = dropped_paths(&old);
        dropped.extend(owner_gone);
        layers.insert(owner.to_owned(), layer(&dropped, settings));
    }
    layers
}

/// The settings files: the owners' without what goes, the apps' with what is set as well.
fn settings_files(
    scopes: &Scopes,
    here: &Here<'_>,
    gone: &BTreeMap<String, BTreeSet<Key>>,
    picked: &Picked,
) -> Result<BTreeMap<String, Change>> {
    let mut files = BTreeMap::new();
    for (owner, entry) in OWNER_FILES {
        let before = document(entry, here.text(entry))?;
        let mut after = before.clone();
        let screens_only = entry == DISPLAYS;
        for path in gone.get(owner).into_iter().flatten() {
            if !screens_only || path.first().is_some_and(|key| key == "output") {
                for path in here.spellings(owner, &after, path) {
                    remove(&mut after, &path);
                }
            }
        }
        let new = rewrite(here.text(entry), &before, &after)?;
        files.insert(entry.to_owned(), here.change(entry, new));
    }
    for app in scopes.apps() {
        let (owner, entry) = (format!("app.{app}"), app_file(app));
        let before = document(&entry, here.text(&entry))?;
        let mut after = before.clone();
        for path in gone.get(&owner).into_iter().flatten() {
            remove(&mut after, path);
        }
        for (path, value) in picked.units.get(&owner).into_iter().flatten() {
            insert(&mut after, path, value.clone());
        }
        let new = rewrite(here.text(&entry), &before, &after)?;
        if new.as_deref() != here.text(&entry) {
            files.insert(entry.clone(), here.change(&entry, new));
        }
    }
    Ok(files)
}

fn below(path: &str, folder: &str) -> bool {
    path.strip_prefix(folder).is_some_and(|rest| rest.starts_with('/'))
}

/// The whole files to write, and in Replace those to remove.
fn whole_files(
    scopes: &Scopes,
    admitted: &Admitted,
    choice: &Choice,
    here: &Here<'_>,
    localize: &Localize<'_>,
    picked: &mut Picked,
) -> Result<BTreeMap<String, Change>> {
    let command_file = |name: &str| scopes.file_part(name) == Some(Part::Command);
    let mut wanted: BTreeMap<&str, &[u8]> = BTreeMap::new();
    // Your own files are commands, and travel as they are: `own_files` takes them.
    let whole = |name: &&String| !command_file(name) && !name.starts_with(own::PREFIX);
    for name in admitted.base.files.keys().filter(whole) {
        wanted.extend(blob_bytes(&admitted.base, name).map(|bytes| (name.as_str(), bytes)));
    }
    for name in admitted.all.files.keys().filter(|name| command_file(name)) {
        let taken = choice.takes("files", name);
        let text = file_text(&admitted.all, name);
        let unit = CommandUnit { owner: "files".to_owned(), path: name.clone(), text, taken, own: None };
        picked.commands.insert(unit);
        if taken {
            picked.taken.insert(("files".to_owned(), name.clone()));
            wanted.extend(blob_bytes(&admitted.taken, name).map(|bytes| (name.as_str(), bytes)));
        }
    }
    if let Some(name) = wanted.keys().find(|name| wanted.keys().any(|other| below(other, name))) {
        let message = format!("The setup holds both a file and a folder named {name}.");
        return Err(Fail::new("bad-name", message, "Export the setup again.").into());
    }
    let mut files = BTreeMap::new();
    for (name, bytes) in wanted {
        let Some(entry) = name.strip_prefix("files/") else { continue };
        let new = localize.file_bytes(name, bytes);
        if here.text(entry) != Some(new.as_slice()) {
            files.insert(entry.to_owned(), here.change(entry, Some(new)));
        }
    }
    let parts = applied(choice.parts.iter().copied());
    let exact = scopes.files.iter().filter(|rule| !rule.folder && choice.mode == Mode::Replace);
    for rule in exact.filter(|rule| rule.part.is_some_and(|part| parts.contains(&part))) {
        let entry = format!("{}/{}", rule.root.name(), rule.path);
        // A file the setup has but may not bring is not a file it lacks.
        if !localize.file.files.contains_key(&format!("files/{entry}")) && here.text(&entry).is_some() {
            files.insert(entry.clone(), here.change(&entry, None));
        }
    }
    Ok(files)
}

/// The system's settings and files of a setup, which are not applied yet.
fn later(scopes: &Scopes, file: &Setup) -> Vec<LeftOut> {
    let mut out = Vec::new();
    for (owner, tree) in &file.trees {
        for (path, (part, _)) in scopes.leaves(owner, tree) {
            if part == Part::System {
                out.push(LeftOut { owner: owner.clone(), path: show_path(&path), reason: Reason::Later });
            }
        }
    }
    let files = file.files.keys().filter(|name| scopes.file_part(name) == Some(Part::System));
    out.extend(files.map(|name| LeftOut { owner: "files".to_owned(), path: name.clone(), reason: Reason::Later }));
    out
}

/// What the export rules refused, without the commands that are taken after all, and what else stays behind.
fn left_out(scopes: &Scopes, choice: &Choice, refused: Vec<LeftOut>, picked: &Picked, file: &Setup) -> Vec<LeftOut> {
    let taken = |item: &LeftOut| {
        picked.taken.iter().any(|(owner, path)| {
            item.owner == *owner
                && item
                    .path
                    .strip_prefix(path.as_str())
                    .is_some_and(|rest| rest.is_empty() || rest.starts_with(['.', '[']))
        })
    };
    let mut out: BTreeSet<LeftOut> =
        refused.into_iter().filter(|item| !(item.reason == Reason::Command && taken(item))).collect();
    out.extend(picked.needs_part.iter().cloned());
    if choice.parts.contains(&Part::System) {
        out.extend(later(scopes, file));
    }
    out.into_iter().collect()
}

/// What applying `file` changes here. `defaults` are this version's defaults in the form a setup is written in, with
/// screens by connector; without them no value of the lock is used yet.
pub fn plan(
    scopes: &Scopes,
    file: &Setup,
    choice: &Choice,
    here: &Here<'_>,
    local: &Local<'_>,
    defaults: Option<&Trees>,
) -> Result<Plan> {
    let parts = applied(choice.parts.iter().copied());
    let widened = applied(parts.iter().copied().chain(Part::DEFAULT).chain([Part::Command]));
    let (all, refused_of_all) = admitted(scopes, file, applied(Part::ALL), local.home)?;
    let (base, refused) = admitted(scopes, file, parts.clone(), local.home)?;
    let (taken, _) = admitted(scopes, file, widened, local.home)?;
    let admitted = Admitted { all, base, taken };
    let home = local.home.to_str().ok_or_else(|| Fail::new("no-home", "The home folder is not set.", "Set HOME."))?;
    let names_main = file.trees.values().chain(file.lock.values()).any(|tree| mentions(tree, "screen:main"));
    let mut localize = Localize {
        scopes,
        file,
        home,
        checked_home: Home::new(local.home),
        images_dir: local.images,
        screens: Screens::new(local.screens, names_main),
        images: BTreeMap::new(),
        left: BTreeSet::new(),
    };

    let chosen = chosen_here(scopes, here, &parts, choice.mode)?;
    let defaults = defaults.filter(|_| choice.mode == Mode::Replace);
    let mut picked = pick(scopes, &admitted, choice, defaults, &chosen, &mut localize);
    // What goes: every unit chosen here in a replaced part, and every unit that is set.
    let mut gone = chosen.gone;
    for (owner, units) in &picked.units {
        gone.entry(owner.clone()).or_default().extend(units.keys().cloned());
    }
    let layers = new_layers(file, here, &gone, &picked);
    let mut files = settings_files(scopes, here, &gone, &picked)?;
    files.extend(whole_files(scopes, &admitted, choice, here, &localize, &mut picked)?);
    own_files(&admitted, choice, here, &file.head.own, &mut picked, &mut files)?;
    let mut left = left_out(scopes, choice, refused, &picked, file);
    left.extend(std::mem::take(&mut localize.left));
    left.extend(std::mem::take(&mut picked.blocked));
    // What an entry that is taken one by one left behind: the chosen parts do not hold it.
    left.extend(refused_of_all.into_iter().filter(|item| {
        let relative = item.path.strip_prefix(own::PREFIX);
        relative.is_some_and(|relative| {
            let entry = own_path(own::entry_of(&file.head.own, relative));
            picked.taken.contains(&("files".to_owned(), entry))
        })
    }));
    left.sort();
    left.dedup();
    Ok(Plan {
        layers,
        files,
        images: localize.images,
        set: picked.set,
        left_out: left,
        commands: picked.commands.into_iter().collect(),
        defaults: picked.defaults,
    })
}

/// What stands in a layer to be compared: absent and empty are the same.
pub fn same_layer(a: Option<&Table>, b: Option<&Table>) -> bool {
    let empty = Table::new();
    a.unwrap_or(&empty) == b.unwrap_or(&empty)
}
