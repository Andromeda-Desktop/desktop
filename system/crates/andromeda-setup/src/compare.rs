//! What differs between two setups, listed path by listed path, and what a setup holds per part.

use crate::apps::Apps;
use crate::file::{Blob, Setup};
use crate::host::Host;
use crate::scopes::{Scopes, Seg, show_path};
use crate::steps::{Chosen, What};
use crate::{Part, apps, gather};
use anyhow::Result;
use serde::Serialize;
use serde_json::Value as Json;
use std::collections::{BTreeMap, BTreeSet};
use toml::Value;

#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Difference {
    pub owner: String,
    pub path: String,
    pub file: Option<Json>,
    pub here: Option<Json>,
}

#[derive(Debug, Default, Serialize)]
pub struct Comparison {
    pub parts: BTreeMap<Part, Vec<Difference>>,
    /// Paths that differ only because a shipped default changed.
    pub defaults: usize,
    /// For information: the apps that are here and not in the file, which no import changes.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub extra: Option<Apps>,
}

impl Comparison {
    pub fn differences(&self) -> impl Iterator<Item = (Part, &Difference)> {
        self.parts.iter().flat_map(|(part, list)| list.iter().map(|d| (*part, d)))
    }
}

#[derive(Debug, Default, Clone, Copy, PartialEq, Serialize)]
pub struct Count {
    pub settings: usize,
    pub files: usize,
}

/// One setting or file of a setup; a file has the owner `files`.
#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Member {
    pub owner: String,
    pub path: String,
}

/// The settings the user chose and the files of each part the setup was asked for.
pub fn members(scopes: &Scopes, setup: &Setup) -> BTreeMap<Part, Vec<Member>> {
    let mut members: BTreeMap<Part, Vec<Member>> = setup.head.parts.iter().map(|&part| (part, Vec::new())).collect();
    for (owner, tree) in &setup.trees {
        for (path, (part, _)) in scopes.leaves(owner, tree) {
            if let Some(list) = members.get_mut(&part) {
                list.push(Member { owner: owner.clone(), path: show_path(&path) });
            }
        }
    }
    for name in setup.files.keys() {
        if let Some(list) = scopes.file_part(name).and_then(|part| members.get_mut(&part)) {
            list.push(Member { owner: "files".to_owned(), path: name.clone() });
        }
    }
    if let Some(list) = members.get_mut(&Part::Apps) {
        let names = setup.apps.lists().into_iter().flat_map(|(_, names)| names);
        list.extend(names.map(|name| Member { owner: "apps".to_owned(), path: name.clone() }));
    }
    if let Some(list) = members.get_mut(&Part::System) {
        list.extend(setup.system.keys().map(|key| Member { owner: "system".to_owned(), path: key.clone() }));
    }
    members
}

pub fn count(scopes: &Scopes, setup: &Setup) -> BTreeMap<Part, Count> {
    let count = |list: Vec<Member>| {
        let files = list.iter().filter(|member| member.owner == "files").count();
        Count { settings: list.len() - files, files }
    };
    members(scopes, setup).into_iter().map(|(part, list)| (part, count(list))).collect()
}

fn colour(text: &str) -> bool {
    text.strip_prefix('#')
        .is_some_and(|hex| matches!(hex.len(), 3 | 4 | 6 | 8) && hex.bytes().all(|b| b.is_ascii_hexdigit()))
}

/// Equal as settings: integers and floats compare as numbers, colours without regard to case.
#[allow(clippy::cast_precision_loss, clippy::float_cmp)]
pub fn same(a: &Value, b: &Value) -> bool {
    match (a, b) {
        (Value::Integer(i), Value::Float(f)) | (Value::Float(f), Value::Integer(i)) => *i as f64 == *f,
        (Value::Float(x), Value::Float(y)) => x == y || (x.is_nan() && y.is_nan()),
        (Value::String(x), Value::String(y)) if colour(x) && colour(y) => x.eq_ignore_ascii_case(y),
        (Value::Array(x), Value::Array(y)) => x.len() == y.len() && x.iter().zip(y).all(|(x, y)| same(x, y)),
        (Value::Table(x), Value::Table(y)) => {
            x.len() == y.len() && x.iter().all(|(k, v)| y.get(k).is_some_and(|w| same(v, w)))
        }
        _ => a == b,
    }
}

pub fn json(value: &Value) -> Json {
    match value {
        Value::String(v) => Json::from(v.as_str()),
        Value::Integer(v) => Json::from(*v),
        Value::Float(v) => Json::from(*v),
        Value::Boolean(v) => Json::from(*v),
        Value::Datetime(v) => Json::from(v.to_string()),
        Value::Array(v) => v.iter().map(json).collect(),
        Value::Table(v) => Json::Object(v.iter().map(|(k, v)| (k.clone(), json(v))).collect()),
    }
}

/// Adds what an import of `file` would change outside the settings files: the language and time zone it sets and
/// the apps it lists that are not here. With `extra` also the apps that are here and not in the file.
pub fn beyond(host: &dyn Host, file: &Setup, extra: bool, comparison: &mut Comparison) -> Result<()> {
    let parts = &file.head.parts;
    let chosen = Chosen { apps: parts.contains(&Part::Apps), system: parts.contains(&Part::System) };
    let asked = gather::asked(host, file, chosen)?;
    if let Some(list) = comparison.parts.get_mut(&Part::System) {
        for step in asked.steps(Chosen { apps: false, ..chosen }).all() {
            let (old, new) = match step.what() {
                What::Language { old, new } | What::Timezone { old, new } => (old, new),
                What::Packages { .. } | What::Flatpak { .. } | What::ByHand { .. } => continue,
            };
            let (owner, path) = ("system".to_owned(), step.id().name().to_owned());
            let (file, here) = (Some(Json::from(new.clone())), old.clone().map(Json::from));
            list.push(Difference { owner, path, file, here });
        }
    }
    if let Some(list) = comparison.parts.get_mut(&Part::Apps) {
        let missing = apps::missing(&asked.wanted.apps, &asked.apps);
        for (kind, names) in missing.lists() {
            list.extend(names.iter().map(|name| Difference {
                owner: "apps".to_owned(),
                path: name.clone(),
                file: Some(Json::from(kind)),
                here: None,
            }));
        }
        if extra {
            let mut here = gather::installed(host).installed.apps;
            let named = file.apps.names();
            for names in [&mut here.repo, &mut here.tools, &mut here.aur, &mut here.flatpak] {
                names.retain(|name| !named.contains(name.as_str()));
            }
            comparison.extra = Some(here);
        }
    }
    Ok(())
}

type Leaves<'a> = BTreeMap<Vec<Seg>, (Part, &'a Value)>;

fn leaves<'a>(scopes: &Scopes, owner: &str, trees: &'a crate::file::Trees) -> Leaves<'a> {
    trees.get(owner).map(|tree| scopes.leaves(owner, tree)).unwrap_or_default()
}

/// `file` against `here`, in the parts the file was made with. A side's value is its chosen one, else its effective one.
pub fn compare(scopes: &Scopes, file: &Setup, here: &Setup) -> Comparison {
    let parts = &file.head.parts;
    let parts = parts.iter().map(|&part| (part, Vec::new())).collect();
    let mut result = Comparison { parts, defaults: 0, extra: None };
    let sides = [&file.trees, &file.lock, &here.trees, &here.lock];
    let owners: BTreeSet<&String> = sides.iter().flat_map(|trees| trees.keys()).collect();
    for owner in owners {
        let [file_chosen, file_lock, here_chosen, here_lock] = sides.map(|trees| leaves(scopes, owner, trees));
        let maps = [&file_chosen, &file_lock, &here_chosen, &here_lock];
        let paths: BTreeSet<&Vec<Seg>> = maps.iter().flat_map(|map| map.keys()).collect();
        for path in paths {
            let theirs = file_chosen.get(path).or_else(|| file_lock.get(path));
            let ours = here_chosen.get(path).or_else(|| here_lock.get(path));
            let Some(&(part, _)) = theirs.or(ours) else { continue };
            let equal = matches!((theirs, ours), (Some((_, a)), Some((_, b))) if same(a, b));
            let Some(list) = result.parts.get_mut(&part) else { continue };
            if equal {
                continue;
            }
            list.push(Difference {
                owner: owner.clone(),
                path: show_path(path),
                file: theirs.map(|(_, v)| json(v)),
                here: ours.map(|(_, v)| json(v)),
            });
            if !file_chosen.contains_key(path) && !here_chosen.contains_key(path) {
                result.defaults += 1;
            }
        }
    }
    let names: BTreeSet<&String> =
        file.files.keys().chain(here.files.keys()).filter(|name| name.starts_with("files/")).collect();
    for name in names {
        let checksum =
            |blob: Option<&Blob>| blob.map(|b| if b.exec { format!("{} exec", b.sha256) } else { b.sha256.clone() });
        let (theirs, ours) = (checksum(file.files.get(name)), checksum(here.files.get(name)));
        // A folder entry only adds and replaces: what only this computer has in it stays.
        if theirs == ours || (theirs.is_none() && scopes.in_folder(name)) {
            continue;
        }
        if let Some(list) = scopes.file_part(name).and_then(|part| result.parts.get_mut(&part)) {
            list.push(Difference {
                owner: "files".to_owned(),
                path: name.clone(),
                file: theirs.map(Json::from),
                here: ours.map(Json::from),
            });
        }
    }
    result
}
