//! Turns what the owners printed into what may leave this computer.

use crate::apps::Apps;
use crate::file::{
    Blob, Data, Head, MAX_CARRIED, MAX_CARRIED_FILE, MAX_ENTRIES, Setup, Trees, has_merge_marks, is_structured,
};
use crate::gather::{Pictures, sha256};
use crate::scopes::{Class, Nodes, Scopes, Seg, all_tables, show_path};
use crate::{LeftOut, Part, Reason, own, picture};
use std::borrow::Cow;
use std::cmp::Ordering;
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;
use toml::value::Datetime;
use toml::{Table, Value};

const PREFIXES: &[(&str, usize, &str)] = &[
    ("ghp_", 16, ""),
    ("gho_", 16, ""),
    ("ghs_", 16, ""),
    ("ghu_", 16, ""),
    ("github_pat_", 20, "_"),
    ("glpat-", 16, "_-"),
    ("sk-", 20, "_-"),
    ("xoxa-", 10, "-"),
    ("xoxb-", 10, "-"),
    ("xoxp-", 10, "-"),
    ("xoxs-", 10, "-"),
    ("AKIA", 16, ""),
    ("ASIA", 16, ""),
    ("AIza", 30, "_-"),
    ("ya29.", 20, "_-"),
    ("AGE-SECRET-KEY-", 20, ""),
];
const KEYWORDS: &[&str] =
    &["password", "passwd", "token", "secret", "api_key", "apikey", "access_key", "api-key", "access-key"];
const SECRET_VALUE: usize = 6;
const RANDOM_RUN: usize = 40;

/// Whether the text holds a password, key or token.
pub fn secret(text: &str) -> bool {
    private_key(text) || prefixed(text) || jwt(text) || url_password(text) || assigned(text) || random_run(text)
}

fn private_key(text: &str) -> bool {
    text.match_indices("-----BEGIN ").any(|(at, _)| {
        let line = text[at..].lines().next().unwrap_or_default();
        line.contains("PRIVATE KEY")
    })
}

fn run_length(bytes: &[u8], extra: &str) -> usize {
    bytes.iter().take_while(|b| b.is_ascii_alphanumeric() || extra.as_bytes().contains(b)).count()
}

fn starts_word(text: &str, at: usize) -> bool {
    at == 0 || !text.as_bytes()[at - 1].is_ascii_alphanumeric()
}

fn prefixed(text: &str) -> bool {
    PREFIXES.iter().any(|&(prefix, least, extra)| {
        text.match_indices(prefix)
            .any(|(at, _)| starts_word(text, at) && run_length(&text.as_bytes()[at + prefix.len()..], extra) >= least)
    })
}

fn jwt(text: &str) -> bool {
    text.match_indices("eyJ").any(|(at, _)| {
        if !starts_word(text, at) {
            return false;
        }
        let mut rest = &text.as_bytes()[at..];
        for (index, least) in [10, 4, 4].into_iter().enumerate() {
            if index > 0 {
                let Some(after) = rest.strip_prefix(b".") else { return false };
                rest = after;
            }
            let length = run_length(rest, "_-");
            if length < least {
                return false;
            }
            rest = &rest[length..];
        }
        true
    })
}

fn url_password(text: &str) -> bool {
    text.match_indices("://").any(|(at, mark)| {
        let rest = &text[at + mark.len()..];
        let end = rest.find(|c: char| c.is_whitespace() || "/?#\"'<>".contains(c)).unwrap_or(rest.len());
        rest[..end]
            .rsplit_once('@')
            .and_then(|(user, _)| user.split_once(':'))
            .is_some_and(|(_, password)| !password.is_empty())
    })
}

fn quote(c: char) -> bool {
    c == '"' || c == '\''
}

fn long_enough(value: &str) -> bool {
    let value = value.strip_prefix(quote).unwrap_or(value);
    value.chars().take_while(|&c| !c.is_whitespace() && !quote(c)).count() >= SECRET_VALUE
}

fn assigned(text: &str) -> bool {
    let lower = text.to_ascii_lowercase();
    KEYWORDS.iter().any(|keyword| {
        lower.match_indices(keyword).any(|(at, _)| {
            let after = &text[at + keyword.len()..];
            let closed = after.strip_prefix(quote).unwrap_or(after).trim_start_matches([' ', '\t']);
            if let Some(value) = closed.strip_prefix(['=', ':']) {
                return long_enough(value.trim_start_matches([' ', '\t']));
            }
            let word = lower[..at].rsplit(|c: char| c.is_whitespace() || quote(c)).next().unwrap_or_default();
            let value = after.trim_start_matches([' ', '\t']);
            word.starts_with("--") && value.len() < after.len() && !value.starts_with('-') && long_enough(value)
        })
    })
}

fn in_run(b: u8) -> bool {
    b.is_ascii_alphanumeric() || b"+/_=-".contains(&b)
}

fn random_run(text: &str) -> bool {
    let bytes = text.as_bytes();
    let mut start = 0;
    while start < bytes.len() {
        let mut end = start;
        while end < bytes.len() && in_run(bytes[end]) {
            end += 1;
        }
        let mut from = start;
        for at in start..end {
            let name_value = bytes[at] == b'=' && at + 1 < end && bytes[at + 1] != b'=';
            if name_value {
                if random_piece(text, from, at) {
                    return true;
                }
                from = at + 1;
            }
        }
        if random_piece(text, from, end) {
            return true;
        }
        start = end + 1;
    }
    false
}

fn random_piece(text: &str, from: usize, to: usize) -> bool {
    // An empty run can stand inside a longer character; a run this long starts and ends on ASCII.
    if to - from < RANDOM_RUN {
        return false;
    }
    let piece = &text[from..to];
    let mixed = |part: &str| {
        part.len() >= RANDOM_RUN
            && part.bytes().any(|b| b.is_ascii_lowercase())
            && part.bytes().any(|b| b.is_ascii_uppercase())
            && part.bytes().any(|b| b.is_ascii_digit())
    };
    if !mixed(piece) {
        return false;
    }
    if !piece.contains('/') {
        return true;
    }
    let word = text[..from].rsplit(|c: char| c.is_whitespace() || quote(c)).next().unwrap_or_default();
    if word.contains("://") || piece.starts_with("//") {
        return piece.split('/').any(mixed);
    }
    let extension = text[to..].strip_prefix('.').map(|rest| run_length(rest.as_bytes(), ""));
    !(piece.starts_with('/') || word.starts_with('$') || extension.is_some_and(|length| (1..=5).contains(&length)))
}

fn in_payload(text: &str) -> usize {
    text.bytes().take_while(|b| b.is_ascii_alphanumeric() || b"+/=".contains(b)).count()
}

/// Whether the whole of a quoted `data:` value is base64, wrapped over lines as editors write it.
fn wrapped_payload(text: &str) -> bool {
    let mut rest = text;
    while !rest.is_empty() {
        let skip = match ["&#10;", "&#13;", "&#9;", "&#xa;", "&#xA;", "&#xd;", "&#xD;"]
            .iter()
            .find(|entity| rest.starts_with(**entity))
        {
            Some(entity) => entity.len(),
            None => in_payload(rest) + rest.bytes().take_while(u8::is_ascii_whitespace).count(),
        };
        if skip == 0 {
            return false;
        }
        rest = &rest[skip..];
    }
    true
}

/// The bytes a base64 payload stands for. Line breaks, written out or as entities, do not count.
fn decode(payload: &str) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(payload.len() / 4 * 3);
    let (mut bits, mut held, mut padded) = (0_u32, 0_u32, false);
    let mut bytes = payload.bytes();
    while let Some(byte) = bytes.next() {
        let value = match byte {
            b'A'..=b'Z' => byte - b'A',
            b'a'..=b'z' => byte - b'a' + 26,
            b'0'..=b'9' => byte - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            b'=' => {
                padded = true;
                continue;
            }
            b'&' => {
                bytes.find(|&b| b == b';')?;
                continue;
            }
            _ if byte.is_ascii_whitespace() => continue,
            _ => return None,
        };
        if padded {
            return None;
        }
        bits = bits << 6 | u32::from(value);
        held += 6;
        if held >= 8 {
            held -= 8;
            out.push((bits >> held).to_le_bytes()[0]);
        }
    }
    Some(out)
}

/// Markup without the embedded pictures that carry no details, whose bytes would read as random keys. A picture
/// with details refuses the whole; every other payload stays, for the secret check to read.
fn without_embedded(text: &str) -> Result<Cow<'_, str>, Reason> {
    let mut out = String::new();
    let mut kept = 0;
    for (at, _) in text.match_indices("data:") {
        if at < kept {
            continue;
        }
        let after = &text[at + "data:".len()..];
        let kind = after.bytes().take_while(|b| b.is_ascii_alphanumeric() || b"/+.-=;".contains(b)).count();
        if !after[..kind].ends_with(";base64") || !after[kind..].starts_with(',') {
            continue;
        }
        let start = at + "data:".len() + kind + 1;
        let rest = &text[start..];
        let quoted = text[..at].chars().next_back().filter(|&c| quote(c)).and_then(|c| rest.find(c));
        let length = quoted.filter(|&end| wrapped_payload(&rest[..end])).unwrap_or_else(|| in_payload(rest));
        let Some(bytes) = decode(&rest[..length]).filter(|bytes| picture::is_picture(bytes)) else { continue };
        if *picture::clean("", &bytes)? != *bytes {
            return Err(Reason::Details);
        }
        out.push_str(&text[kept..start]);
        kept = start + length;
    }
    if kept == 0 {
        return Ok(Cow::Borrowed(text));
    }
    out.push_str(&text[kept..]);
    Ok(Cow::Owned(out))
}

/// The home folder as settings may spell it.
#[derive(Debug, Clone)]
pub struct Home {
    forms: Vec<String>,
}

/// The path of a `file://` address, with its `%xx` turned back into bytes.
fn percent_decoded(address: &str) -> Cow<'_, str> {
    if !address.contains('%') {
        return Cow::Borrowed(address);
    }
    let mut out = Vec::with_capacity(address.len());
    let mut rest = address.as_bytes();
    while let Some((&first, after)) = rest.split_first() {
        let hex = after.get(..2).and_then(|hex| std::str::from_utf8(hex).ok());
        if let Some(byte) = hex.filter(|_| first == b'%').and_then(|hex| u8::from_str_radix(hex, 16).ok()) {
            out.push(byte);
            rest = &after[2..];
        } else {
            out.push(first);
            rest = after;
        }
    }
    Cow::Owned(String::from_utf8_lossy(&out).into_owned())
}

fn name_goes_on(rest: &str, extra: &str) -> bool {
    rest.chars().next().is_some_and(|c| c.is_alphanumeric() || c == '_' || c == '-' || extra.contains(c))
}

impl Home {
    pub fn new(home: &Path) -> Home {
        let real = home.canonicalize().ok();
        let mut forms: Vec<String> = [Some(home), real.as_deref()]
            .into_iter()
            .flatten()
            .filter_map(|path| path.to_str())
            .map(|path| path.trim_end_matches('/').to_owned())
            .filter(|path| !path.is_empty())
            .collect();
        forms.sort_by_key(|form| std::cmp::Reverse(form.len()));
        forms.dedup();
        Home { forms }
    }

    /// The part below home of a string that starts with `~/` or the home path.
    pub fn below<'a>(&self, text: &'a str) -> Option<&'a str> {
        text.strip_prefix("~/")
            .or_else(|| self.forms.iter().find_map(|form| text.strip_prefix(form.as_str())?.strip_prefix('/')))
    }

    pub fn found_in(&self, text: &str) -> bool {
        self.forms
            .iter()
            .any(|form| text.match_indices(form.as_str()).any(|(at, _)| !name_goes_on(&text[at + form.len()..], "")))
    }

    /// Whether `text` is a path below another user's home, or a `file://` address of one, with nothing there on this
    /// computer. Looks on disk.
    fn elsewhere(&self, text: &str) -> bool {
        let address = text.strip_prefix("file://");
        let path = address.map_or(Cow::Borrowed(text), percent_decoded);
        let of_a_user = |homes: &str| {
            let below = path.strip_prefix(homes).and_then(|rest| rest.split_once('/'));
            below.is_some_and(|(user, rest)| !user.is_empty() && !rest.is_empty())
        };
        let below_a_home = of_a_user("/home/")
            || of_a_user("/var/home/")
            || path.strip_prefix("/root/").is_some_and(|rest| !rest.is_empty());
        below_a_home && self.below(&path).is_none() && !Path::new(path.as_ref()).exists()
    }

    fn rewrite(&self, text: &str, command: bool) -> Result<String, Reason> {
        let leading = self.forms.iter().find_map(|form| {
            let rest = text.strip_prefix(form.as_str())?;
            (rest.is_empty() || rest.starts_with('/')).then_some(rest)
        });
        let mut out = leading.unwrap_or(text).to_owned();
        if command {
            for form in &self.forms {
                let mut done = String::new();
                let mut rest = out.as_str();
                while let Some(at) = rest.find(form.as_str()) {
                    let after = &rest[at + form.len()..];
                    done.push_str(&rest[..at]);
                    done.push_str(if name_goes_on(after, ".") { form.as_str() } else { "$HOME" });
                    rest = after;
                }
                done.push_str(rest);
                out = done;
            }
        }
        if self.found_in(&out) {
            return Err(Reason::Home);
        }
        if leading.is_some() {
            out.insert(0, '~');
        }
        Ok(out)
    }
}

pub fn is_connector(text: &str) -> bool {
    const KINDS: &[&str] =
        &["eDP", "LVDS", "DSI", "DP", "HDMI-A", "HDMI-B", "HDMI", "DVI-A", "DVI-D", "DVI-I", "VGA", "Virtual"];
    KINDS.iter().any(|kind| {
        text.strip_prefix(kind)
            .and_then(|rest| rest.strip_prefix('-'))
            .is_some_and(|rest| rest.split('-').all(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit())))
    })
}

pub fn built_in(connector: &str) -> bool {
    ["eDP-", "LVDS-", "DSI-"].iter().any(|kind| connector.starts_with(kind))
}

pub fn natural(a: &str, b: &str) -> Ordering {
    fn chunk(text: &str) -> (&str, &str) {
        let digit = text.bytes().next().is_some_and(|b| b.is_ascii_digit());
        let end = text.bytes().position(|b| b.is_ascii_digit() != digit).unwrap_or(text.len());
        text.split_at(end)
    }
    let (mut a, mut b) = (a, b);
    while !a.is_empty() && !b.is_empty() {
        let ((x, rest_a), (y, rest_b)) = (chunk(a), chunk(b));
        let numbers = x.starts_with(|c: char| c.is_ascii_digit()) && y.starts_with(|c: char| c.is_ascii_digit());
        let order = if numbers {
            let (x, y) = (x.trim_start_matches('0'), y.trim_start_matches('0'));
            x.len().cmp(&y.len()).then_with(|| x.cmp(y))
        } else {
            x.cmp(y)
        };
        if order != Ordering::Equal {
            return order;
        }
        (a, b) = (rest_a, rest_b);
    }
    a.len().cmp(&b.len())
}

/// Connector names of this computer and the role each one gets in a setup.
#[derive(Debug, Default)]
pub struct Screens {
    roles: BTreeMap<String, String>,
}

impl Screens {
    fn find(value: &Value, names: &mut BTreeSet<String>) {
        match value {
            Value::String(text) => Screens::note(text, names),
            Value::Array(array) => array.iter().for_each(|v| Screens::find(v, names)),
            Value::Table(table) => Screens::find_table(table, names),
            _ => {}
        }
    }

    fn find_table(table: &Table, names: &mut BTreeSet<String>) {
        for (key, value) in table {
            Screens::note(key, names);
            Screens::find(value, names);
        }
    }

    fn note(text: &str, names: &mut BTreeSet<String>) {
        let name = text.rsplit_once('@').map_or(text, |(_, name)| name);
        if is_connector(name) {
            names.insert(name.to_owned());
        }
    }

    pub fn collect(trees: &[&Trees]) -> Screens {
        let mut names = BTreeSet::new();
        for table in trees.iter().flat_map(|trees| trees.values()) {
            Screens::find_table(table, &mut names);
        }
        let first = |name: &str| {
            trees.iter().any(|trees| {
                trees
                    .get("compositor")
                    .and_then(|t| t.get("output"))
                    .and_then(|t| t.get(name))
                    .and_then(|t| t.get("focus_at_startup"))
                    .and_then(Value::as_bool)
                    == Some(true)
            })
        };
        let mut names: Vec<String> = names.into_iter().collect();
        names.sort_by(|a, b| first(b).cmp(&first(a)).then_with(|| natural(a, b)));
        let has_built_in = names.iter().any(|name| built_in(name));
        let (mut inner, mut other) = (0, 0);
        let mut roles = BTreeMap::new();
        for name in names {
            let role = if built_in(&name) {
                inner += 1;
                if inner == 1 { "screen:built-in".to_owned() } else { format!("screen:built-in-{inner}") }
            } else if !has_built_in && !roles.values().any(|role| role == "screen:main") {
                "screen:main".to_owned()
            } else {
                other += 1;
                format!("screen:other-{other}")
            };
            roles.insert(name, role);
        }
        Screens { roles }
    }

    pub fn rename(&self, text: &str) -> String {
        if let Some(role) = self.roles.get(text) {
            return role.clone();
        }
        if let Some((before, name)) = text.rsplit_once('@')
            && let Some(role) = self.roles.get(name)
        {
            return format!("{before}@{role}");
        }
        text.to_owned()
    }

    pub fn by_role(&self) -> BTreeMap<String, String> {
        self.roles.iter().map(|(name, role)| (role.clone(), name.clone())).collect()
    }
}

/// A whole file as it was read from disk, under its entry name.
#[derive(Debug, Clone)]
pub struct RawFile {
    pub name: String,
    pub bytes: Vec<u8>,
}

#[derive(Debug, Default)]
pub struct Inputs {
    /// What the user chose, per owner.
    pub merged: Trees,
    /// Every effective value, per owner.
    pub full: Trees,
    pub andromeda: String,
    pub files: Vec<RawFile>,
    pub left_out: Vec<LeftOut>,
    /// The entries of your own files, as paths below home.
    pub own: Vec<String>,
    /// The names in `files` the owner may run.
    pub exec: BTreeSet<String>,
    /// The `[apps]` and `[system]` tables, which hold no settings and are taken as they are.
    pub apps: Apps,
    pub system: Table,
}

#[derive(Debug, Clone)]
pub struct Options {
    pub parts: BTreeSet<Part>,
    pub name: String,
    pub created: Option<Datetime>,
}

/// What both walks share: the packed entries and their size budget.
struct Packed {
    files: BTreeMap<String, Blob>,
    pictures: BTreeMap<String, String>,
    bytes: u64,
}

impl Packed {
    fn add(&mut self, name: String, blob: Blob) -> Result<(), Reason> {
        if blob.size > MAX_CARRIED_FILE || self.bytes + blob.size > MAX_CARRIED {
            return Err(Reason::TooLarge);
        }
        if self.files.len() + 2 >= MAX_ENTRIES {
            return Err(Reason::TooMany);
        }
        self.bytes += blob.size;
        self.files.insert(name, blob);
        Ok(())
    }
}

enum Outcome {
    Keep(Value),
    Gone,
    CommandGone,
}

struct Walk<'a> {
    scopes: &'a Scopes,
    home: Home,
    screens: &'a Screens,
    pictures: &'a mut Pictures,
    packed: &'a mut Packed,
    parts: &'a BTreeSet<Part>,
    exec: &'a BTreeSet<String>,
    owner: String,
    /// The walk over the user's own choices also reports what stays behind on purpose.
    choices: bool,
    /// The setup was made on another computer: a path into another home must exist here.
    stranger: bool,
    left: Vec<LeftOut>,
}

fn text_file(bytes: &[u8]) -> Option<&str> {
    std::str::from_utf8(bytes).ok().filter(|text| !text.contains('\0'))
}

/// What no carried text may hold, wherever it stands. `separator`: see `has_merge_marks`.
fn check(text: &str, separator: bool) -> Result<(), Reason> {
    if secret(text) {
        Err(Reason::Secret)
    } else if has_merge_marks(text, separator) {
        Err(Reason::MergeMarks)
    } else {
        Ok(())
    }
}

/// A value or key ends up in a TOML document, where `=======` alone would read as a merge mark.
fn check_value(key: &str, value: &str) -> Result<(), Reason> {
    check(value, true)?;
    if secret(&format!("{key}={value}")) { Err(Reason::Secret) } else { Ok(()) }
}

impl Walk<'_> {
    fn leave(&mut self, path: String, reason: Reason) {
        self.left.push(LeftOut { owner: self.owner.clone(), path, reason });
    }

    fn check_key(&self, key: &str) -> Result<(), Reason> {
        check(key, true)?;
        if self.home.found_in(key) { Err(Reason::Home) } else { Ok(()) }
    }

    fn check_whole(&self, text: &str, separator: bool) -> Result<(), Reason> {
        check(text, separator)?;
        if self.home.found_in(text) { Err(Reason::Home) } else { Ok(()) }
    }

    fn check_svg(&self, text: &str) -> Result<(), Reason> {
        check(&without_embedded(text)?, false)?;
        if self.home.found_in(text) { Err(Reason::Home) } else { Ok(()) }
    }

    fn table(&mut self, table: &Table, nodes: &Nodes<'_>, path: &mut Vec<Seg>) -> Option<Table> {
        let mut out = Table::new();
        let mut broken = false;
        for (key, value) in table {
            if let Err(reason) = self.check_key(key) {
                let mut shown = show_path(path);
                if !shown.is_empty() {
                    shown.push('.');
                }
                shown.push_str("<key>");
                self.leave(shown, reason);
                continue;
            }
            let nodes = nodes.key(key);
            let action = matches!(nodes.listed(), Some((Class::Action(_), _)));
            // A shortcut is broken without what it does on press or on release.
            let does = matches!(key.as_str(), "action" | "release_action");
            path.push(Seg::Key(key.clone()));
            match self.value(key, value, &nodes, path) {
                Outcome::Keep(value) => {
                    out.insert(self.screens.rename(key), value);
                }
                Outcome::CommandGone => broken |= does,
                Outcome::Gone => broken |= does && action,
            }
            path.pop();
        }
        // `action = "command"` runs the entry's `command`: without it the entry does nothing.
        broken |= table.get("action").and_then(Value::as_str) == Some("command")
            && table.get("command").is_some_and(|command| command.as_str() != Some(""))
            && !out.contains_key("command");
        let emptied = out.is_empty() && !(table.is_empty() && nodes.reaches(self.parts));
        (!broken && !emptied).then_some(out)
    }

    fn value(&mut self, key: &str, value: &Value, nodes: &Nodes<'_>, path: &mut Vec<Seg>) -> Outcome {
        match value {
            Value::Table(table) if nodes.has_keys() => {
                self.table(table, nodes, path).map_or(Outcome::Gone, |t| Outcome::Keep(Value::Table(t)))
            }
            Value::Array(array) if nodes.has_items() && all_tables(array) => {
                let items = nodes.items();
                let mut out = Vec::new();
                for (index, table) in array.iter().filter_map(Value::as_table).enumerate() {
                    path.push(Seg::Index(index));
                    out.extend(self.table(table, &items, path).map(Value::Table));
                    path.pop();
                }
                if out.is_empty() && !(array.is_empty() && items.reaches(self.parts)) {
                    Outcome::Gone
                } else {
                    Outcome::Keep(Value::Array(out))
                }
            }
            _ => {
                if let Some((class, pattern)) = nodes.listed() {
                    self.take(key, value, class, pattern, path)
                } else {
                    self.leave(show_path(path), Reason::Unknown);
                    Outcome::Gone
                }
            }
        }
    }

    fn take(&mut self, key: &str, value: &Value, class: Class, pattern: &str, path: &mut Vec<Seg>) -> Outcome {
        let Some(part) = self.scopes.part_of(class, value) else {
            // An export never holds a derived setting: only one written into the file by hand is named.
            if self.choices && (class != Class::Derived || self.stranger) {
                let reason = if class == Class::Derived { Reason::Derived } else { Reason::Private };
                self.leave(pattern.to_owned(), reason);
            }
            return Outcome::Gone;
        };
        let command = part == Part::Command;
        let gone = || if command { Outcome::CommandGone } else { Outcome::Gone };
        if !self.parts.contains(&part) {
            if command && self.choices {
                self.leave(show_path(path), Reason::Command);
            }
            return gone();
        }
        match self.clean(key, value, command, path) {
            Ok(Some(value)) => Outcome::Keep(value),
            Ok(None) => gone(),
            Err(reason) => {
                self.leave(show_path(path), reason);
                gone()
            }
        }
    }

    /// A listed value taken whole. `None` is a table that lost every key.
    /// A command keeps every element or none: without one it would be another command.
    fn clean(&mut self, key: &str, value: &Value, command: bool, path: &mut Vec<Seg>) -> Result<Option<Value>, Reason> {
        Ok(Some(match value {
            Value::String(text) => Value::String(self.string(key, text, command)?),
            Value::Array(array) => {
                let mut out = Vec::new();
                for (index, value) in array.iter().enumerate() {
                    path.push(Seg::Index(index));
                    let result = self.clean(key, value, command, path);
                    match result {
                        Ok(value) => out.extend(value),
                        Err(reason) if !command => self.leave(show_path(path), reason),
                        Err(reason) => {
                            path.pop();
                            return Err(reason);
                        }
                    }
                    path.pop();
                }
                Value::Array(out)
            }
            Value::Table(table) => {
                let mut out = Table::new();
                for (key, value) in table {
                    if let Err(reason) = self.check_key(key) {
                        if command {
                            return Err(reason);
                        }
                        self.leave(format!("{}.<key>", show_path(path)), reason);
                        continue;
                    }
                    path.push(Seg::Key(key.clone()));
                    let result = self.clean(key, value, command, path);
                    match result {
                        Ok(value) => {
                            if let Some(value) = value {
                                out.insert(self.screens.rename(key), value);
                            }
                        }
                        Err(reason) if !command => self.leave(show_path(path), reason),
                        Err(reason) => {
                            path.pop();
                            return Err(reason);
                        }
                    }
                    path.pop();
                }
                if out.is_empty() && !table.is_empty() {
                    return Ok(None);
                }
                Value::Table(out)
            }
            other => other.clone(),
        }))
    }

    fn string(&mut self, key: &str, text: &str, command: bool) -> Result<String, Reason> {
        check_value(key, text)?;
        if let Some(name) = self.picture(text)? {
            return Ok(format!("setup:{name}"));
        }
        if !command {
            self.check_home(text)?;
        }
        Ok(self.screens.rename(&self.home.rewrite(text, command)?))
    }

    fn check_home(&self, text: &str) -> Result<(), Reason> {
        if self.stranger && self.home.elsewhere(text) { Err(Reason::Home) } else { Ok(()) }
    }

    fn picture(&mut self, text: &str) -> Result<Option<String>, Reason> {
        let Some(picture) = self.pictures.get(text) else { return Ok(None) };
        let picture = picture?;
        if let Some(name) = self.packed.pictures.get(&picture.sha256) {
            return Ok(Some(name.clone()));
        }
        if let Data::Bytes(bytes) = &picture.data
            && let Some(content) = text_file(bytes)
        {
            self.check_svg(content)?;
        }
        let name = format!("images/{}.{}", &picture.sha256[..16], picture.extension);
        let blob = Blob { sha256: picture.sha256.clone(), size: picture.size, data: picture.data.clone(), exec: false };
        self.packed.add(name.clone(), blob)?;
        self.packed.pictures.insert(picture.sha256.clone(), name.clone());
        Ok(Some(name))
    }

    fn file(&mut self, file: &RawFile) {
        let bytes = if file.name.starts_with(own::PREFIX) { self.own_bytes(file) } else { self.file_bytes(file) };
        match bytes {
            Ok(bytes) => {
                let exec = self.exec.contains(&file.name);
                let blob = Blob { sha256: sha256(&bytes), size: bytes.len() as u64, data: Data::Bytes(bytes), exec };
                if let Err(reason) = self.packed.add(file.name.clone(), blob) {
                    self.leave(file.name.clone(), reason);
                }
            }
            Err(reason) => self.leave(file.name.clone(), reason),
        }
    }

    /// A picture without its details, or an SVG that was checked; `None` for any other file.
    fn pictured(&self, file: &RawFile) -> Option<Result<Vec<u8>, Reason>> {
        let extension = Path::new(&file.name).extension().and_then(|e| e.to_str()).unwrap_or_default();
        let lower = extension.to_ascii_lowercase();
        if lower == "svg" {
            let checked = picture::clean(&lower, &file.bytes)
                .and_then(|_| text_file(&file.bytes).ok_or(Reason::Details))
                .and_then(|text| self.check_svg(text));
            return Some(checked.map(|()| file.bytes.clone()));
        }
        // A picture under another name carries its details all the same.
        let holds = picture::EXTENSIONS.contains(&lower.as_str()) || picture::can_hold_details(&file.bytes);
        holds.then(|| picture::clean(&lower, &file.bytes).map(Cow::into_owned))
    }

    /// One of your own files travels as it is or stays behind: it is never rewritten.
    fn own_bytes(&mut self, file: &RawFile) -> Result<Vec<u8>, Reason> {
        if file.name.strip_prefix(own::PREFIX).is_none_or(own::listed_private) {
            return Err(Reason::Private);
        }
        self.check_key(&file.name)?;
        if let Some(picture) = self.pictured(file) {
            return picture;
        }
        if let Some(text) = text_file(&file.bytes) {
            self.check_whole(text, is_structured(&file.name))?;
        }
        Ok(file.bytes.clone())
    }

    /// The bytes of a whole file as they may be carried: its own, or rewritten without the values that must stay.
    fn file_bytes(&mut self, file: &RawFile) -> Result<Vec<u8>, Reason> {
        self.check_key(&file.name)?;
        if let Some(picture) = self.pictured(file) {
            return picture;
        }
        let extension = Path::new(&file.name).extension().and_then(|e| e.to_str()).unwrap_or_default();
        let separator = is_structured(&file.name);
        let Some(text) = text_file(&file.bytes) else { return Ok(file.bytes.clone()) };
        let rewritten = match extension {
            "toml" => toml::from_str::<Table>(text).ok().and_then(|table| {
                let clean = self.scrub_toml(&Value::Table(table.clone()), &file.name, "")?;
                let changed = clean.as_table() != Some(&table);
                Some((changed, toml::to_string(&clean).ok()?))
            }),
            "json" => serde_json::from_str::<serde_json::Value>(text).ok().and_then(|json| {
                let clean = self.scrub_json(&json, &file.name, "")?;
                let changed = clean != json;
                let mut out = serde_json::to_string_pretty(&clean).ok()?;
                out.push('\n');
                Some((changed, out))
            }),
            _ => None,
        };
        match rewritten {
            Some((false, _)) if self.check_whole(text, separator).is_ok() => Ok(file.bytes.clone()),
            Some((_, out)) => self.check_whole(&out, separator).map(|()| out.into_bytes()),
            None => self.check_whole(text, separator).map(|()| file.bytes.clone()),
        }
    }

    fn file_string(&mut self, file: &str, at: &str, key: &str, text: &str) -> Option<String> {
        let command = self.scopes.file_part(file) == Some(Part::Command);
        let result = check_value(key, text)
            .and_then(|()| if command { Ok(()) } else { self.check_home(text) })
            .and_then(|()| self.home.rewrite(text, false));
        match result {
            Ok(text) => Some(text),
            Err(reason) => {
                self.leave(format!("{file}#{at}"), reason);
                None
            }
        }
    }

    fn file_key(&mut self, file: &str, at: &str, key: &str) -> Option<String> {
        if let Err(reason) = self.check_key(key) {
            self.leave(format!("{file}#{at}.<key>"), reason);
            return None;
        }
        Some(if at.is_empty() { key.to_owned() } else { format!("{at}.{key}") })
    }

    fn scrub_toml(&mut self, value: &Value, file: &str, at: &str) -> Option<Value> {
        let key = at.rsplit('.').next().unwrap_or_default();
        Some(match value {
            Value::String(text) => Value::String(self.file_string(file, at, key, text)?),
            Value::Array(array) => Value::Array(array.iter().filter_map(|v| self.scrub_toml(v, file, at)).collect()),
            Value::Table(table) => {
                let mut out = Table::new();
                for (key, value) in table {
                    let Some(at) = self.file_key(file, at, key) else { continue };
                    if let Some(value) = self.scrub_toml(value, file, &at) {
                        out.insert(key.clone(), value);
                    }
                }
                Value::Table(out)
            }
            other => other.clone(),
        })
    }

    fn scrub_json(&mut self, value: &serde_json::Value, file: &str, at: &str) -> Option<serde_json::Value> {
        use serde_json::Value as Json;
        let key = at.rsplit('.').next().unwrap_or_default();
        Some(match value {
            Json::String(text) => Json::String(self.file_string(file, at, key, text)?),
            Json::Array(array) => Json::Array(array.iter().filter_map(|v| self.scrub_json(v, file, at)).collect()),
            Json::Object(object) => {
                let mut out = serde_json::Map::new();
                for (key, value) in object {
                    let Some(at) = self.file_key(file, at, key) else { continue };
                    if let Some(value) = self.scrub_json(value, file, &at) {
                        out.insert(key.clone(), value);
                    }
                }
                Json::Object(out)
            }
            other => other.clone(),
        })
    }
}

/// Takes out of `lock` every path `chosen` has a value at. `chosen` is unfiltered and keeps its own names.
fn drop_chosen(lock: &mut Table, chosen: &Table, screens: &Screens) {
    for (key, value) in chosen {
        let key = screens.rename(key);
        let remove = match (lock.get_mut(&key), value) {
            (Some(Value::Table(inner)), Value::Table(chosen)) => {
                let held = inner.len();
                drop_chosen(inner, chosen, screens);
                inner.is_empty() && held > 0
            }
            (found, _) => found.is_some(),
        };
        if remove {
            lock.remove(&key);
        }
    }
}

/// The setup these inputs give, and what stays behind.
pub fn build(scopes: &Scopes, inputs: &Inputs, options: &Options, pictures: &mut Pictures) -> (Setup, Vec<LeftOut>) {
    let screens = Screens::collect(&[&inputs.full, &inputs.merged]);
    filtered(scopes, inputs, options, &screens, pictures, false)
}

/// What an export of a stranger's setup would keep: the same rules, with its names left as they are written.
/// `pictures` is sealed, so that the file cannot name a picture of this computer.
pub fn admit(scopes: &Scopes, inputs: &Inputs, options: &Options, pictures: &mut Pictures) -> (Setup, Vec<LeftOut>) {
    filtered(scopes, inputs, options, &Screens::default(), pictures, true)
}

/// A packed picture of a stranger's setup, without its details.
pub fn admit_picture(extension: &str, bytes: &[u8], home: &Home) -> Result<Vec<u8>, Reason> {
    let cleaned = picture::clean(extension, bytes)?.into_owned();
    if extension == "svg" {
        let text = text_file(&cleaned).ok_or(Reason::Details)?;
        check(&without_embedded(text)?, false)?;
        if home.found_in(text) {
            return Err(Reason::Home);
        }
    }
    Ok(cleaned)
}

fn filtered(
    scopes: &Scopes,
    inputs: &Inputs,
    options: &Options,
    screens: &Screens,
    pictures: &mut Pictures,
    stranger: bool,
) -> (Setup, Vec<LeftOut>) {
    let mut packed = Packed { files: BTreeMap::new(), pictures: BTreeMap::new(), bytes: 0 };
    let mut walk = Walk {
        scopes,
        home: pictures.home().clone(),
        screens,
        pictures,
        packed: &mut packed,
        parts: &options.parts,
        exec: &inputs.exec,
        owner: String::new(),
        choices: true,
        stranger,
        left: inputs.left_out.clone(),
    };

    let mut version = scopes.versions.clone();
    let mut trees = |walk: &mut Walk<'_>, source: &Trees| {
        let mut out = Trees::new();
        for (owner, table) in source {
            walk.owner.clone_from(owner);
            let mut table = table.clone();
            // The shell's version travels in `[setup.version]`, not as a setting.
            if owner == "shell"
                && let Some(found) = table.remove("config_version").and_then(|v| v.as_integer())
            {
                version.insert(owner.clone(), found);
            }
            if let Some(table) = walk.table(&table, &scopes.root(owner), &mut Vec::new())
                && !table.is_empty()
            {
                out.insert(owner.clone(), table);
            }
        }
        out
    };

    let chosen = trees(&mut walk, &inputs.merged);
    "files".clone_into(&mut walk.owner);
    for file in &inputs.files {
        if scopes.file_part(&file.name).is_some_and(|part| options.parts.contains(&part)) {
            walk.file(file);
        }
    }
    let mut left = std::mem::take(&mut walk.left);
    walk.choices = false;
    let mut lock = trees(&mut walk, &inputs.full);
    for (owner, tree) in &mut lock {
        if let Some(chosen) = inputs.merged.get(owner) {
            drop_chosen(tree, chosen, screens);
        }
    }
    lock.retain(|_, tree| !tree.is_empty());
    let seen: BTreeSet<LeftOut> = left.iter().cloned().collect();
    let more: BTreeSet<LeftOut> = walk.left.into_iter().filter(|item| !seen.contains(item)).collect();
    left.extend(more);
    left.sort();

    // Only the entries that brought a file.
    let brought = |entry: &&String| {
        let mut below = packed.files.keys().filter_map(|name| name.strip_prefix(own::PREFIX));
        below.any(|relative| own::within(relative, entry))
    };
    let head = Head {
        own: inputs.own.iter().filter(brought).cloned().collect(),
        name: options.name.clone(),
        created: options.created,
        andromeda: inputs.andromeda.clone(),
        parts: options.parts.clone(),
        version,
        screens: if options.parts.contains(&Part::Machine) { screens.by_role() } else { BTreeMap::new() },
    };
    let (apps, system) = (inputs.apps.clone(), inputs.system.clone());
    let files = packed.files;
    (Setup { head, trees: chosen, lock, files, apps, system, edited: Vec::new(), read: BTreeMap::new() }, left)
}
