//! What a file says of how its pages are built (headings, tables, what a picture shows), for programs that read aloud.

use crate::doc::Doc;
use crate::object::{Dict, Id, Obj};
use std::collections::HashSet;

/// Leaves only what is said of these pages: of others it holds the words too. Part of the edit under way.
pub(crate) fn trim(doc: &mut Doc, pages: &[Id]) {
    let Some(root) = doc.root().get("StructTreeRoot").and_then(Obj::id) else { return };
    let Some(mut tree) = doc.get(root).dict().cloned() else { return };
    let mut walk = Trim { pages: pages.iter().copied().collect(), kept: HashSet::new(), seen: HashSet::new() };
    let left = tree.get("K").cloned().and_then(|kids| walk.kids(doc, &kids, None, 0));
    if left.is_none() {
        let id = doc.root_id();
        doc.change(id, |d| ["StructTreeRoot", "MarkInfo"].iter().for_each(|k| drop(d.remove(k))));
        return;
    }
    tree.set("K", left.unwrap_or_default());
    tree.remove("IDTree");
    // From the numbers of tags on a page to what they are a part of.
    let mut used: HashSet<i64> = HashSet::new();
    for &page in pages {
        used.extend(doc.get(page).dict().and_then(|d| d.get("StructParents")).and_then(Obj::int));
    }
    let mut numbers = Vec::new();
    leaves(doc, &doc.at(&tree, "ParentTree"), 0, &mut |key, value| {
        let there = match doc.resolve(value) {
            Obj::Array(_) => used.contains(&key),
            _ => value.id().is_some_and(|id| walk.kept.contains(&id)),
        };
        if there {
            numbers.push((key, value.clone()));
        }
    });
    numbers.sort_by_key(|(key, _)| *key);
    let list = numbers.into_iter().flat_map(|(key, value)| [Obj::Int(key), value]).collect();
    tree.set("ParentTree", Dict::new().with("Nums", Obj::Array(list)));
    doc.set(root, tree);
}

fn leaves(doc: &Doc, node: &Obj, depth: usize, take: &mut impl FnMut(i64, &Obj)) {
    let Some(node) = node.dict().filter(|_| depth < 32) else { return };
    for pair in doc.at(node, "Nums").array().unwrap_or_default().chunks_exact(2) {
        if let Some(key) = pair[0].int() {
            take(key, &pair[1]);
        }
    }
    for kid in doc.at(node, "Kids").array().unwrap_or_default() {
        leaves(doc, &doc.resolve(kid), depth + 1, take);
    }
}

struct Trim {
    pages: HashSet<Id>,
    kept: HashSet<Id>,
    seen: HashSet<Id>,
}

impl Trim {
    /// The kids that say something of a page that is there; `None` when no kid does.
    fn kids(&mut self, doc: &mut Doc, kids: &Obj, page: Option<Id>, depth: usize) -> Option<Obj> {
        let list = match kids {
            Obj::Ref(id) => match doc.get(*id) {
                Obj::Array(all) => all,
                _ => return self.kid(doc, kids, page, depth).then(|| kids.clone()),
            },
            Obj::Array(all) => all.clone(),
            one => return self.kid(doc, one, page, depth).then(|| one.clone()),
        };
        let left: Vec<Obj> = list.into_iter().filter(|kid| self.kid(doc, kid, page, depth)).collect();
        (!left.is_empty()).then_some(Obj::Array(left))
    }

    fn kid(&mut self, doc: &mut Doc, kid: &Obj, page: Option<Id>, depth: usize) -> bool {
        let there = |page: Option<Id>, all: &HashSet<Id>| page.is_some_and(|p| all.contains(&p));
        if kid.int().is_some() {
            return there(page, &self.pages);
        }
        let object = doc.resolve(kid);
        let Some(dict) = object.dict() else { return false };
        let page = dict.get("Pg").and_then(Obj::id).or(page);
        if dict.is("Type", "MCR") || dict.is("Type", "OBJR") {
            return there(page, &self.pages);
        }
        let Some(id) = kid.id() else { return false };
        // Each stands in one place; a file that says otherwise could go round for ever.
        if depth > 200 || !self.seen.insert(id) {
            return false;
        }
        let own = match dict.get("K") {
            Some(kids) => match self.kids(doc, &kids.clone(), page, depth + 1) {
                Some(left) => {
                    if left != *kids {
                        let mut new = dict.clone();
                        new.set("K", left);
                        doc.set(id, new);
                    }
                    true
                }
                None => false,
            },
            None => there(dict.get("Pg").and_then(Obj::id), &self.pages),
        };
        if own {
            self.kept.insert(id);
        }
        own
    }
}
