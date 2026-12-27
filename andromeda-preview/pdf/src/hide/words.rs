//! The same words elsewhere in the file: over the page, in its tags, its bookmarks and its forms.

use super::Area;
use super::follow::{Out, SPOKEN, Shift, meet, on, round};
use super::line::Line;
use crate::doc::{Doc, Page};
use crate::legacy;
use crate::object::{Dict, Id, Obj, Parser, Token, decode_text, numbers};
use crate::placed::{contents, inherited};
use crate::qpdf::Decode;
use crate::spell::likes;
use std::collections::{BTreeSet, HashSet};

/// What stands for a word that went, where the file says it in letters.
const HIDDEN: &str = "\u{2588}\u{2588}\u{2588}";

/// What letters say, a word group for each line they stand on.
pub(super) fn said(doc: &Doc, out: &Out, lines: &[Line], letters: &[usize]) -> Vec<String> {
    let wanted: HashSet<usize> = letters.iter().copied().collect();
    let mut all = Vec::new();
    let mut say = |some: &[usize]| {
        let mut text = String::new();
        let mut old = String::new();
        let mut keys = None;
        let mut last: Option<usize> = None;
        for (n, &i) in some.iter().enumerate() {
            let g = &out.glyphs[i];
            // One that is drawn twice to look bold is said once.
            let again = |o: &&usize| {
                let o = &out.glyphs[**o];
                o.code == g.code && o.font == g.font && (o.at[4] - g.at[4]).hypot(o.at[5] - g.at[5]) < 0.12 * g.at[2].hypot(g.at[3]) * g.tall.abs()
            };
            if some[..n].iter().rev().take(80).any(|o| again(&o)) {
                continue;
            }
            if let Some(last) = last.replace(i) {
                let before = &out.glyphs[last];
                let (x, y) = on(before.at, (before.wide, 0.0));
                if (g.at[4] - x).hypot(g.at[5] - y) > 0.18 * g.at[2].hypot(g.at[3]) * g.tall.abs() && (g.at[4] - before.at[4]).abs() > 0.01 {
                    text.push(' ');
                    old.push(' ');
                }
            }
            let one = out.fonts[g.font].says(g.code).unwrap_or_default();
            text.push_str(one);
            old.push_str(one);
            keys = keys.or_else(|| out.font_ids[g.font].and_then(|id| doc.old_font(id)));
        }
        if let Some(keys) = keys {
            all.push(legacy::read(&old, keys));
        }
        all.push(text);
    };
    let mut told: HashSet<usize> = HashSet::new();
    for line in lines {
        let some: Vec<usize> = line.all.iter().copied().filter(|i| wanted.contains(i)).collect();
        if !some.is_empty() {
            say(&some);
            told.extend(some);
        }
    }
    let rest: Vec<usize> = letters.iter().copied().filter(|i| !told.contains(i)).collect();
    if !rest.is_empty() {
        say(&rest);
    }
    all.into_iter().map(|t| t.split_whitespace().collect::<Vec<_>>().join(" ")).filter(|t| !t.is_empty()).collect()
}

fn area(doc: &Doc, dict: &Dict) -> Option<[f64; 4]> {
    let r = <[f64; 4]>::try_from(doc.numbers_at(dict, "Rect")).ok()?;
    Some([r[0].min(r[2]), r[1].min(r[3]), r[0].max(r[2]), r[1].max(r[3])])
}

/// Where the boxes of a form are on a page.
pub(super) fn fields(doc: &Doc, page: Id) -> Vec<[f64; 4]> {
    let marks = doc.get(page).dict().map(|d| doc.at(d, "Annots")).unwrap_or_default();
    let all = marks.array().unwrap_or_default().iter().map(|m| doc.resolve(m));
    all.filter_map(|m| m.dict().filter(|d| d.is("Subtype", "Widget")).and_then(|d| area(doc, d))).collect()
}

/// Fields and typed words that say what stands in an area: they say it without that from now on. Which areas had one.
pub(super) fn in_marks(doc: &mut Doc, page: Page, areas: &[Area], done: &mut HashSet<u32>, words: &mut Vec<String>) -> Vec<bool> {
    let mut out = vec![false; areas.len()];
    let has = |doc: &Doc| doc.get(page.id).dict().is_some_and(|d| d.has("Annots"));
    if !areas.iter().any(|a| a.words) || !has(doc) {
        return out;
    }
    let shown = crate::letters::letters(doc, &page);
    for (area, told) in areas.iter().zip(&mut out).filter(|(a, _)| a.words) {
        let mut text = String::new();
        let mut rgb = None;
        for l in &shown.all {
            let (x, y) = (l.x + l.dx / 2.0, l.y - l.size * 0.3);
            if x > area.rect[0] && x < area.rect[2] && y > area.rect[1] && y < area.rect[3] {
                text.push_str(shown.says(l));
                rgb = rgb.or(Some(l.rgb));
            }
        }
        let text = [text.trim().to_owned()];
        if text[0].is_empty() {
            continue;
        }
        let place = page.rect_to_page(area.rect);
        let object = doc.get(page.id);
        let marks = object.dict().map(|d| doc.at(d, "Annots")).unwrap_or_default();
        for id in marks.array().unwrap_or_default().iter().filter_map(Obj::id) {
            let mark = doc.get(id);
            let Some(mark) = mark.dict().filter(|m| self::area(doc, m).is_some_and(|a| meet(a, place))) else { continue };
            let new = if mark.is("Subtype", "Widget") {
                let value = crate::form::fields(doc).into_iter().find(|f| f.id == id.0 && f.kind == crate::form::Kind::Text).map(|f| f.value);
                value.and_then(|v| cut(&v, &text[0])).filter(|v| crate::form::put(doc, id.0, v).is_ok()).map(|_| id.0)
            } else if mark.is("Subtype", "FreeText") {
                let value = doc.text_at(mark, "Contents");
                let look = crate::marks::typed(doc, id.0).map(|(kind, _)| crate::near::Type { rgb: rgb.unwrap_or(kind.rgb), ..kind });
                value.and_then(|v| cut(&v, &text[0])).and_then(|v| crate::marks::say(doc, id.0, &v, look.as_ref()).ok()).map(|(_, id)| id)
            } else {
                None
            };
            if let Some(new) = new {
                done.insert(new);
                *told = true;
                words.push(text[0].clone());
            }
        }
    }
    out
}

/// `text` with another in the place of `word`.
fn cut(text: &str, word: &str) -> Option<String> {
    text.contains(word).then(|| text.replace(word, HIDDEN))
}

/// Takes the marks, links and fields off that lie over what is hidden, and moves those over a line that was set again.
pub(super) fn marks(doc: &mut Doc, page: Id, places: &[[f64; 4]], shifts: &[Shift], rewritten: &HashSet<u32>) {
    let object = doc.get(page);
    let Some(dict) = object.dict() else { return };
    let Some(all) = doc.at(dict, "Annots").array().map(<[Obj]>::to_vec) else { return };
    let mut left = Vec::with_capacity(all.len());
    for one in all {
        let mark = doc.resolve(&one);
        let Some(mut mark) = mark.dict().cloned() else { continue };
        let Some(area) = area(doc, &mark) else {
            left.push(one);
            continue;
        };
        // An edge that only touches is not over it.
        let inner = |p: &[f64; 4]| {
            let (x, y) = ((p[2] - p[0]) * 0.1, (p[3] - p[1]) * 0.25);
            [p[0] + x, p[1] + y, p[2] - x, p[3] - y]
        };
        // A mark on some words has a place for each line of them.
        let quads = doc.numbers_at(&mark, "QuadPoints");
        let parts: Vec<[f64; 4]> = quads.as_chunks::<8>().0.iter().map(|q| round(q.as_chunks::<2>().0.iter().map(|p| (p[0], p[1])))).collect();
        let over = if one.id().is_some_and(|id| rewritten.contains(&id.0)) {
            false
        } else if mark.is("Subtype", "Link") {
            // It leads somewhere from the other words too.
            places.iter().any(|p| super::shape::covers(*p, area))
        } else if parts.is_empty() {
            places.iter().any(|p| meet(inner(p), area))
        } else {
            places.iter().any(|p| parts.iter().any(|q| meet(inner(p), *q)))
        };
        if over {
            if mark.is("Subtype", "Widget") {
                emptied(doc, &mark, one.id());
            }
            // The note that belongs to it goes too.
            if let Some(note) = mark.get("Popup").and_then(Obj::id) {
                doc.free(note);
            }
            if let Some(id) = one.id() {
                doc.free(id);
            }
            continue;
        }
        let high = shifts.iter().find(|s| {
            let (x, y) = ((area[0] + area[2]) / 2.0, (area[1] + area[3]) / 2.0);
            s.inside((x, y), 0.0) && (area[3] - area[1]).min(area[2] - area[0]) < s.high() * 1.8
        });
        if let Some(shift) = high.filter(|_| !mark.is("Subtype", "Widget")) {
            let moved = |r: [f64; 4]| round([(r[0], r[1]), (r[2], r[1]), (r[0], r[3]), (r[2], r[3])].into_iter().map(|p| shift.moved(p)));
            mark.set("Rect", numbers(&moved(area)));
            if !quads.is_empty() {
                let points: Vec<f64> = quads.as_chunks::<2>().0.iter().flat_map(|p| <[f64; 2]>::from(shift.moved((p[0], p[1])))).collect();
                mark.set("QuadPoints", numbers(&points));
            }
            if let Some(id) = one.id() {
                doc.set(id, mark);
            } else {
                left.push(Obj::Dict(mark));
                continue;
            }
        }
        left.push(one);
    }
    let list = Obj::Array(left.into_iter().filter(|o| o.id().is_none_or(|id| !doc.get(id).is_null())).collect());
    doc.change(page, |d| d.set("Annots", list));
}

/// A field that says something hidden says nothing now, wherever it shows.
fn emptied(doc: &mut Doc, widget: &Dict, id: Option<Id>) {
    const SAID: [&str; 6] = ["V", "DV", "RV", "AP", "TU", "Opt"];
    let mut up = widget.get("Parent").and_then(Obj::id);
    let mut last = id;
    // The field itself is the lowest one with a name; those above only group.
    if !widget.has("T")
        && let Some(field) = up
    {
        last = Some(field);
        for kid in doc.at(doc.get(field).dict().unwrap_or(&Dict::new()), "Kids").array().unwrap_or_default().iter().filter_map(Obj::id) {
            doc.change(kid, |d| SAID.iter().for_each(|k| drop(d.remove(k))));
        }
        up = doc.get(field).dict().and_then(|d| d.get("Parent")).and_then(Obj::id);
    }
    if let Some(id) = last {
        doc.change(id, |d| SAID.iter().for_each(|k| drop(d.remove(k))));
    }
    for _ in 0..32 {
        let Some(id) = up else { break };
        doc.change(id, |d| ["V", "DV", "RV"].iter().for_each(|k| drop(d.remove(k))));
        up = doc.get(id).dict().and_then(|d| d.get("Parent")).and_then(Obj::id);
    }
    // The other form some files carry holds the same values.
    crate::form::change_form(doc, |d| drop(d.remove("XFA")));
}

/// The page's structure says its words again for programs that read aloud: not for the parts that lost some.
pub(super) fn untold(doc: &mut Doc, page: Id, tags: &BTreeSet<i64>) {
    if tags.is_empty() {
        return;
    }
    let mut silent: HashSet<Id> = HashSet::new();
    for id in doc.reachable() {
        let object = doc.get(id);
        let Some(dict) = object.dict().filter(|d| d.has("S") && d.has("K") && d.has("P")) else { continue };
        let on_page = |d: &Dict| d.get("Pg").and_then(Obj::id).map(|p| p == page);
        let mine = on_page(dict);
        let kids = doc.at(dict, "K");
        let one = |k: &Obj| match k {
            Obj::Int(n) => mine != Some(false) && tags.contains(n),
            other => doc.resolve(other).dict().is_some_and(|d| {
                on_page(d).or(mine) != Some(false) && doc.at(d, "MCID").int().is_some_and(|n| tags.contains(&n))
            }),
        };
        if kids.array().map_or_else(|| one(&kids), |all| all.iter().any(one)) {
            // And for all it is a part of.
            let mut now = Some(id);
            while let Some(id) = now.filter(|id| silent.insert(*id)) {
                now = doc.get(id).dict().and_then(|d| d.get("P")).and_then(Obj::id);
            }
        }
    }
    for id in silent {
        doc.change(id, |d| SPOKEN.iter().for_each(|k| drop(d.remove(k))));
    }
}

/// Letters and digits in lower case, one space between words.
fn plain(text: &str) -> String {
    low(&text.split_whitespace().collect::<Vec<_>>().join(" "))
}

/// Words long enough that the same letters elsewhere are the same words.
#[must_use]
pub fn telling(words: &[String]) -> Vec<String> {
    words
        .iter()
        .map(|w| plain(w).trim_matches(|c: char| !c.is_alphanumeric()).to_owned())
        .filter(|w| w.chars().filter(|c| c.is_alphanumeric()).count() >= if w.chars().any(char::is_alphabetic) { 3 } else { 5 })
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect()
}

/// Small letters, and one kind of digits.
fn low(text: &str) -> String {
    let digit = |c: char| if ('०'..='९').contains(&c) { char::from_digit(u32::from(c) - u32::from('०'), 10).unwrap_or(c) } else { c };
    text.to_lowercase().chars().map(digit).collect()
}

/// `text` without the words, in whichever script it says them; `None` when it has none of them.
fn without(text: &str, words: &[String]) -> Option<String> {
    let exact = without_same(text, words);
    let mut letters: Vec<char> = exact.as_deref().unwrap_or(text).chars().collect();
    let mut more = false;
    for word in words {
        for like in likes(&letters, word, &|_| false).into_iter().rev().filter(|l| l.sure) {
            letters.splice(like.at, HIDDEN.chars());
            more = true;
        }
    }
    if more { Some(letters.into_iter().collect()) } else { exact }
}

fn without_same(text: &str, words: &[String]) -> Option<String> {
    let low = low(text);
    if !words.iter().any(|w| low.contains(w.as_str())) {
        return None;
    }
    if low.len() != text.len() {
        // The places do not match letter by letter: all of it goes.
        return Some(HIDDEN.to_owned());
    }
    let mut out = text.to_owned();
    for word in words {
        while let Some(at) = out.to_lowercase().find(word.as_str()) {
            if !out.is_char_boundary(at) || !out.is_char_boundary(at + word.len()) {
                return Some(HIDDEN.to_owned());
            }
            out.replace_range(at..at + word.len(), HIDDEN);
        }
    }
    Some(out)
}

/// The text of an address with its escapes undone; `None` when it has none.
fn unescaped(bytes: &[u8]) -> Option<String> {
    if !bytes.contains(&b'%') && !bytes.contains(&b'+') {
        return None;
    }
    let mut out = Vec::with_capacity(bytes.len());
    let mut at = 0;
    while at < bytes.len() {
        let hex = |i: usize| bytes.get(i).and_then(|b| char::from(*b).to_digit(16));
        match (bytes[at], hex(at + 1), hex(at + 2)) {
            (b'%', Some(high), Some(low)) => {
                out.push(u8::try_from(high * 16 + low).unwrap_or(b'%'));
                at += 2;
            }
            (b'+', ..) => out.push(b' '),
            (b, ..) => out.push(b),
        }
        at += 1;
    }
    Some(String::from_utf8_lossy(&out).into_owned())
}

fn strings(object: &mut Obj, words: &[String]) -> bool {
    match object {
        Obj::Str(bytes) => {
            // A link can say it as "Asha%20Rai".
            let new = without(&decode_text(bytes), words).or_else(|| unescaped(bytes).and_then(|t| without(&t, words)).map(|_| HIDDEN.to_owned()));
            let Some(new) = new else { return false };
            *object = Obj::text(&new);
            true
        }
        Obj::Array(all) => all.iter_mut().fold(false, |did, o| strings(o, words) | did),
        Obj::Dict(d) => in_dict(d, words),
        Obj::Stream(s) => in_dict(&mut s.dict, words),
        _ => false,
    }
}

fn in_dict(dict: &mut Dict, words: &[String]) -> bool {
    let sealed = dict.has("ByteRange");
    dict.0.iter_mut().filter(|(k, _)| !(sealed && k == b"Contents")).fold(false, |did, (_, v)| strings(v, words) | did)
}

/// The words in bookmarks, titles, notes, links and descriptions.
pub(super) fn elsewhere(doc: &mut Doc, words: &[String]) {
    let words = telling(words);
    if words.is_empty() {
        return;
    }
    for id in doc.reachable() {
        let mut object = doc.get(id);
        if let Obj::Stream(s) = &object
            && (s.dict.is("Type", "Metadata") || s.dict.is("Subtype", "XML"))
            && doc.data(id, Decode::General).is_some_and(|d| {
                without(&String::from_utf8_lossy(&d), &words).is_some()
            })
        {
            doc.free(id);
            continue;
        }
        if strings(&mut object, &words) {
            doc.set(id, object);
        }
    }
}

/// In how many places beside the pages a document still says one of these words, which [`telling`] gave.
#[must_use]
pub fn told(doc: &Doc, words: &[String]) -> usize {
    let said = |id: &Id| {
        let mut object = doc.get(*id);
        let text = matches!(&object, Obj::Stream(s) if s.dict.is("Type", "Metadata") || s.dict.is("Subtype", "XML"));
        strings(&mut object, words)
            || (text && doc.data(*id, Decode::General).is_some_and(|d| without(&String::from_utf8_lossy(&d), words).is_some()))
    };
    if words.is_empty() { 0 } else { doc.reachable().iter().filter(|id| said(id)).count() }
}

/// The objects the pages and what lies on them still draw.
fn drawn(doc: &Doc) -> HashSet<Id> {
    let mut out = HashSet::new();
    let mut waiting: Vec<(Vec<u8>, Dict)> = Vec::new();
    for page in doc.pages().iter() {
        let object = doc.get(page.id);
        let Some(dict) = object.dict() else { continue };
        match dict.get("Contents") {
            Some(Obj::Ref(id)) => {
                out.insert(*id);
                out.extend(doc.get(*id).array().unwrap_or_default().iter().filter_map(Obj::id));
            }
            Some(Obj::Array(all)) => out.extend(all.iter().filter_map(Obj::id)),
            _ => {}
        }
        let resources = inherited(doc, dict, "Resources");
        waiting.push((contents(doc, dict), resources));
    }
    // Looks of marks, patterns and letters that are drawn: forms by their kind, wherever they hang.
    for id in doc.reachable() {
        let object = doc.get(id);
        let Some(dict) = object.dict() else { continue };
        if dict.has("AP") || dict.is("Type", "Annot") {
            let mut looks = Obj::Dict(doc.dict_at(dict, "AP"));
            looks.each_ref(&mut |id| _ = out.insert(*id));
        }
    }
    let mut seen: HashSet<Id> = HashSet::new();
    for id in out.clone() {
        let object = doc.get(id);
        if let Some(dict) = object.dict().filter(|d| d.is("Subtype", "Form")) {
            seen.insert(id);
            waiting.push((doc.data(id, Decode::General).unwrap_or_default(), doc.dict_at(dict, "Resources")));
        }
    }
    while let Some((data, resources)) = waiting.pop() {
        let objects = doc.dict_at(&resources, "XObject");
        // What cuts a drawing out, tiles, and letters that are drawings can draw things of their own.
        let mut more: Vec<Obj> = Vec::new();
        for (kind, key) in [("ExtGState", "SMask"), ("Pattern", ""), ("Font", "CharProcs")] {
            for (_, thing) in &doc.dict_at(&resources, kind).0 {
                let Some(dict) = doc.resolve(thing).dict().cloned() else { continue };
                match key {
                    "" => more.push(thing.clone()),
                    "SMask" => more.extend(doc.dict_at(&dict, key).get("G").cloned()),
                    _ => more.extend(doc.dict_at(&dict, key).0.into_iter().map(|(_, v)| v)),
                }
                if key == "CharProcs" && dict.has("Resources") && thing.id().is_none_or(|id| seen.insert(id)) {
                    waiting.push((Vec::new(), doc.dict_at(&dict, "Resources")));
                }
            }
        }
        for id in more.iter().filter_map(Obj::id) {
            out.insert(id);
            if seen.insert(id)
                && let Obj::Stream(s) = doc.get(id)
            {
                let own = if s.dict.has("Resources") { doc.dict_at(&s.dict, "Resources") } else { resources.clone() };
                waiting.push((doc.data(id, Decode::General).unwrap_or_default(), own));
            }
        }
        let mut parser = Parser::new(&data);
        let mut last = None;
        while let Some(token) = parser.token() {
            match token {
                Token::Value(v) => last = Some(v),
                Token::Op(op) if op == b"Do" => {
                    let name = last.as_ref().and_then(Obj::name).map(|n| String::from_utf8_lossy(n).into_owned()).unwrap_or_default();
                    let Some(id) = objects.get(&name).and_then(Obj::id) else { continue };
                    out.insert(id);
                    let object = doc.get(id);
                    if let Some(dict) = object.dict().filter(|d| d.is("Subtype", "Form") && seen.insert(id)) {
                        let own = if dict.has("Resources") { doc.dict_at(dict, "Resources") } else { resources.clone() };
                        waiting.push((doc.data(id, Decode::General).unwrap_or_default(), own));
                    }
                }
                Token::Op(op) if op == b"ID" => {
                    let from = parser.at();
                    let end = data[from.min(data.len())..].windows(4).position(|w| w[0].is_ascii_whitespace() && &w[1..3] == b"EI" && !w[3].is_ascii_alphanumeric());
                    parser.seek(end.map_or(data.len(), |e| from + e + 3));
                }
                Token::Op(_) => {}
            }
        }
    }
    out
}

/// Nothing leads to these any more, when no page still draws them: lists of what a page may use often name all of the
/// file's.
pub(super) fn unlinked(doc: &mut Doc, replaced: &BTreeSet<Id>) {
    if replaced.is_empty() {
        return;
    }
    let drawn = drawn(doc);
    for id in replaced.iter().filter(|id| !drawn.contains(id)) {
        doc.free(*id);
    }
}
