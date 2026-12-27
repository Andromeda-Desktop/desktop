//! Links on a page: what they cover and where they go, new ones, and changes to those that are there.

use crate::doc::{Doc, Page};
use crate::marks::{change_list, find, now, settle_list};
use crate::object::{Dict, Id, Obj, numbers};
use crate::outline::place;
use crate::pages::goes_to;
use std::collections::HashSet;
use std::fmt::Write;

/// The longest address that is kept.
const LONGEST: usize = 8000;
/// What the names of links made here begin with: the parts of one, a line of text each, share the rest up to a dash.
const OURS: &str = "andromeda-link-";

#[derive(Clone, Debug, PartialEq)]
pub enum Goes {
    /// A page of this document, and how far down it.
    Page(usize, Option<f64>),
    Address(String),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Link {
    pub id: u32,
    /// From the top left of the page as it shows.
    pub area: [f64; 4],
    pub goes: Goes,
}

/// The links of page `index` that go somewhere a person can be taken to.
#[must_use]
pub fn list(doc: &Doc, index: usize) -> Vec<Link> {
    let pages = doc.pages();
    let Some(page) = pages.get(index) else { return Vec::new() };
    let mut out = Vec::new();
    let object = doc.get(page.id);
    let all = object.dict().map(|d| doc.at(d, "Annots"));
    for entry in all.as_ref().and_then(Obj::array).unwrap_or_default() {
        let link = doc.resolve(entry);
        let Some(dict) = link.dict().filter(|d| doc.at(d, "Subtype").name() == Some(b"Link")) else { continue };
        let rect = doc.numbers_at(dict, "Rect");
        let (Ok(rect), Some(goes)) = (<[f64; 4]>::try_from(rect), leads(doc, &pages, dict)) else { continue };
        let id = entry.id().map_or(0, |id| id.0);
        out.push(Link { id, area: page.rect_to_shown(rect), goes });
    }
    out
}

fn leads(doc: &Doc, pages: &[Page], dict: &Dict) -> Option<Goes> {
    if let Some(id) = goes_to(doc, dict) {
        let to = pages.iter().position(|p| p.id == id)?;
        return Some(Goes::Page(to, crate::outline::from_top(doc, dict, &pages[to])));
    }
    let action = doc.dict_at(dict, "A");
    if doc.at(&action, "S").name() != Some(b"URI") {
        return None;
    }
    let address = doc.text_at(&action, "URI")?;
    let base = doc.text_at(&doc.dict_at(&doc.root(), "URI"), "Base").unwrap_or_default();
    // An address with no scheme stands on the one that the document gives for all.
    let whole = address.split(['/', '?', '#']).next().is_some_and(|s| s.contains(':'));
    Some(Goes::Address(if whole || base.is_empty() { address } else { format!("{base}{address}") }))
}

fn point(doc: &Doc, dict: &mut Dict, goes: &Goes) -> bool {
    let to = match goes {
        Goes::Page(page, down) => {
            let pages = doc.pages();
            if *page >= pages.len() {
                return false;
            }
            Some(place(&pages, (*page, *down)))
        }
        Goes::Address(address) => {
            if address.is_empty() || address.len() > LONGEST || address.chars().any(char::is_control) {
                return false;
            }
            None
        }
    };
    for key in ["A", "Dest", "PA", "AA"] {
        dict.remove(key);
    }
    match (to, goes) {
        (Some(to), _) => dict.set("Dest", to),
        (None, Goes::Address(address)) => dict.set("A", Dict::new().with("S", "URI").with("URI", Obj::Str(escaped(address).into_bytes()))),
        (None, Goes::Page(..)) => return false,
    }
    true
}

/// An address is written in ASCII: every other letter as its bytes in UTF-8.
fn escaped(address: &str) -> String {
    let mut out = String::new();
    for c in address.trim().chars() {
        if c.is_ascii_graphic() {
            out.push(c);
        } else {
            let mut bytes = [0; 4];
            for b in c.encode_utf8(&mut bytes).bytes() {
                let _ = write!(out, "%{b:02X}");
            }
        }
    }
    out
}

/// Makes a link of these areas, all of them parts of one. The id of the first; none when there is no such place.
pub fn add(doc: &mut Doc, index: u32, areas: &[[f64; 4]], goes: &Goes) -> Option<u32> {
    let page = *doc.pages().get(index as usize)?;
    let whole = page.size();
    let areas: Vec<[f64; 4]> = areas
        .iter()
        .map(|a| [a[0].max(0.0), a[1].max(0.0), a[2].min(whole.0), a[3].min(whole.1)])
        .filter(|a| a[2] - a[0] >= 1.0 && a[3] - a[1] >= 1.0)
        .collect();
    if areas.is_empty() {
        return None;
    }
    let mut like = Dict::new().with("Type", "Annot").with("Subtype", "Link").with("F", 4).with("P", Obj::Ref(page.id)).with("M", now()).with("Border", numbers(&[0.0; 3]));
    if !point(doc, &mut like, goes) {
        return None;
    }
    settle_list(doc, page.id);
    let taken: HashSet<String> = names(doc, page.id).into_iter().filter_map(|(_, name)| group(&name).map(str::to_owned)).collect();
    let name = (1..).map(|n: u32| format!("{OURS}{n}")).find(|n| !taken.contains(n))?;
    let ids: Vec<_> = areas
        .iter()
        .enumerate()
        .map(|(i, area)| doc.add(like.clone().with("Rect", numbers(&page.rect_to_page(*area))).with("NM", Obj::text(&format!("{name}-{i}")))))
        .collect();
    change_list(doc, page.id, |all| all.extend(ids.iter().map(|id| Obj::Ref(*id))));
    doc.commit(vec![index]);
    ids.first().map(|id| id.0)
}

/// The links of a page with their names.
fn names(doc: &Doc, page: Id) -> Vec<(Id, String)> {
    let object = doc.get(page);
    let all = object.dict().map(|d| doc.at(d, "Annots"));
    all.as_ref()
        .and_then(Obj::array)
        .unwrap_or_default()
        .iter()
        .filter_map(Obj::id)
        .filter_map(|id| {
            let link = doc.get(id);
            let dict = link.dict().filter(|d| doc.at(d, "Subtype").name() == Some(b"Link"))?;
            Some((id, doc.text_at(dict, "NM").unwrap_or_default()))
        })
        .collect()
}

fn group(name: &str) -> Option<&str> {
    name.strip_prefix(OURS)?;
    name.rsplit_once('-').map(|(group, _)| group)
}

/// The link `id` with the other parts of it, and its page.
fn parts(doc: &Doc, id: u32) -> Option<(u32, Page, Vec<Id>)> {
    let (index, page, id) = find(doc, id)?;
    let all = names(doc, page.id);
    let (_, name) = all.iter().find(|(i, _)| *i == id)?;
    let mine = group(name).map(str::to_owned);
    let same = all.iter().filter(|(i, n)| *i == id || (mine.is_some() && group(n) == mine.as_deref())).map(|(i, _)| *i).collect();
    Some((index, page, same))
}

/// Points a link somewhere else. Its page; none when there is no such link or place.
pub fn change(doc: &mut Doc, id: u32, goes: &Goes) -> Option<u32> {
    let (index, _, ids) = parts(doc, id)?;
    if !point(doc, &mut Dict::new(), goes) {
        return None;
    }
    for id in ids {
        let Some(mut dict) = doc.get(id).dict().cloned() else { continue };
        point(doc, &mut dict, goes);
        doc.change(id, |d| *d = dict);
    }
    doc.commit(vec![index]);
    Some(index)
}

/// Takes a link off its page. What it lay on stays.
pub fn remove(doc: &mut Doc, id: u32) -> Option<u32> {
    let (index, page, ids) = parts(doc, id)?;
    change_list(doc, page.id, |all| all.retain(|o| o.id().is_none_or(|i| !ids.contains(&i))));
    for id in ids {
        doc.free(id);
    }
    doc.commit(vec![index]);
    Some(index)
}
