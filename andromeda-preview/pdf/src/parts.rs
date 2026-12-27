//! Where a document is cut so that each file is small enough to send.

use crate::doc::Doc;
use crate::object::{Dict, Id, Obj};
use crate::pages::{on_its_own, only_named, own_file};
use std::collections::{HashMap, HashSet};

/// One of the files: its first page, how many, and how large it gets.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Part {
    pub first: usize,
    pub count: usize,
    pub bytes: usize,
}

/// The pages in order in as few files as possible of at most `limit` bytes. A page that is larger by itself gets a file
/// of its own.
#[must_use]
pub fn by_size(doc: &Doc, limit: usize) -> Vec<Part> {
    let count = doc.pages().len();
    let mut weights = Weights { doc, known: HashMap::new() };
    let mut out = Vec::new();
    // What a real file has over what its pages weigh, learned from the last one.
    let mut rate = 1.0;
    let mut first = 0;
    while first < count {
        let mut many = weights.fit(first, count, scaled(limit, rate));
        let size = |many: usize| own_file(doc, &(first..first + many).collect::<Vec<_>>()).ok().map(|b| b.len());
        let mut bytes = size(many);
        // It can only be known once it is written: a page less until it fits, or one more while that does.
        while many > 1 && bytes.is_none_or(|b| b > limit) {
            let over = bytes.map_or(1.5, |b| ratio(b, limit));
            rate = rate / over * 0.99;
            many = weights.fit(first, count, scaled(limit, rate)).min(many - 1);
            bytes = size(many);
        }
        while let Some(now) = bytes.filter(|b| first + many < count && *b < limit) {
            let next = weights.of(first, many + 1) - weights.of(first, many);
            // Not worth another try when it would clearly be too much.
            if ratio(now + next, limit) > 1.05 {
                break;
            }
            let Some(more) = size(many + 1).filter(|b| *b <= limit) else { break };
            many += 1;
            bytes = Some(more);
        }
        out.push(Part { first, count: many, bytes: bytes.unwrap_or(0) });
        first += many;
    }
    out
}

#[allow(clippy::cast_precision_loss, clippy::cast_possible_truncation, clippy::cast_sign_loss)]
fn scaled(limit: usize, rate: f64) -> usize {
    (limit as f64 * rate) as usize
}

#[allow(clippy::cast_precision_loss)]
fn ratio(bytes: usize, limit: usize) -> f64 {
    bytes as f64 / limit.max(1) as f64
}

struct Weights<'a> {
    doc: &'a Doc,
    /// What each page takes along, with the bytes of each.
    known: HashMap<usize, Vec<(Id, usize)>>,
}

impl Weights<'_> {
    /// How many pages from `first` on weigh no more than `most` together, one at least.
    fn fit(&mut self, first: usize, count: usize, most: usize) -> usize {
        let mut seen = HashSet::new();
        let mut all = 0;
        for i in first..count {
            all += self.page(i).iter().filter(|(id, _)| seen.insert(*id)).map(|(_, bytes)| bytes).sum::<usize>();
            if all > most && i > first {
                return i - first;
            }
        }
        count - first
    }

    fn of(&mut self, first: usize, count: usize) -> usize {
        let mut seen = HashSet::new();
        (first..first + count).map(|i| self.page(i).iter().filter(|(id, _)| seen.insert(*id)).map(|(_, bytes)| bytes).sum::<usize>()).sum()
    }

    fn page(&mut self, index: usize) -> &[(Id, usize)] {
        let doc = self.doc;
        self.known.entry(index).or_insert_with(|| weigh(doc, index))
    }
}

fn weigh(doc: &Doc, index: usize) -> Vec<(Id, usize)> {
    let pages = doc.pages();
    let ends: HashSet<Id> = pages.iter().map(|p| p.id).collect();
    let mut dict = on_its_own(doc, pages[index].id);
    only_named(doc, &mut dict);
    for key in ["Parent", "B", "StructParents"] {
        dict.remove(key);
    }
    let mut out = vec![(pages[index].id, 200)];
    let mut seen = HashSet::new();
    let mut waiting = Vec::new();
    Obj::Dict(dict).each_ref(&mut |id| waiting.push(*id));
    while let Some(id) = waiting.pop() {
        if ends.contains(&id) || !seen.insert(id) {
            continue;
        }
        let mut object = doc.get(id);
        let bytes = match &object {
            Obj::Stream(s) => 100 + s.data.as_ref().map_or_else(|| doc.data(id, crate::qpdf::Decode::None).map_or(0, |d| d.len()), |d| d.len()),
            _ => 30,
        };
        out.push((id, bytes));
        // A field knows the ones over it, a mark its page and the tags: no way to the rest of the document.
        if let Some(dict) = object.dict_mut() {
            up(dict);
        }
        object.each_ref(&mut |id| waiting.push(*id));
    }
    out
}

fn up(dict: &mut Dict) {
    for key in ["Parent", "P", "StructParent", "Dest", "A"] {
        dict.remove(key);
    }
}
