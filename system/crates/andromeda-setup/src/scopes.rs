//! `protocol/settings-scopes.toml`: which part of a setup every setting and data file belongs to.

use crate::{Part, own};
use anyhow::{Context, Result};
use std::collections::{BTreeMap, BTreeSet};
use toml::{Table, Value};

const DATA: &str = include_str!("../../../../protocol/settings-scopes.toml");

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Class {
    Part(Part),
    /// The part, or command when the value starts a program.
    Action(Part),
    /// The part, or command when the value holds more than listed messages to our own shell.
    Message(Part),
    Never,
    /// Its owner writes it after another setting: it is no choice of the user.
    Derived,
}

#[derive(Debug, Default)]
pub struct Node {
    keys: BTreeMap<String, Node>,
    any: Option<Box<Node>>,
    items: Option<Box<Node>>,
    class: Option<Class>,
    pattern: String,
    /// Of the entries of a list: the fields that say which is which.
    identity: Vec<String>,
}

/// Every listed path that matches the walk so far, exact names before `<…>`.
#[derive(Debug, Clone)]
pub struct Nodes<'a>(Vec<&'a Node>);

impl<'a> Nodes<'a> {
    #[must_use]
    pub fn key(&self, key: &str) -> Nodes<'a> {
        let exact = self.0.iter().filter_map(|node| node.keys.get(key));
        let any = self.0.iter().filter_map(|node| node.any.as_deref());
        Nodes(exact.chain(any).collect())
    }

    #[must_use]
    pub fn items(&self) -> Nodes<'a> {
        Nodes(self.0.iter().filter_map(|node| node.items.as_deref()).collect())
    }

    pub fn has_keys(&self) -> bool {
        self.0.iter().any(|node| !node.keys.is_empty() || node.any.is_some())
    }

    pub fn has_items(&self) -> bool {
        self.0.iter().any(|node| node.items.is_some())
    }

    /// Of the entries of a list.
    pub fn identity(&self) -> &'a [String] {
        let named = self.0.iter().find(|node| !node.identity.is_empty());
        named.map_or(&[], |node| node.identity.as_slice())
    }

    /// A table with what it does on press or release: a shortcut or a hot corner.
    pub fn holds_action(&self) -> bool {
        self.0.iter().any(|node| node.keys.contains_key("action") || node.keys.contains_key("release_action"))
    }

    pub fn listed(&self) -> Option<(Class, &'a str)> {
        self.0.iter().find_map(|node| node.class.map(|class| (class, node.pattern.as_str())))
    }

    /// Whether a listed path below here can belong to one of `parts`.
    pub fn reaches(&self, parts: &BTreeSet<Part>) -> bool {
        self.0.iter().any(|node| reaches(node, parts))
    }
}

fn reaches(node: &Node, parts: &BTreeSet<Part>) -> bool {
    let own = match node.class {
        Some(Class::Part(part)) => parts.contains(&part),
        Some(Class::Action(part) | Class::Message(part)) => parts.contains(&part) || parts.contains(&Part::Command),
        Some(Class::Never | Class::Derived) | None => false,
    };
    own || node.keys.values().chain(node.any.as_deref()).chain(node.items.as_deref()).any(|n| reaches(n, parts))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Root {
    Config,
    Data,
    State,
}

impl Root {
    pub const fn name(self) -> &'static str {
        match self {
            Root::Config => "config",
            Root::Data => "data",
            Root::State => "state",
        }
    }

    pub(crate) fn from_name(name: &str) -> Option<Root> {
        [Root::Config, Root::Data, Root::State].into_iter().find(|root| root.name() == name)
    }
}

#[derive(Debug, Clone)]
pub struct FileRule {
    pub root: Root,
    /// Relative to the root's `andromeda` folder, without a trailing `/`.
    pub path: String,
    pub folder: bool,
    /// None: listed, but never carried.
    pub part: Option<Part>,
}

#[derive(Debug)]
pub struct Scopes {
    programs: BTreeSet<String>,
    shells: BTreeSet<String>,
    messages: BTreeSet<String>,
    pub versions: BTreeMap<String, i64>,
    owners: BTreeMap<String, Node>,
    paths: BTreeMap<String, Vec<(String, Class)>>,
    pub files: Vec<FileRule>,
    /// The settings files an owner prints, as `<root>/<path>`.
    pub owned: Vec<String>,
    nothing: Node,
}

fn strings(value: &Value) -> Result<Vec<&str>> {
    let array = value.as_array().context("settings-scopes: a list is expected")?;
    array.iter().map(|v| v.as_str().context("settings-scopes: a name is expected")).collect()
}

fn class(name: &str) -> Result<Class> {
    if name == "never" {
        return Ok(Class::Never);
    }
    if name == "derived" {
        return Ok(Class::Derived);
    }
    let (part, class): (&str, fn(Part) -> Class) = match name.split_once('/') {
        Some((part, "action")) => (part, Class::Action),
        Some((part, "message")) => (part, Class::Message),
        _ => (name, Class::Part),
    };
    Part::from_name(part).map(class).with_context(|| format!("settings-scopes: {name} is not a part"))
}

/// The node of a listed path, made when it is not there yet.
fn node_at<'n>(root: &'n mut Node, pattern: &str) -> &'n mut Node {
    let mut node = root;
    for segment in pattern.split('.') {
        let (name, items) = match segment.strip_suffix("[]") {
            Some(name) => (name, true),
            None => (segment, false),
        };
        node = if name.starts_with('<') {
            node.any.get_or_insert_with(Box::default)
        } else {
            node.keys.entry(name.to_owned()).or_default()
        };
        if items {
            node = node.items.get_or_insert_with(Box::default);
        }
    }
    node
}

fn insert(root: &mut Node, pattern: &str, value: Class) {
    let node = node_at(root, pattern);
    node.class = Some(value);
    pattern.clone_into(&mut node.pattern);
}

/// Whether every list below `node` says what tells its entries apart.
fn identified(node: &Node) -> bool {
    node.items.as_ref().is_none_or(|items| !items.identity.is_empty())
        && node.keys.values().chain(node.any.as_deref()).chain(node.items.as_deref()).all(identified)
}

impl Scopes {
    pub fn load() -> Result<Scopes> {
        Scopes::parse(DATA)
    }

    fn parse(text: &str) -> Result<Scopes> {
        let data: Table = toml::from_str(text).context("settings-scopes")?;
        let section = |name: &str| data.get(name).and_then(Value::as_table);
        let action = |name: &str| -> Result<BTreeSet<String>> {
            let list = section("action").and_then(|t| t.get(name)).context("settings-scopes: [action]")?;
            Ok(strings(list)?.into_iter().map(str::to_owned).collect())
        };
        let versions = section("version")
            .context("settings-scopes: [version]")?
            .iter()
            .filter_map(|(name, v)| v.as_integer().map(|v| (name.clone(), v)))
            .collect();
        let mut scopes = Scopes {
            programs: action("program")?,
            shells: action("shell")?,
            messages: action("message")?,
            versions,
            owners: BTreeMap::new(),
            paths: BTreeMap::new(),
            files: Vec::new(),
            owned: Vec::new(),
            nothing: Node::default(),
        };
        for owner in ["compositor", "shell"] {
            scopes.owner(owner.to_owned(), section(owner).with_context(|| format!("settings-scopes: [{owner}]"))?)?;
        }
        for (name, table) in section("app").context("settings-scopes: [app]")? {
            let table = table.as_table().context("settings-scopes: [app.*]")?;
            scopes.owner(format!("app.{name}"), table)?;
        }
        for (owner, lists) in section("identity").context("settings-scopes: [identity]")? {
            let root = scopes.owners.get_mut(owner).context("settings-scopes: [identity.*]")?;
            for (list, fields) in lists.as_table().context("settings-scopes: [identity.*]")? {
                node_at(root, list).identity = strings(fields)?.into_iter().map(str::to_owned).collect();
            }
        }
        for (owner, root) in &scopes.owners {
            anyhow::ensure!(identified(root), "settings-scopes: [identity.{owner}] misses a list");
        }
        for (part, list) in section("file").context("settings-scopes: [file]")? {
            if part == "owner" {
                scopes.owned = strings(list)?.into_iter().map(str::to_owned).collect();
            }
            let part = Part::from_name(part);
            for entry in strings(list)? {
                let Some((root, path)) = entry.split_once('/') else { continue };
                let Some(root) = Root::from_name(root) else { continue };
                let folder = path.ends_with('/');
                let path = path.trim_end_matches('/').to_owned();
                scopes.files.push(FileRule { root, path, folder, part });
            }
        }
        scopes.files.sort_by(|a, b| (a.root.name(), &a.path).cmp(&(b.root.name(), &b.path)));
        Ok(scopes)
    }

    fn owner(&mut self, owner: String, table: &Table) -> Result<()> {
        let mut root = Node::default();
        let mut paths = Vec::new();
        for (name, list) in table {
            let value = class(name)?;
            for pattern in strings(list)? {
                insert(&mut root, pattern, value);
                paths.push((pattern.to_owned(), value));
            }
        }
        self.owners.insert(owner.clone(), root);
        self.paths.insert(owner, paths);
        Ok(())
    }

    pub fn root(&self, owner: &str) -> Nodes<'_> {
        Nodes(vec![self.owners.get(owner).unwrap_or(&self.nothing)])
    }

    pub fn owners(&self) -> impl Iterator<Item = &str> {
        self.owners.keys().map(String::as_str)
    }

    pub fn apps(&self) -> impl Iterator<Item = &str> {
        self.owners().filter_map(|owner| owner.strip_prefix("app."))
    }

    pub fn paths(&self, owner: &str) -> &[(String, Class)] {
        self.paths.get(owner).map_or(&[], Vec::as_slice)
    }

    fn file_rule(&self, entry: &str) -> Option<&FileRule> {
        let (root, path) = entry.strip_prefix("files/")?.split_once('/')?;
        self.files.iter().filter(|rule| rule.root.name() == root).find(|rule| {
            if rule.folder {
                path.strip_prefix(&rule.path).is_some_and(|rest| rest.starts_with('/'))
            } else {
                path == rule.path
            }
        })
    }

    /// The part of a file entry such as `files/config/theme-overrides.toml`.
    pub fn file_part(&self, entry: &str) -> Option<Part> {
        if entry.starts_with(own::PREFIX) {
            return Some(Part::Files);
        }
        self.file_rule(entry).and_then(|rule| rule.part)
    }

    /// Whether a file entry only adds and replaces: what else is here stays. So for your own files and for what a
    /// folder rule claims.
    pub fn in_folder(&self, entry: &str) -> bool {
        entry.starts_with(own::PREFIX) || self.file_rule(entry).is_some_and(|rule| rule.folder)
    }

    /// One listed message to our own shell with plain words after it: it starts no other program and changes no setting.
    fn listed_message(&self, text: &str) -> bool {
        let plain = |word: &str| word.bytes().all(|b| b.is_ascii_alphanumeric() || b"_.:+%-".contains(&b));
        let mut words = text.split(' ').filter(|word| !word.is_empty());
        words.next().is_some_and(|message| self.messages.contains(message)) && words.all(plain)
    }

    /// The `shell` action, or `spawn` of our own shell, with a listed message.
    fn tells_own_shell(&self, text: &str) -> bool {
        let argument = |action: &str| text.strip_prefix(action).and_then(|rest| rest.strip_prefix([':', ' ']));
        if let Some(message) = argument("shell") {
            return self.listed_message(message);
        }
        let Some((shell, rest)) = argument("spawn").and_then(|rest| rest.trim_start_matches(' ').split_once(' '))
        else {
            return false;
        };
        let message = rest.trim_start_matches(' ').strip_prefix("msg ");
        self.shells.contains(shell) && message.is_some_and(|message| self.listed_message(message))
    }

    /// Whether a value for our own shell holds more than listed messages; `none` clears a gesture.
    fn unlisted_message(&self, value: &Value) -> bool {
        match value {
            Value::String(text) => text.trim() != "none" && !self.listed_message(text),
            Value::Array(array) => array.iter().any(|v| self.unlisted_message(v)),
            Value::Table(table) => table.values().any(|v| self.unlisted_message(v)),
            _ => false,
        }
    }

    pub fn starts_program(&self, value: &Value) -> bool {
        match value {
            Value::String(text) => {
                !self.tells_own_shell(text)
                    && text
                        .split(|c: char| !(c.is_alphanumeric() || c == '-' || c == '_'))
                        .any(|word| self.programs.contains(word))
            }
            Value::Array(array) => array.iter().any(|v| self.starts_program(v)),
            Value::Table(table) => table.values().any(|v| self.starts_program(v)),
            _ => false,
        }
    }

    pub fn part_of(&self, class: Class, value: &Value) -> Option<Part> {
        match class {
            Class::Part(part) => Some(part),
            Class::Action(part) => Some(if self.starts_program(value) { Part::Command } else { part }),
            Class::Message(part) => Some(if self.unlisted_message(value) { Part::Command } else { part }),
            Class::Never | Class::Derived => None,
        }
    }

    /// Whether the owner writes the setting at `path` after another one.
    pub fn derived(&self, owner: &str, path: &[String]) -> bool {
        let nodes = path.iter().fold(self.root(owner), |nodes, key| nodes.key(key));
        matches!(nodes.listed(), Some((Class::Derived, _)))
    }

    /// Every listed value of an owner's tree with its part; `never`, `derived` and unknown keys are not among them.
    pub fn leaves<'t>(&self, owner: &str, tree: &'t Table) -> BTreeMap<Vec<Seg>, (Part, &'t Value)> {
        let mut out = BTreeMap::new();
        let mut path = Vec::new();
        self.table_leaves(tree, &self.root(owner), &mut path, &mut out);
        out
    }

    fn table_leaves<'t>(
        &self,
        table: &'t Table,
        nodes: &Nodes<'_>,
        path: &mut Vec<Seg>,
        out: &mut BTreeMap<Vec<Seg>, (Part, &'t Value)>,
    ) {
        for (key, value) in table {
            path.push(Seg::Key(key.clone()));
            let nodes = nodes.key(key);
            match value {
                Value::Table(inner) if nodes.has_keys() => self.table_leaves(inner, &nodes, path, out),
                Value::Array(array) if nodes.has_items() && all_tables(array) => {
                    let items = nodes.items();
                    for (index, inner) in array.iter().filter_map(Value::as_table).enumerate() {
                        path.push(Seg::Index(index));
                        self.table_leaves(inner, &items, path, out);
                        path.pop();
                    }
                }
                _ => {
                    if let Some(part) = nodes.listed().and_then(|(class, _)| self.part_of(class, value)) {
                        out.insert(path.clone(), (part, value));
                    }
                }
            }
            path.pop();
        }
    }
}

pub fn all_tables(array: &[Value]) -> bool {
    array.iter().all(Value::is_table)
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord)]
pub enum Seg {
    Key(String),
    Index(usize),
}

pub fn show_path(path: &[Seg]) -> String {
    let mut out = String::new();
    for segment in path {
        match segment {
            Seg::Index(index) => {
                out.push('[');
                out.push_str(&index.to_string());
                out.push(']');
            }
            Seg::Key(key) => {
                if !out.is_empty() {
                    out.push('.');
                }
                if key.is_empty() || key.contains(|c: char| ".[\" ".contains(c) || c.is_control()) {
                    out.push_str(&serde_json::Value::from(key.as_str()).to_string());
                } else {
                    out.push_str(key);
                }
            }
        }
    }
    out
}
