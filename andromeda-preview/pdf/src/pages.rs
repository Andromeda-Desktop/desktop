//! Whole pages: their order, their turns, taking them out, and putting in those of another document.

use crate::doc::Doc;
use crate::object::{Dict, Id, Obj, Parser, Token, numbers};
use crate::placed::contents;
use crate::qpdf::{Error, Write};
use std::collections::{HashMap, HashSet};

/// What a page has from the tree above it.
const INHERITED: [&str; 4] = ["Resources", "MediaBox", "CropBox", "Rotate"];

/// The page's dictionary with all it had from the tree above in it.
pub(crate) fn on_its_own(doc: &Doc, id: Id) -> Dict {
    let mut page = doc.get(id).dict().cloned().unwrap_or_default();
    let mut above = doc.at(&page, "Parent");
    for _ in 0..64 {
        let Some(up) = above.dict().cloned() else { break };
        for key in INHERITED {
            if !page.has(key)
                && let Some(value) = up.get(key)
            {
                page.set(key, value.clone());
            }
        }
        above = doc.at(&up, "Parent");
    }
    page
}

/// Puts `pages` under the root as they are listed; the old tree above them goes.
pub(crate) fn plant(doc: &mut Doc, pages: &[Id]) {
    // A few in each branch, so that a reader finds page 5000 without reading a list of them all.
    const BRANCH: usize = 64;
    let root = doc.root_id();
    let tree = doc.root().get("Pages").and_then(Obj::id);
    let top = tree.unwrap_or_else(|| doc.add(Dict::new()));
    let count = |n: usize| i64::try_from(n).unwrap_or(i64::MAX);
    let refs = |ids: &[Id]| Obj::Array(ids.iter().map(|&id| Obj::Ref(id)).collect());
    let mut kids = Vec::new();
    if pages.len() <= BRANCH {
        for &page in pages {
            under(doc, page, top);
        }
        kids.extend_from_slice(pages);
    } else {
        for some in pages.chunks(BRANCH.max(pages.len().div_ceil(BRANCH))) {
            let branch = doc.add(Dict::new().with("Type", "Pages").with("Parent", Obj::Ref(top)).with("Kids", refs(some)).with("Count", count(some.len())));
            for &page in some {
                under(doc, page, branch);
            }
            kids.push(branch);
        }
    }
    doc.set(top, Dict::new().with("Type", "Pages").with("Kids", refs(&kids)).with("Count", count(pages.len())));
    if tree.is_none() {
        doc.change(root, |d| d.set("Pages", Obj::Ref(top)));
    }
    crate::stamp::renumber(doc, pages);
}

fn under(doc: &mut Doc, page: Id, branch: Id) {
    let mut dict = on_its_own(doc, page);
    dict.set("Parent", Obj::Ref(branch));
    dict.set("Type", "Page");
    doc.set(page, dict);
}

/// The document's pages are those listed, each by its number now, in that order. One listed twice is there twice; one
/// not listed is gone, with its boxes of a form and all that leads to it. False when the list has a page that is not
/// there, or is empty: a document has a page at least.
pub fn arrange(doc: &mut Doc, order: &[usize]) -> bool {
    let old = doc.pages();
    if order.is_empty() || order.iter().any(|&i| i >= old.len()) || order.len() > 200_000 {
        return false;
    }
    if order.iter().copied().eq(0..old.len()) {
        return true;
    }
    let mut used = HashSet::new();
    let mut pages = Vec::with_capacity(order.len());
    for &i in order {
        let id = old[i].id;
        pages.push(if used.insert(id) { id } else { twin(doc, id) });
    }
    let gone: HashSet<Id> = old.iter().map(|p| p.id).filter(|id| !used.contains(id)).collect();
    if !gone.is_empty() {
        crate::tags::trim(doc, &pages);
        forget(doc, &gone);
    }
    plant(doc, &pages);
    let first = order.iter().enumerate().position(|(i, &was)| i != was).unwrap_or(order.len().min(old.len()));
    finish(doc, first, order.len(), !gone.is_empty());
    true
}

/// Ends the edit: the pages from `first` on may be others.
pub(crate) fn finish(doc: &mut Doc, first: usize, count: usize, whole: bool) {
    let touched = (u32::try_from(first).unwrap_or(0)..u32::try_from(count).unwrap_or(0)).collect();
    if whole { doc.commit_whole(touched) } else { doc.commit(touched) };
}

/// Another page with the same look. Its marks are its own; boxes of a form stay with the first, for a box in two places
/// would be one answer.
fn twin(doc: &mut Doc, id: Id) -> Id {
    let mut page = on_its_own(doc, id);
    let marks: Vec<Obj> = doc.at(&page, "Annots").array().map(<[Obj]>::to_vec).unwrap_or_default();
    page.remove("Annots");
    page.remove("StructParents");
    page.remove("B");
    let new = doc.add(page);
    let mut own = Vec::new();
    for mark in marks {
        let Some(mut dict) = doc.resolve(&mark).dict().cloned() else { continue };
        if dict.is("Subtype", "Widget") || dict.is("Subtype", "Popup") {
            continue;
        }
        for key in ["Popup", "StructParent", "NM", "IRT"] {
            dict.remove(key);
        }
        dict.set("P", Obj::Ref(new));
        own.push(Obj::Ref(doc.add(dict)));
    }
    if !own.is_empty() {
        doc.change(new, |d| d.set("Annots", own));
    }
    new
}

/// Takes out all that leads to these pages, so that a save does not carry them along unseen.
fn forget(doc: &mut Doc, gone: &HashSet<Id>) {
    let mut lost = gone.clone();
    for &page in gone {
        let dict = doc.get(page).dict().cloned().unwrap_or_default();
        lost.extend(doc.at(&dict, "Annots").array().unwrap_or_default().iter().filter_map(Obj::id));
    }
    prune_fields(doc, &lost);
    prune_outline(doc, gone);
    for id in doc.ids() {
        if gone.contains(&id) {
            doc.free(id);
            continue;
        }
        let mut object = doc.get(id);
        let mut led = false;
        // An object number may be stored with any generation; the ones here come from the file itself.
        object.each_ref(&mut |to| led |= lost.contains(to));
        if led {
            cut_refs(&mut object, &lost);
            doc.set(id, object);
        }
    }
}

/// References to what is gone become nothing; in a list they go.
fn cut_refs(object: &mut Obj, lost: &HashSet<Id>) {
    let is_lost = |o: &Obj| matches!(o, Obj::Ref(id) if lost.contains(id));
    match object {
        Obj::Ref(id) if lost.contains(id) => *object = Obj::Null,
        Obj::Array(items) => {
            // A place in the document starts with its page: without it the rest says nothing.
            if items.first().is_some_and(is_lost) && items.get(1).is_some_and(|o| o.name().is_some()) {
                *object = Obj::Null;
                return;
            }
            items.retain(|o| !is_lost(o));
            items.iter_mut().for_each(|o| cut_refs(o, lost));
        }
        Obj::Dict(d) => {
            d.0.retain(|(_, o)| !is_lost(o));
            d.0.iter_mut().for_each(|(_, o)| cut_refs(o, lost));
        }
        Obj::Stream(s) => {
            s.dict.0.retain(|(_, o)| !is_lost(o));
            s.dict.0.iter_mut().for_each(|(_, o)| cut_refs(o, lost));
        }
        _ => {}
    }
}

/// Fields with no box left leave the form.
fn prune_fields(doc: &mut Doc, lost: &HashSet<Id>) {
    fn keep(doc: &mut Doc, id: Id, lost: &HashSet<Id>, depth: usize) -> bool {
        if lost.contains(&id) || depth > 32 {
            return false;
        }
        let dict = doc.get(id).dict().cloned().unwrap_or_default();
        let Some(kids) = doc.at(&dict, "Kids").array().map(<[Obj]>::to_vec) else { return true };
        let left: Vec<Obj> = kids.iter().filter(|k| k.id().is_none_or(|k| keep(doc, k, lost, depth + 1))).cloned().collect();
        if left.len() != kids.len() {
            let any = !left.is_empty();
            doc.change(id, |d| d.set("Kids", left));
            return any;
        }
        true
    }
    let form = doc.dict_at(&doc.root(), "AcroForm");
    let Some(fields) = doc.at(&form, "Fields").array().map(<[Obj]>::to_vec) else { return };
    let left: Vec<Obj> = fields.iter().filter(|f| f.id().is_none_or(|f| keep(doc, f, lost, 0))).cloned().collect();
    if left.len() != fields.len() {
        crate::form::change_form(doc, |d| d.set("Fields", left));
    }
}

/// Where a bookmark or link goes: its page, when it is one of this document.
fn target(doc: &Doc, dict: &Dict) -> Option<Id> {
    place(doc, dict).map(|p| p.0)
}

/// Where a bookmark or link goes: its page, and how high on it when it says so.
pub(crate) fn place(doc: &Doc, dict: &Dict) -> Option<(Id, Option<f64>)> {
    let dest = match doc.at(dict, "Dest") {
        Obj::Null => {
            let action = doc.dict_at(dict, "A");
            if doc.at(&action, "S").name().is_none_or(|s| s != b"GoTo") {
                return None;
            }
            doc.at(&action, "D")
        }
        dest => dest,
    };
    let dest = explicit(doc, &dest)?;
    let dest = dest.array()?;
    let at = match doc.resolve(dest.get(1)?).name() {
        Some(b"XYZ") => dest.get(3),
        Some(b"FitH" | b"FitBH") => dest.get(2),
        Some(b"FitR") => dest.get(5),
        _ => None,
    };
    Some((dest.first()?.id()?, at.and_then(|y| doc.resolve(y).number())))
}

/// The page a bookmark goes to.
pub(crate) fn goes_to(doc: &Doc, dict: &Dict) -> Option<Id> {
    target(doc, dict)
}

/// A place by its name, as the list that says page and view.
pub(crate) fn explicit(doc: &Doc, dest: &Obj) -> Option<Obj> {
    let found = match dest {
        Obj::Array(_) => return Some(dest.clone()),
        Obj::Name(name) => {
            let name = String::from_utf8_lossy(name).into_owned();
            doc.at(&doc.dict_at(&doc.root(), "Dests"), &name)
        }
        other => {
            let tree = doc.dict_at(&doc.dict_at(&doc.root(), "Names"), "Dests");
            named(doc, &tree, other.string()?, 0)?
        }
    };
    match &found {
        Obj::Array(_) => Some(found),
        Obj::Dict(d) => Some(doc.at(d, "D")).filter(|d| d.array().is_some()),
        _ => None,
    }
}

/// An entry of a name tree.
fn named(doc: &Doc, node: &Dict, name: &[u8], depth: usize) -> Option<Obj> {
    if depth > 32 {
        return None;
    }
    if let Some(pairs) = doc.at(node, "Names").array() {
        let at = pairs.iter().step_by(2).position(|k| doc.resolve(k).string() == Some(name));
        return at.and_then(|i| pairs.get(2 * i + 1)).map(|v| doc.resolve(v));
    }
    doc.at(node, "Kids").array()?.iter().find_map(|kid| {
        let kid = doc.resolve(kid).dict().cloned()?;
        let limits = doc.at(&kid, "Limits");
        if let Some([low, high]) = limits.array()
            && let (Some(low), Some(high)) = (doc.resolve(low).string(), doc.resolve(high).string())
            && (name < low || name > high)
        {
            return None;
        }
        named(doc, &kid, name, depth + 1)
    })
}

/// Bookmarks to pages that are gone go with them; one with others under it stays as their heading.
fn prune_outline(doc: &mut Doc, gone: &HashSet<Id>) {
    /// The items that stay on one level; how many show under it.
    fn level(doc: &mut Doc, parent: Id, gone: &HashSet<Id>, seen: &mut HashSet<Id>) -> usize {
        let mut next = doc.get(parent).dict().and_then(|d| d.get("First")).and_then(Obj::id);
        let mut stay: Vec<Id> = Vec::new();
        let mut before = Vec::new();
        while let Some(id) = next.filter(|id| seen.insert(*id)) {
            let dict = doc.get(id).dict().cloned().unwrap_or_default();
            next = dict.get("Next").and_then(Obj::id);
            before.push(id);
            let under = if dict.has("First") { level(doc, id, gone, seen) } else { 0 };
            let dead = target(doc, &dict).is_some_and(|page| gone.contains(&page));
            if dead && under == 0 {
                continue;
            }
            if dead {
                doc.change(id, |d| {
                    d.remove("Dest");
                    d.remove("A");
                });
            }
            stay.push(id);
        }
        if stay.len() != before.len() {
            for (i, &id) in stay.iter().enumerate() {
                doc.change(id, |d| {
                    for (key, near) in [("Prev", i.checked_sub(1)), ("Next", Some(i + 1))] {
                        match near.and_then(|n| stay.get(n)) {
                            Some(&n) => d.set(key, Obj::Ref(n)),
                            None => drop(d.remove(key)),
                        }
                    }
                });
            }
            doc.change(parent, |d| {
                let closed = d.get("Count").and_then(Obj::int).is_some_and(|c| c < 0);
                for (key, id) in [("First", stay.first()), ("Last", stay.last())] {
                    match id {
                        Some(&id) => d.set(key, Obj::Ref(id)),
                        None => drop(d.remove(key)),
                    }
                }
                let count = i64::try_from(stay.len()).unwrap_or(0);
                if count == 0 { drop(d.remove("Count")) } else { d.set("Count", if closed { -count } else { count }) }
            });
        }
        stay.len()
    }
    if let Some(outline) = doc.root().get("Outlines").and_then(Obj::id) {
        level(doc, outline, gone, &mut HashSet::new());
    }
}

/// Turns pages by quarters, clockwise.
pub fn turn(doc: &mut Doc, which: &[usize], quarters: i64) -> bool {
    let pages = doc.pages();
    if which.is_empty() || which.iter().any(|&i| i >= pages.len()) {
        return false;
    }
    let all: HashSet<usize> = which.iter().copied().collect();
    for &i in &all {
        let turns = (i64::from(pages[i].turns) + quarters).rem_euclid(4) * 90;
        doc.change(pages[i].id, |d| d.set("Rotate", turns));
    }
    let mut touched: Vec<u32> = all.iter().filter_map(|&i| u32::try_from(i).ok()).collect();
    touched.sort_unstable();
    doc.commit(touched);
    true
}

/// Puts an empty page before page `at`, as large as the one beside it.
pub fn blank(doc: &mut Doc, at: usize) -> bool {
    let pages = doc.pages();
    let Some(near) = at.checked_sub(1).or(Some(0)).and_then(|i| pages.get(i)) else { return false };
    if at > pages.len() {
        return false;
    }
    let (w, h) = near.size();
    let new = doc.add(Dict::new().with("Type", "Page").with("MediaBox", numbers(&[0.0, 0.0, w, h])).with("Resources", Dict::new()));
    let mut ids: Vec<Id> = pages.iter().map(|p| p.id).collect();
    ids.insert(at, new);
    plant(doc, &ids);
    finish(doc, at, ids.len(), false);
    true
}

/// Puts pages of another document before page `at`, with their marks, links among them, form boxes and layers.
pub fn insert(doc: &mut Doc, from: &Doc, which: &[usize], at: usize) -> bool {
    // Boxes without a look of their own get it from their form, which stays behind.
    let mut dressed = from.root().has("AcroForm").then(|| Doc::open(from.current().as_ref().to_vec(), b"").ok()).flatten();
    if let Some(copy) = &mut dressed {
        crate::form::dress(copy);
    }
    let from = dressed.as_ref().unwrap_or(from);
    let (ours, theirs) = (doc.pages(), from.pages());
    if which.is_empty() || at > ours.len() || which.iter().any(|&i| i >= theirs.len()) {
        return false;
    }
    let nothing = doc.add(Obj::Null);
    let mut copied: HashMap<Id, Id> = HashMap::new();
    // The numbers the pages get are known before their parts are read, so a link from one to another holds.
    let taken: Vec<(Id, Id)> = which.iter().map(|&i| (theirs[i].id, doc.add(Obj::Null))).collect();
    for page in theirs.iter() {
        copied.insert(page.id, nothing);
    }
    for &(old, new) in &taken {
        copied.insert(old, new);
    }
    let boxes: HashSet<Id> = taken.iter().flat_map(|&(old, _)| widgets(from, old)).collect();
    for page in theirs.iter() {
        for widget in widgets(from, page.id) {
            if !boxes.contains(&widget) {
                copied.insert(widget, nothing);
            }
        }
    }
    for &(old, new) in &taken {
        let mut page = on_its_own(from, old);
        for key in ["Parent", "StructParents", "B"] {
            page.remove(key);
        }
        page.set("Annots", annots(from, &page));
        let page = doc.import_with(from, &Obj::Dict(page), &mut copied);
        doc.set(new, page);
    }
    fields(doc, from, &boxes, &mut copied, nothing);
    layers(doc, from, &copied);
    tidy(doc, &copied, nothing);
    doc.free(nothing);
    let mut ids: Vec<Id> = ours.iter().map(|p| p.id).collect();
    ids.splice(at..at, taken.iter().map(|&(_, new)| new));
    plant(doc, &ids);
    finish(doc, at, ids.len(), false);
    true
}

fn widgets(doc: &Doc, page: Id) -> Vec<Id> {
    let dict = doc.get(page).dict().cloned().unwrap_or_default();
    let all = doc.at(&dict, "Annots");
    all.array()
        .unwrap_or_default()
        .iter()
        .filter_map(Obj::id)
        .filter(|&id| doc.get(id).dict().is_some_and(|d| d.is("Subtype", "Widget")))
        .collect()
}

/// The page's marks; a link by a name says its page itself, for the name stays behind.
fn annots(from: &Doc, page: &Dict) -> Vec<Obj> {
    let list = from.at(page, "Annots");
    let mut out = Vec::new();
    for entry in list.array().unwrap_or_default() {
        let object = from.resolve(entry);
        let Some(dict) = object.dict() else { continue };
        if !dict.is("Subtype", "Link") {
            out.push(entry.clone());
            continue;
        }
        let mut link = dict.clone();
        let action = from.dict_at(&link, "A");
        let dest = if link.has("Dest") { from.at(&link, "Dest") } else { from.at(&action, "D") };
        if from.at(&action, "S").name().is_none_or(|s| s == b"GoTo") {
            match explicit(from, &dest) {
                Some(place) => {
                    link.remove("A");
                    link.set("Dest", place);
                }
                None => continue,
            }
        }
        link.remove("StructParent");
        out.push(Obj::Dict(link));
    }
    out
}

/// The fields of the boxes that came over join the form, under names nothing here has.
fn fields(doc: &mut Doc, from: &Doc, boxes: &HashSet<Id>, copied: &mut HashMap<Id, Id>, nothing: Id) {
    if boxes.is_empty() {
        return;
    }
    let mut roots: Vec<Id> = Vec::new();
    for &id in boxes {
        let mut at = id;
        for _ in 0..32 {
            match from.get(at).dict().and_then(|d| d.get("Parent")).and_then(Obj::id) {
                Some(up) => at = up,
                None => break,
            }
        }
        if !roots.contains(&at) {
            roots.push(at);
        }
    }
    roots.sort_unstable();
    let theirs = from.dict_at(&from.root(), "AcroForm");
    let ours = doc.dict_at(&doc.root(), "AcroForm");
    let mut all: Vec<Obj> = doc.at(&ours, "Fields").array().map(<[Obj]>::to_vec).unwrap_or_default();
    let name = |d: &Doc, f: &Obj| d.resolve(f).dict().and_then(|f| d.text_at(f, "T")).unwrap_or_default();
    let mut names: HashSet<String> = all.iter().map(|f| name(doc, f)).collect();
    for root in roots {
        let Obj::Ref(new) = doc.import_with(from, &Obj::Ref(root), copied) else { continue };
        if new == nothing {
            continue;
        }
        cut_kids(doc, new, nothing, 0);
        let own = name(doc, &Obj::Ref(new));
        let mut free = own.clone();
        let mut n = 2;
        while !names.insert(free.clone()) {
            free = format!("{own} {n}");
            n += 1;
        }
        // The letters and their size may come from the other form itself.
        let look: Vec<(&str, Obj)> = ["DA", "Q"].into_iter().filter_map(|k| Some((k, theirs.get(k)?.clone()))).collect();
        doc.change(new, |d| {
            if free != own {
                d.set("T", Obj::text(&free));
            }
            for (key, value) in look {
                if !d.has(key) {
                    d.set(key, value);
                }
            }
        });
        all.push(Obj::Ref(new));
    }
    // Fonts they are written with, where ours has none of that name.
    let mut resources = doc.dict_at(&ours, "DR");
    let mut fonts = doc.dict_at(&resources, "Font");
    for (key, font) in &from.dict_at(&from.dict_at(&theirs, "DR"), "Font").0 {
        if !fonts.0.iter().any(|(k, _)| k == key) {
            let font = doc.import_with(from, font, copied);
            fonts.0.push((key.clone(), font));
        }
    }
    resources.set("Font", fonts);
    let fresh = ours.0.is_empty();
    if fresh {
        let root = doc.root_id();
        let form = doc.add(Dict::new());
        doc.change(root, |d| d.set("AcroForm", Obj::Ref(form)));
    }
    let look = theirs.get("DA").cloned().filter(|_| fresh);
    crate::form::change_form(doc, |d| {
        d.set("Fields", all);
        d.set("DR", resources);
        if let Some(look) = look {
            d.set("DA", look);
        }
    });
}

fn cut_kids(doc: &mut Doc, field: Id, nothing: Id, depth: usize) {
    let dict = doc.get(field).dict().cloned().unwrap_or_default();
    let Some(kids) = doc.at(&dict, "Kids").array().map(<[Obj]>::to_vec) else { return };
    if depth > 32 {
        return;
    }
    let left: Vec<Obj> = kids.iter().filter(|k| k.id() != Some(nothing)).cloned().collect();
    for kid in left.iter().filter_map(Obj::id) {
        cut_kids(doc, kid, nothing, depth + 1);
    }
    if left.len() != kids.len() {
        doc.change(field, |d| d.set("Kids", left));
    }
}

/// Layers that came over are listed here too: one that was off stays off.
fn layers(doc: &mut Doc, from: &Doc, copied: &HashMap<Id, Id>) {
    let theirs = from.dict_at(&from.root(), "OCProperties");
    let over = |list: Obj| -> Vec<Obj> {
        list.array().unwrap_or_default().iter().filter_map(Obj::id).filter_map(|id| copied.get(&id)).map(|&id| Obj::Ref(id)).collect()
    };
    let all = over(from.at(&theirs, "OCGs"));
    if all.is_empty() {
        return;
    }
    let default = from.dict_at(&theirs, "D");
    let mut off = over(from.at(&default, "OFF"));
    if from.at(&default, "BaseState").name().is_some_and(|n| n == b"OFF") {
        let on = over(from.at(&default, "ON"));
        off = all.iter().filter(|l| !on.contains(l)).cloned().collect();
    }
    let root = doc.root_id();
    let mut ours = doc.dict_at(&doc.root(), "OCProperties");
    let mut config = doc.dict_at(&ours, "D");
    let add = |doc: &Doc, dict: &mut Dict, key: &str, more: &[Obj]| {
        let mut list = doc.at(dict, key).array().map(<[Obj]>::to_vec).unwrap_or_default();
        list.extend_from_slice(more);
        dict.set(key, list);
    };
    add(doc, &mut config, "OFF", &off);
    add(doc, &mut config, "Order", &all);
    add(doc, &mut ours, "OCGs", &all);
    ours.set("D", config);
    doc.change(root, |d| d.set("OCProperties", ours));
}

/// What pointed to pages that stayed behind points nowhere.
fn tidy(doc: &mut Doc, copied: &HashMap<Id, Id>, nothing: Id) {
    let lost = HashSet::from([nothing]);
    for &id in copied.values().collect::<HashSet<_>>() {
        let mut object = doc.get(id);
        let mut led = false;
        object.each_ref(&mut |to| led |= *to == nothing);
        if led {
            cut_refs(&mut object, &lost);
            doc.set(id, object);
        }
    }
}

/// Goes over the bytes of a picture inside the contents of a page, whose ID was just read.
pub(crate) fn past_picture(parser: &mut Parser, data: &[u8]) {
    let from = parser.at().min(data.len());
    let end = data[from..].windows(4).position(|w| w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric());
    parser.seek(end.map_or(data.len(), |e| from + e + 3));
}

/// Pages often share one list of all the fonts and pictures of the file: each keeps those it names itself.
fn slim(doc: &mut Doc) {
    let pages = doc.pages();
    for page in pages.iter() {
        let mut dict = on_its_own(doc, page.id);
        if only_named(doc, &mut dict) {
            doc.set(page.id, dict);
        }
    }
    doc.commit(Vec::new());
}

/// Leaves of the fonts and pictures of a page, all its own in `page`, those it names. False when that cannot be told.
pub(crate) fn only_named(doc: &Doc, page: &mut Dict) -> bool {
    let mut resources = doc.dict_at(page, "Resources");
    let objects = doc.dict_at(&resources, "XObject");
    // A form without a list of its own takes from the page's.
    let shares = |o: &Obj| doc.resolve(o).dict().is_some_and(|d| d.is("Subtype", "Form") && !d.has("Resources"));
    if objects.0.iter().any(|(_, o)| shares(o)) {
        return false;
    }
    let data = contents(doc, page);
    let mut named: HashSet<Vec<u8>> = HashSet::new();
    let mut parser = Parser::new(&data);
    while let Some(token) = parser.token() {
        match token {
            Token::Value(Obj::Name(name)) => _ = named.insert(name),
            Token::Op(op) if op == b"ID" => past_picture(&mut parser, &data),
            _ => {}
        }
    }
    for kind in ["Font", "XObject", "ExtGState", "ColorSpace", "Pattern", "Shading", "Properties"] {
        if resources.has(kind) {
            let mut list = doc.dict_at(&resources, kind);
            // A colour space can stand in for one that is not named: those stay.
            list.0.retain(|(name, _)| named.contains(name) || name.starts_with(b"Default"));
            resources.set(kind, list);
        }
    }
    page.set("Resources", resources);
    true
}

/// These pages as a file of their own; the document stays as it is.
///
/// # Errors
/// What libqpdf says of a file that cannot be read or written.
pub fn own_file(doc: &Doc, which: &[usize]) -> Result<Vec<u8>, Error> {
    let mut part = Doc::open(doc.current().as_ref().to_vec(), b"")?;
    arrange(&mut part, which);
    slim(&mut part);
    part.save_whole(&Write::default())
}

/// Cuts pages to `area` of what they show, as fractions of their sides from the top left; the rest stays in the file.
pub fn crop(doc: &mut Doc, which: &[usize], area: [f64; 4]) -> bool {
    let pages = doc.pages();
    let [x0, y0, x1, y1] = area;
    if which.iter().any(|&i| i >= pages.len()) || !(0.0..1.0).contains(&x0) || !(0.0..1.0).contains(&y0) || x1 > 1.0 || y1 > 1.0 || x1 - x0 < 0.02 || y1 - y0 < 0.02 {
        return false;
    }
    let mut touched = Vec::new();
    for &i in which {
        let (w, h) = pages[i].size();
        doc.change(pages[i].id, |d| d.set("CropBox", numbers(&pages[i].rect_to_page([x0 * w, y0 * h, x1 * w, y1 * h]))));
        touched.extend(u32::try_from(i));
    }
    doc.commit(touched);
    true
}

/// The page shows all it has again.
pub fn uncrop(doc: &mut Doc, which: &[usize]) -> bool {
    let pages = doc.pages();
    let mut touched = Vec::new();
    for &i in which.iter().filter(|&&i| i < pages.len()) {
        let page = on_its_own(doc, pages[i].id);
        let Some(media) = page.get("MediaBox").cloned() else { continue };
        doc.change(pages[i].id, |d| d.set("CropBox", media));
        touched.extend(u32::try_from(i));
    }
    doc.commit(touched)
}
