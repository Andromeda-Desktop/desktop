//! What differs between two setups, listed path by listed path, and what a setup holds per part.

use crate::Part;
use crate::file::{Blob, Setup};
use crate::scopes::{Scopes, Seg, show_path};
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

/// The settings the user chose and the files of each part the setup was asked for.
pub fn count(scopes: &Scopes, setup: &Setup) -> BTreeMap<Part, Count> {
    let mut counts: BTreeMap<Part, Count> = setup.head.parts.iter().map(|&part| (part, Count::default())).collect();
    for (owner, tree) in &setup.trees {
        for (part, _) in scopes.leaves(owner, tree).values() {
            if let Some(count) = counts.get_mut(part) {
                count.settings += 1;
            }
        }
    }
    for name in setup.files.keys() {
        if let Some(count) = scopes.file_part(name).and_then(|part| counts.get_mut(&part)) {
            count.files += 1;
        }
    }
    counts
}

fn colour(text: &str) -> bool {
    text.strip_prefix('#')
        .is_some_and(|hex| matches!(hex.len(), 3 | 4 | 6 | 8) && hex.bytes().all(|b| b.is_ascii_hexdigit()))
}

#[allow(clippy::cast_precision_loss, clippy::float_cmp)]
fn same(a: &Value, b: &Value) -> bool {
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

fn json(value: &Value) -> Json {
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

type Leaves<'a> = BTreeMap<Vec<Seg>, (Part, &'a Value)>;

fn leaves<'a>(scopes: &Scopes, owner: &str, trees: &'a crate::file::Trees) -> Leaves<'a> {
    trees.get(owner).map(|tree| scopes.leaves(owner, tree)).unwrap_or_default()
}

/// `file` against `here`, in the parts the file was made with. A side's value is its chosen one, else its effective one.
pub fn compare(scopes: &Scopes, file: &Setup, here: &Setup) -> Comparison {
    let parts = &file.head.parts;
    let mut result = Comparison { parts: parts.iter().map(|&part| (part, Vec::new())).collect(), defaults: 0 };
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
        let checksum = |blob: Option<&Blob>| blob.map(|b| b.sha256.clone());
        let (theirs, ours) = (checksum(file.files.get(name)), checksum(here.files.get(name)));
        if theirs == ours {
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
