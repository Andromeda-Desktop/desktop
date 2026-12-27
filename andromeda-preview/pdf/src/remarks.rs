//! What people say to each other on a document: its marks with their words, the answers to them, and which of them are
//! done. An answer is a mark that names the one it answers (IRT), as in other programs; so is a word on how it stands.

use crate::doc::Doc;
use crate::marks::{Kind, answers, change_list, find, kind_of, list, now, settle_list};
use crate::object::{Dict, Id, Obj, numbers};
use crate::seal::date;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Answer {
    pub id: u32,
    pub author: String,
    pub text: String,
    /// Seconds since 1970; none when the file does not say.
    pub time: Option<i64>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Remark {
    pub id: u32,
    pub page: u32,
    pub kind: Kind,
    /// As the page shows.
    pub area: [f64; 4],
    pub rgb: u32,
    pub author: String,
    pub text: String,
    pub time: Option<i64>,
    /// The lines of words it stands on.
    pub lines: Vec<[f64; 4]>,
    pub done: bool,
    pub answers: Vec<Answer>,
}

const MOST: usize = 20_000;
/// So deep may answers stand under answers in a file.
const DEEP: usize = 64;

fn answer(doc: &Doc, id: Id, dict: &Dict) -> Answer {
    let time = |key: &str| doc.text_at(dict, key).as_deref().and_then(date);
    Answer {
        id: id.0,
        author: doc.text_at(dict, "T").unwrap_or_default(),
        text: doc.text_at(dict, "Contents").unwrap_or_default(),
        time: time("CreationDate").or_else(|| time("M")),
    }
}

/// What a mark says about how the one it answers stands: done or not; none when it is an answer in words.
fn stands(doc: &Doc, dict: &Dict) -> Option<bool> {
    let state = doc.text_at(dict, "State").or_else(|| doc.at(dict, "State").name().map(|n| String::from_utf8_lossy(n).into_owned()))?;
    Some(matches!(state.as_str(), "Completed" | "Accepted" | "Rejected" | "Cancelled" | "Marked"))
}

/// The marks of a page with what they name, in the page's order.
fn on_page(doc: &Doc, page: Id) -> Vec<(Id, Dict)> {
    let object = doc.get(page);
    let Some(dict) = object.dict() else { return Vec::new() };
    doc.at(dict, "Annots").array().unwrap_or_default().iter().filter_map(Obj::id).filter_map(|id| Some((id, doc.get(id).dict()?.clone()))).collect()
}

/// The mark at the start of what `id` answers.
fn first(all: &[(Id, Dict)], mut id: Id) -> Id {
    for _ in 0..DEEP {
        match all.iter().find(|a| a.0 == id).filter(|a| answers(&a.1)).and_then(|a| a.1.get("IRT").and_then(Obj::id)) {
            Some(up) if up != id => id = up,
            _ => break,
        }
    }
    id
}

/// Every mark of the document that says something, or could: page by page, and on each from top to bottom.
pub fn remarks(doc: &mut Doc) -> Vec<Remark> {
    let mut out: Vec<Remark> = Vec::new();
    let pages = doc.pages();
    for (index, page) in (0u32..).zip(pages.iter()) {
        if doc.get(page.id).dict().is_none_or(|d| d.get("Annots").is_none()) {
            continue;
        }
        let marks = list(doc, index);
        if marks.is_empty() {
            continue;
        }
        let all = on_page(doc, page.id);
        let start = out.len();
        for mark in marks {
            let Some((id, dict)) = all.iter().find(|a| a.0.0 == mark.id) else { continue };
            // A part of another mark: the line through words that a sign beside them replaces.
            if dict.is("RT", "Group") && dict.get("IRT").is_some() {
                continue;
            }
            let said = answer(doc, *id, dict);
            // Words typed into the page and a signature are part of what it says, and not about it.
            if dict.is("IT", "FreeTextTypeWriter") || (mark.kind == Kind::Stamp && said.text.is_empty()) {
                continue;
            }
            let lines = if mark.kind.on_words() {
                doc.numbers_at(dict, "QuadPoints").chunks_exact(8).map(|q| {
                    let (x, y): (Vec<f64>, Vec<f64>) = q.chunks_exact(2).map(|p| page.to_shown(p[0], p[1])).unzip();
                    let least = |v: &[f64]| v.iter().copied().fold(f64::MAX, f64::min);
                    let most = |v: &[f64]| v.iter().copied().fold(f64::MIN, f64::max);
                    [least(&x), least(&y), most(&x), most(&y)]
                }).collect()
            } else {
                Vec::new()
            };
            out.push(Remark {
                id: mark.id, page: index, kind: mark.kind, area: mark.area, rgb: mark.rgb, author: said.author, text: said.text,
                time: said.time, lines, done: false, answers: Vec::new(),
            });
        }
        for (id, dict) in all.iter().filter(|a| answers(&a.1)) {
            let of = first(&all, *id);
            let Some(remark) = out[start..].iter_mut().find(|r| r.id == of.0) else { continue };
            match stands(doc, dict) {
                Some(done) => remark.done = done,
                None if kind_of(doc, dict).is_some() => remark.answers.push(answer(doc, *id, dict)),
                None => {}
            }
        }
        for r in &mut out[start..] {
            r.answers.sort_by_key(|a| a.time);
        }
        out[start..].sort_by(|a, b| a.area[1].total_cmp(&b.area[1]).then(a.area[0].total_cmp(&b.area[0])));
        if out.len() > MOST {
            out.truncate(MOST);
            break;
        }
    }
    out
}

/// A mark without a place of its own, that answers `to`.
fn beside(doc: &mut Doc, id: u32, author: &str, hidden: bool) -> Option<(u32, Id, Dict)> {
    let (index, page, at) = find(doc, id)?;
    settle_list(doc, page.id);
    let to = first(&on_page(doc, page.id), at);
    let object = doc.get(to);
    let rect = doc.numbers_at(object.dict()?, "Rect");
    // Printed with the mark, always the same size and upright; and with a look of nothing, so that programs which do not
    // know answers draw no second icon.
    let flags = 4 | 8 | 16 | if hidden { 2 } else { 0 };
    let look = doc.add_stream(Dict::new().with("Type", "XObject").with("Subtype", "Form").with("BBox", numbers(&[0.0, 0.0, 1.0, 1.0])), Vec::new());
    let mut dict = Dict::new()
        .with("Type", "Annot")
        .with("Subtype", "Text")
        .with("Name", "Comment")
        .with("F", flags)
        .with("P", page.id)
        .with("Rect", numbers(&rect))
        .with("M", now())
        .with("CreationDate", now())
        .with("IRT", to)
        .with("AP", Dict::new().with("N", look));
    if !author.is_empty() {
        dict.set("T", Obj::text(author));
    }
    Some((index, page.id, dict))
}

/// Answers a mark. Returns its page and the answer's id. The first words on a mark that nobody said anything about are the
/// mark's own, unless it is someone else's.
pub fn reply(doc: &mut Doc, id: u32, author: &str, text: &str) -> Option<(u32, u32)> {
    let (index, page, at) = find(doc, id)?;
    let all = on_page(doc, page.id);
    let said = all.iter().find(|a| a.0 == at).map(|(at, d)| answer(doc, *at, d))?;
    let silent = said.text.trim().is_empty()
        && (said.author.is_empty() || said.author == author)
        && !all.iter().any(|(id, d)| answers(d) && stands(doc, d).is_none() && (*id == at || first(&all, *id) == at));
    if silent {
        doc.change(at, |d| {
            d.set("Contents", Obj::text(text));
            d.set("M", now());
            d.remove("RC");
            if !author.is_empty() {
                d.set("T", Obj::text(author));
            }
        });
        doc.commit(vec![index]);
        return Some((index, id));
    }
    let (index, page, dict) = beside(doc, id, author, false)?;
    let new = doc.add(dict.with("RT", "R").with("Contents", Obj::text(text)));
    change_list(doc, page, |list| list.push(Obj::Ref(new)));
    doc.commit(vec![index]);
    Some((index, new.0))
}

/// Says that a mark is done, or that it is not after all. Returns its page.
pub fn finish(doc: &mut Doc, id: u32, author: &str, done: bool) -> Option<u32> {
    let (index, page, dict) = beside(doc, id, author, true)?;
    let to = dict.get("IRT").and_then(Obj::id)?;
    // What the same person said about it before does not count any more.
    let all = on_page(doc, page);
    let old: Vec<Id> = all.iter().filter(|(at, d)| {
        answers(d) && first(&all, *at) == to && stands(doc, d).is_some() && doc.text_at(d, "T").unwrap_or_default() == author
    }).map(|a| a.0).collect();
    let still = all.iter().filter(|(at, d)| answers(d) && !old.contains(at) && first(&all, *at) == to).filter_map(|a| stands(doc, &a.1)).next_back().unwrap_or(false);
    change_list(doc, page, |list| list.retain(|v| v.id().is_none_or(|v| !old.contains(&v))));
    for id in old {
        doc.free(id);
    }
    if still != done {
        let state = if done { "Completed" } else { "None" };
        let new = doc.add(dict.with("StateModel", Obj::text("Review")).with("State", Obj::text(state)).with("Contents", Obj::text(state)));
        change_list(doc, page, |list| list.push(Obj::Ref(new)));
    }
    doc.commit(vec![index]);
    Some(index)
}
