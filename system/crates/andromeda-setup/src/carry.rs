//! What a write of the kept folder takes over: the parts the folder has and this computer never kept there, read like
//! a stranger's file. Where both have something at one place, this computer's stands.

use crate::compare::same;
use crate::file::{Blob, Data, Setup, Trees};
use crate::filter::{Home, admit_picture, secret};
use crate::gather::sha256;
use crate::plan::{admitted, effective, insert, lookup, remove};
use crate::scopes::{Nodes, Scopes, all_tables};
use crate::steps::System;
use crate::{Part, own};
use anyhow::Result;
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;
use toml::{Table, Value};

const IMAGE: &str = "setup:";

struct Carry<'a> {
    scopes: &'a Scopes,
    theirs: &'a Setup,
    /// The parts of the folder this computer keeps.
    shared: BTreeSet<Part>,
    home: &'a Path,
}

fn same_table(a: &Table, b: &Table) -> bool {
    a.len() == b.len() && a.iter().all(|(key, value)| b.get(key).is_some_and(|other| same(value, other)))
}

/// The fields of an entry that say which one it is.
fn identity_of(entry: &Table, identity: &[String]) -> Table {
    identity.iter().filter_map(|field| Some((field.clone(), entry.get(field)?.clone()))).collect()
}

/// Puts into our entry what theirs holds and this computer's parts do not see.
fn add_carried(ours: &mut Table, theirs: &Table, seen: &Table) {
    for (key, value) in theirs {
        match (seen.get(key), value) {
            (None, _) => {
                ours.entry(key.clone()).or_insert_with(|| value.clone());
            }
            (Some(Value::Table(seen)), Value::Table(value)) => {
                if let Value::Table(inner) = ours.entry(key.clone()).or_insert_with(|| Value::Table(Table::new())) {
                    add_carried(inner, value, seen);
                    if inner.is_empty() {
                        ours.remove(key);
                    }
                }
            }
            (Some(_), _) => {}
        }
    }
}

fn put(ours: &mut Setup, owner: &str, path: &[String], value: Value, chosen: bool) {
    let trees = if chosen { &mut ours.trees } else { &mut ours.lock };
    insert(trees.entry(owner.to_owned()).or_default(), path, value);
    // The lock holds nothing that is chosen.
    if chosen && let Some(lock) = ours.lock.get_mut(owner) {
        remove(lock, path);
    }
}

impl Carry<'_> {
    /// One entry of a list as this computer's parts see it; `None` when nothing of it is theirs.
    fn seen(&self, owner: &str, path: &[String], item: &Table) -> Result<Option<Table>> {
        let mut tree = Table::new();
        insert(&mut tree, path, Value::Array(vec![Value::Table(item.clone())]));
        let trees = Trees::from([(owner.to_owned(), tree)]);
        let one = Setup { head: self.theirs.head.clone(), trees, ..Setup::default() };
        let (one, _) = admitted(self.scopes, &one, self.shared.clone(), self.home)?;
        let list = lookup(one.trees.get(owner), path).and_then(Value::as_array);
        Ok(list.and_then(|list| list.first()).and_then(Value::as_table).cloned())
    }

    /// A list of tables, whose entries hold settings of several parts. An entry of ours gets the carried settings of
    /// the entry of theirs with its identity. One of theirs that we identify and do not have is deleted; one that we
    /// see nothing of, or cannot identify because its identity is carried, stays.
    fn list(
        &self,
        ours: &mut Setup,
        owner: &str,
        path: &[String],
        identity: &[String],
        theirs: &[Value],
        chosen: bool,
    ) -> Result<()> {
        // A list chosen here has nothing to take from a default of theirs.
        if !chosen && lookup(ours.trees.get(owner), path).is_some() {
            return Ok(());
        }
        let items: Vec<&Table> = theirs.iter().filter_map(Value::as_table).collect();
        let views = items.iter().map(|item| self.seen(owner, path, item)).collect::<Result<Vec<_>>>()?;
        let shown: Vec<&Table> = views.iter().flatten().collect();
        if shown.len() == items.len() && shown.iter().zip(&items).all(|(a, b)| same_table(a, b)) {
            return Ok(());
        }
        let held = lookup(ours.trees.get(owner), path).or_else(|| lookup(ours.lock.get(owner), path));
        let mine: Vec<&Table> =
            held.and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_table).collect();
        let mut used = vec![false; items.len()];
        let mut merged = Vec::new();
        for &entry in &mine {
            let wanted = identity_of(entry, identity);
            let found = items.iter().zip(&views).zip(&mut used).find_map(|((&item, view), used)| {
                let view = view.as_ref().filter(|view| !*used && same_table(&identity_of(view, identity), &wanted))?;
                *used = true;
                Some((item, view))
            });
            let mut entry = entry.clone();
            if let Some((item, view)) = found {
                add_carried(&mut entry, item, view);
            }
            merged.push(entry);
        }
        for (at, ((&item, view), used)) in items.iter().zip(&views).zip(used).enumerate() {
            let gone = view
                .as_ref()
                .is_some_and(|view| identity_of(item, identity).is_empty() || !identity_of(view, identity).is_empty());
            if !used && !gone {
                merged.insert(at.min(merged.len()), item.clone());
            }
        }
        if !merged.is_empty() {
            put(ours, owner, path, Value::Array(merged.into_iter().map(Value::Table).collect()), chosen);
        }
        Ok(())
    }

    /// `table` of theirs against `seen`, what this computer's parts see of it: what is not seen is carried.
    #[allow(clippy::too_many_arguments)]
    fn walk(
        &self,
        ours: &mut Setup,
        owner: &str,
        nodes: &Nodes<'_>,
        table: &Table,
        seen: Option<&Table>,
        path: &mut Vec<String>,
        chosen: bool,
    ) -> Result<()> {
        for (key, value) in table {
            let nodes = nodes.key(key);
            path.push(key.clone());
            let seen = seen.and_then(|seen| seen.get(key));
            match value {
                Value::Table(inner) if nodes.has_keys() && !nodes.holds_action() && !inner.is_empty() => {
                    self.walk(ours, owner, &nodes, inner, seen.and_then(Value::as_table), path, chosen)?;
                }
                Value::Array(list) if nodes.has_items() && all_tables(list) && !list.is_empty() => {
                    self.list(ours, owner, path, nodes.items().identity(), list, chosen)?;
                }
                _ => {
                    let held = lookup(ours.trees.get(owner), path).is_some()
                        || (!chosen && lookup(ours.lock.get(owner), path).is_some());
                    if seen.is_none() && !held {
                        put(ours, owner, path, value.clone(), chosen);
                    }
                }
            }
            path.pop();
        }
        Ok(())
    }

    /// The pictures carried settings name, under the name of the bytes that are taken.
    fn pictures(&self, ours: &mut Setup) {
        fn each(value: &mut Value, take: &mut impl FnMut(&mut String)) {
            match value {
                Value::String(text) => take(text),
                Value::Array(array) => array.iter_mut().for_each(|value| each(value, take)),
                Value::Table(table) => table.iter_mut().for_each(|(_, value)| each(value, take)),
                _ => {}
            }
        }
        let home = Home::new(self.home);
        let (theirs, files) = (self.theirs, &mut ours.files);
        let mut renamed = BTreeMap::new();
        let mut take = |text: &mut String| {
            let Some(name) = text.strip_prefix(IMAGE).filter(|name| name.starts_with("images/")) else { return };
            if let Some(new) = renamed.get(name) {
                text.clone_from(new);
                return;
            }
            if files.contains_key(name) {
                return;
            }
            let Some(Data::Bytes(bytes)) = theirs.files.get(name).map(|blob| &blob.data) else { return };
            let extension = name.rsplit('.').next().unwrap_or_default();
            let Ok(cleaned) = admit_picture(extension, bytes, &home) else { return };
            let checksum = sha256(&cleaned);
            let new = format!("images/{}.{extension}", &checksum[..16]);
            let blob = Blob { sha256: checksum, size: cleaned.len() as u64, data: Data::Bytes(cleaned), exec: false };
            files.insert(new.clone(), blob);
            let new = format!("{IMAGE}{new}");
            renamed.insert(name.to_owned(), new.clone());
            *text = new;
        };
        for tree in ours.trees.values_mut().chain(ours.lock.values_mut()) {
            tree.iter_mut().for_each(|(_, value)| each(value, &mut take));
        }
    }
}

/// Puts into `ours`, an export of the parts `kept`, everything `theirs` holds of its other parts, except those of
/// `dropped`: this computer kept them there before and takes them out.
pub fn carry(
    scopes: &Scopes,
    ours: &mut Setup,
    theirs: &Setup,
    kept: &BTreeSet<Part>,
    dropped: &BTreeSet<Part>,
    home: &Path,
) -> Result<()> {
    let parts: BTreeSet<Part> = theirs.head.parts.difference(dropped).copied().collect();
    let carried: BTreeSet<Part> = parts.difference(kept).copied().collect();
    if carried.is_empty() {
        return Ok(());
    }
    let shared: BTreeSet<Part> = parts.intersection(kept).copied().collect();
    let (all, _) = admitted(scopes, theirs, parts, home)?;
    let (view, _) = admitted(scopes, theirs, shared.clone(), home)?;
    let view = effective(&view.trees, &view.lock);
    let merge = Carry { scopes, theirs, shared, home };
    // What they chose goes first: a default of theirs never stands where something is chosen.
    for (from, chosen) in [(&all.trees, true), (&all.lock, false)] {
        for (owner, tree) in from {
            merge.walk(ours, owner, &scopes.root(owner), tree, view.get(owner), &mut Vec::new(), chosen)?;
        }
    }
    for (name, blob) in &all.files {
        let part = scopes.file_part(name);
        if name.starts_with("files/") && part.is_some_and(|part| carried.contains(&part)) {
            ours.files.entry(name.clone()).or_insert_with(|| blob.clone());
        }
    }
    if carried.contains(&Part::Files) {
        ours.head.own = all.head.own.iter().filter(|entry| !own::listed_private(entry)).cloned().collect();
    }
    if carried.contains(&Part::Apps) {
        ours.apps.clone_from(&theirs.apps);
    }
    if carried.contains(&Part::System) {
        ours.system = System::carried(&theirs.system);
    }
    if carried.contains(&Part::Machine) {
        let home = Home::new(home);
        for (role, name) in &theirs.head.screens {
            if !secret(name) && !home.found_in(name) {
                ours.head.screens.entry(role.clone()).or_insert_with(|| name.clone());
            }
        }
    }
    merge.pictures(ours);
    ours.head.parts.extend(carried);
    Ok(())
}
