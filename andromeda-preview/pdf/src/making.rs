//! Making a form: new fields on a page, and changing those that are there.

use crate::doc::Doc;
use crate::encoding::Face;
use crate::fonts::Font;
use crate::form::{CELLS, Field, Kind, LINES, MANY, REQUIRED, Refused, TYPED, change_form, form_dict, kind_of, nodes, options, places, redraw};
use crate::marks::change_list;
use crate::object::{Dict, Id, Obj, numbers};
use crate::text::Align;
use std::collections::{BTreeSet, HashMap, HashSet};

/// What a field is to be.
#[derive(Clone, Debug)]
pub struct Making {
    pub page: u32,
    /// Points from the top left of the page as it shows.
    pub area: [f64; 4],
    pub kind: Kind,
    /// [`REQUIRED`], [`LINES`], [`CELLS`], [`MANY`], [`TYPED`].
    pub flags: u32,
    /// The longest value; 0 for any.
    pub longest: u32,
    /// What a person calls it.
    pub label: String,
    /// What can be picked, for a choice or a list.
    pub options: Vec<String>,
    /// The buttons of one question share it: a number from [`NEW`] up for a new one, or the group of one that is there.
    pub group: u32,
    pub edge: Edge,
    /// What it holds, as [`crate::form::Field::value`] has it; none leaves that alone.
    pub value: Option<String>,
}

/// The line round a field.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Edge {
    None,
    Line,
    /// One where the page has nothing there to write on or in.
    Open,
}

/// The first number for a question that is not in the file yet: no object has one as high.
pub const NEW: u32 = 1 << 24;

const EDGE: f64 = 0.55;

/// The options a field had: what each is kept as, and what it shows.
type Kept = Vec<(String, String)>;

/// How a page writes: the size of its letters and whether they have feet.
type Hand = (f64, bool);

struct Work {
    names: HashSet<String>,
    groups: HashMap<u32, Id>,
    hands: HashMap<u32, Hand>,
    pages: BTreeSet<u32>,
}

impl Work {
    fn hand(&mut self, doc: &Doc, page: u32) -> Hand {
        *self.hands.entry(page).or_insert_with(|| hand(doc, page))
    }
}

fn hand(doc: &Doc, page: u32) -> Hand {
    let Some(page) = doc.pages().get(page as usize).cloned() else { return (12.0, false) };
    let body = crate::near::body(doc, &page);
    let font = doc.get((body.font, 0));
    let feet = body.font != 0 && font.dict().is_some_and(|d| Font::read(doc, d).face.kind() == crate::encoding::Kind::Serif);
    (body.size.clamp(8.0, 13.0), feet)
}

/// Makes fields, and makes those that are there (by their object number, 0 for a new one) what is said, all as one edit.
/// `whole`: a form somebody makes, which is done with them; else fields for places of a page that has no form, and its
/// other places still wait. Returns the object number of each and the pages that changed.
///
/// # Errors
/// When one of them has no place, is not there or does not take its value; then nothing changed.
pub fn make(doc: &mut Doc, all: &[(u32, Making)], whole: bool) -> Result<(Vec<u32>, Vec<u32>), Refused> {
    let mut work = Work {
        names: nodes(doc).into_iter().map(|n| n.name).collect(),
        groups: HashMap::new(),
        hands: HashMap::new(),
        pages: BTreeSet::new(),
    };
    let made = made(doc, all, whole, &mut work);
    if made.is_err() {
        doc.rollback();
    }
    let made = made?;
    let pages: Vec<u32> = work.pages.into_iter().collect();
    doc.commit(pages.clone());
    Ok((made, pages))
}

const WAITS: &str = "AndromedaPlaces";

/// Are the places of its pages still to be offered? Not once it has a form of its own.
#[must_use]
pub fn waits(doc: &Doc) -> bool {
    form_dict(doc).is_none_or(|form| {
        doc.at(&form, WAITS) == Obj::Bool(true) || (doc.at(&form, "Fields").array().is_none_or(<[Obj]>::is_empty) && !form.has("XFA"))
    })
}

fn made(doc: &mut Doc, all: &[(u32, Making)], whole: bool, work: &mut Work) -> Result<Vec<u32>, Refused> {
    let waited = waits(doc);
    let mut out = Vec::new();
    for (id, m) in all {
        let id = if *id == 0 {
            let page = doc.pages().get(m.page as usize).cloned().ok_or(Refused::Unknown)?;
            // Drawn by hand: the page says what it is for.
            let label = if m.label.is_empty() && m.edge == Edge::Open { crate::blanks::label_at(doc, &page, m.area, m.kind) } else { m.label.clone() };
            one(doc, &Making { label, ..m.clone() }, None, work).ok_or(Refused::Unknown)?
        } else { again(doc, *id, m, work)? };
        out.push(id.0);
    }
    for ((_, m), id) in all.iter().zip(&out) {
        if let Some(value) = m.value.as_ref().filter(|_| m.kind != Kind::Signature) {
            work.pages.extend(crate::form::put(doc, *id, value)?);
        }
    }
    if whole {
        change_form(doc, |form| drop(form.remove(WAITS)));
    } else if waited {
        change_form(doc, |form| form.set(WAITS, true));
    }
    Ok(out)
}

/// Makes the field `id` what `m` says. Its value stays where that still fits.
fn again(doc: &mut Doc, id: u32, m: &Making, work: &mut Work) -> Result<Id, Refused> {
    let all = nodes(doc);
    let node = all.iter().find(|n| n.id.0 == id).ok_or(Refused::Unknown)?;
    let page = places(doc).get(&id).copied();
    work.pages.extend(page);
    let kept = options(doc, &node.dict);
    let same = kind_of(doc, &node.dict) == Some(m.kind) && page == Some(m.page) && (m.kind != Kind::Radio || m.group == node.field.0);
    if !same {
        let id = node.id;
        take(doc, id);
        if node.field == id {
            work.names.remove(&node.name);
        }
        return one(doc, m, Some((id, &kept)), work).ok_or(Refused::Unknown);
    }
    let (field, object) = (node.field, node.id);
    let rect = rect(doc, m).ok_or(Refused::Unknown)?;
    let was = node.dict.clone();
    let old = doc.numbers_at(&was, "Rect");
    let resized = old.len() != 4 || ((old[2] - old[0]).abs() - (rect[2] - rect[0])).abs() > 0.01 || ((old[3] - old[1]).abs() - (rect[3] - rect[1])).abs() > 0.01;
    let line = match m.edge {
        Edge::None => false,
        Edge::Line => true,
        Edge::Open => doc.dict_at(&was, "MK").has("BC"),
    };
    let edged = line != doc.dict_at(&was, "MK").has("BC");
    let tick = matches!(m.kind, Kind::Check | Kind::Radio) && (resized || edged);
    let label = (doc.text_at(&was, "TU").unwrap_or_default() != m.label).then(|| m.label.clone());
    doc.change(object, |d| {
        d.set("Rect", numbers(&rect));
        if let Some(label) = &label {
            d.set("TU", Obj::text(label));
        }
        edge(d, line);
        if tick {
            // Drawn again as it is now, with the state it has.
            d.remove("AP");
        }
    });
    if label.is_some() && !node.name.contains('.') && all.iter().filter(|n| n.field == field).count() == 1 {
        work.names.remove(&node.name);
        let name = named(&m.label, m.kind, &mut work.names);
        doc.change(field, |d| d.set("T", Obj::text(&name)));
    }
    if m.kind != Kind::Signature {
        doc.change(field, |d| settings(d, m, &kept));
    }
    if tick {
        restate(doc, object, &was);
    }
    redraw(doc, field, &mut work.pages)?;
    Ok(object)
}

/// The places of a page that wait to be filled in, as fields that are not there yet: their numbers, from [`NEW`] up,
/// stay the same as long as the page does. And whether a page like it is there to be filled in.
#[must_use]
pub fn offered(doc: &Doc, index: u32) -> (Vec<Field>, bool) {
    let Some(page) = doc.pages().get(index as usize).cloned() else { return (Vec::new(), false) };
    let found = crate::blanks::find(doc, &page);
    if found.is_empty() {
        return (Vec::new(), false);
    }
    let asks = crate::blanks::asks(&found);
    let taken = page_marks(doc, &page);
    let (size, feet) = hand(doc, index);
    let font = Font::standard(&Face::from_name(if feet { "Times-Roman" } else { "Helvetica" }));
    let family = crate::near::family(&font);
    let first = NEW + index * PER_PAGE;
    let out = found.into_iter().take(PER_PAGE as usize / 2).enumerate().filter(|(_, b)| {
        let over = |(t, field): &([f64; 4], bool)| {
            let (w, h) = (t[2].min(b.area[2]) - t[0].max(b.area[0]), t[3].min(b.area[3]) - t[1].max(b.area[1]));
            let least = |a: &[f64; 4]| (a[2] - a[0]) * (a[3] - a[1]);
            // A place somebody signed is one still.
            (*field || b.kind != Kind::Signature) && w > 0.0 && h > 0.0 && w * h > 0.4 * least(t).min(least(&b.area))
        };
        !taken.iter().any(over)
    });
    #[allow(clippy::cast_possible_truncation)]
    let out = out.map(|(i, b)| Field {
        id: first + i as u32,
        // Behind the ids of the page, so that none is both.
        group: if b.kind == Kind::Radio { first + PER_PAGE / 2 + (b.group as u32).min(PER_PAGE / 2 - 1) } else { first + i as u32 },
        page: index,
        area: b.area,
        kind: b.kind,
        flags: b.flags,
        value: String::new(),
        label: b.label,
        options: Vec::new(),
        longest: b.longest,
        size: letters(b.flags, b.area[3] - b.area[1], size),
        rgb: 0,
        align: Align::Left,
        face: font.face.clone(),
        family: family.clone(),
    });
    (out.collect(), asks)
}

const PER_PAGE: u32 = 4096;

/// Where a page has fields (true) and marks.
fn page_marks(doc: &Doc, page: &crate::doc::Page) -> Vec<([f64; 4], bool)> {
    let object = doc.get(page.id);
    let Some(dict) = object.dict() else { return Vec::new() };
    let all = doc.at(dict, "Annots");
    let marks = all.array().unwrap_or_default().iter().filter_map(|v| doc.resolve(v).dict().cloned());
    marks
        .filter(|d| !d.is("Subtype", "Link") && !d.is("Subtype", "Popup") && !d.is("Subtype", "Highlight"))
        .filter_map(|d| <[f64; 4]>::try_from(doc.numbers_at(&d, "Rect")).ok().map(|r| (page.rect_to_shown(r), d.is("Subtype", "Widget"))))
        .collect()
}

/// Takes fields off their pages, as one edit.
pub fn remove(doc: &mut Doc, ids: &[u32]) -> Vec<u32> {
    let places = places(doc);
    let mut pages = BTreeSet::new();
    for id in ids {
        let all = nodes(doc);
        let Some(node) = all.iter().find(|n| n.id.0 == *id) else { continue };
        pages.extend(places.get(id));
        take(doc, node.id);
        doc.set(node.id, Obj::Null);
    }
    let pages: Vec<u32> = pages.into_iter().collect();
    doc.commit(pages.clone());
    pages
}

/// Out of its page's list and its form, without a trace of a question that has no buttons left.
fn take(doc: &mut Doc, id: Id) {
    if let Some(page) = places(doc).get(&id.0) {
        let page = doc.pages()[*page as usize].id;
        change_list(doc, page, |list| list.retain(|v| v.id() != Some(id)));
    }
    let mut gone = id;
    // Up as long as the one above holds nothing else.
    for _ in 0..32 {
        let above = doc.get(gone).dict().and_then(|d| d.get("Parent")).and_then(Obj::id);
        let Some(above) = above else { break };
        let kids: Vec<Obj> = doc.get(above).dict().map(|d| doc.at(d, "Kids")).and_then(|k| k.array().map(<[Obj]>::to_vec)).unwrap_or_default();
        let left: Vec<Obj> = kids.into_iter().filter(|k| k.id() != Some(gone)).collect();
        if !left.is_empty() {
            doc.change(above, |d| d.set("Kids", left));
            return;
        }
        gone = above;
    }
    list(doc, |fields| fields.retain(|v| v.id() != Some(gone)));
}

/// Changes the form's list of fields, wherever the file keeps it.
fn list(doc: &mut Doc, f: impl FnOnce(&mut Vec<Obj>)) {
    let Some(form) = form_dict(doc) else { return };
    let mut fields = doc.at(&form, "Fields").array().unwrap_or_default().to_vec();
    f(&mut fields);
    match form.get("Fields") {
        Some(Obj::Ref(id)) if doc.get(*id).array().is_some() => doc.set(*id, fields),
        _ => change_form(doc, |form| form.set("Fields", fields)),
    }
}

/// The area as the page counts it.
fn rect(doc: &Doc, m: &Making) -> Option<[f64; 4]> {
    let page = *doc.pages().get(m.page as usize)?;
    let [x0, y0, x1, y1] = m.area;
    let (w, h) = page.size();
    if !m.area.iter().all(|v| v.is_finite()) || x1 - x0 < 1.0 || y1 - y0 < 1.0 || x1 < 0.0 || y1 < 0.0 || x0 > w || y0 > h {
        return None;
    }
    let (a, b) = (page.to_page(x0, y0), page.to_page(x1, y1));
    Some([a.0.min(b.0), a.1.min(b.1), a.0.max(b.0), a.1.max(b.1)])
}

fn one(doc: &mut Doc, m: &Making, at: Option<(Id, &Kept)>, work: &mut Work) -> Option<Id> {
    let rect = rect(doc, m)?;
    let page = *doc.pages().get(m.page as usize)?;
    if m.kind == Kind::Button {
        return None;
    }
    begin(doc);
    let kind = match m.kind {
        Kind::Text => "Tx",
        Kind::Check | Kind::Radio => "Btn",
        Kind::Choice | Kind::List => "Ch",
        Kind::Signature | Kind::Button => "Sig",
    };
    let mut field = Dict::new()
        .with("Type", "Annot")
        .with("Subtype", "Widget")
        .with("F", 4)
        .with("P", Obj::Ref(page.id))
        .with("Rect", numbers(&rect));
    if page.turns > 0 {
        field.set("MK", Dict::new().with("R", i64::from(page.turns) * 90));
    }
    if !m.label.is_empty() {
        field.set("TU", Obj::text(&m.label));
    }
    edge(&mut field, m.edge == Edge::Line || m.edge == Edge::Open && !crate::blanks::has_lines(doc, &page, m.area));
    let put = |doc: &mut Doc, dict: Dict| match at {
        Some((id, _)) => {
            doc.set(id, dict);
            id
        }
        None => doc.add(dict),
    };
    let (id, owner) = if m.kind == Kind::Radio {
        // Its question is the field, and it is one of its boxes.
        let there = work.groups.get(&m.group).copied().or_else(|| {
            nodes(doc).iter().find(|n| n.field.0 == m.group && n.field != n.id && kind_of(doc, &n.dict) == Some(Kind::Radio)).map(|n| n.field)
        });
        let question = there.unwrap_or_else(|| {
            let name = named("", Kind::Radio, &mut work.names);
            let question = Dict::new().with("FT", "Btn").with("Ff", 1 << 15).with("T", Obj::text(&name)).with("Kids", Vec::<Obj>::new());
            let id = doc.add(question);
            list(doc, |fields| fields.push(Obj::Ref(id)));
            id
        });
        work.groups.insert(m.group, question);
        // The state that stands for it: one no other button of the question has.
        let kids: Vec<Obj> = doc.get(question).dict().map(|d| doc.at(d, "Kids")).and_then(|k| k.array().map(<[Obj]>::to_vec)).unwrap_or_default();
        let taken: Vec<Vec<u8>> = kids.iter().filter_map(Obj::id).filter_map(|k| doc.get(k).dict().and_then(|d| crate::form::on_state(doc, d))).collect();
        let state = (1..).map(|n: u32| n.to_string()).find(|s| !taken.iter().any(|t| t == s.as_bytes())).unwrap_or_default();
        field.set("Parent", Obj::Ref(question));
        field.set("AS", state.as_str());
        let id = put(doc, field);
        doc.change(question, |d| {
            let mut kids = kids;
            kids.push(Obj::Ref(id));
            d.set("Kids", kids);
            if m.flags & REQUIRED != 0 {
                d.set("Ff", 1 << 15 | 1 << 1);
            }
        });
        (id, question)
    } else {
        field.set("FT", kind);
        field.set("T", Obj::text(&named(&m.label, m.kind, &mut work.names)));
        if m.kind == Kind::Check {
            field.set("V", "Off");
            field.set("AS", "Yes");
        }
        if matches!(m.kind, Kind::Text | Kind::Choice | Kind::List) {
            let (size, feet) = work.hand(doc, m.page);
            let size = letters(m.flags, m.area[3] - m.area[1], size);
            field.set("DA", Obj::Str(format!("/{} {size} Tf 0 g", if feet { TIMES } else { HELV }).into_bytes()));
            font(doc, feet);
        }
        settings(&mut field, m, at.map_or(&Vec::new(), |(_, kept)| kept));
        let id = put(doc, field);
        list(doc, |fields| fields.push(Obj::Ref(id)));
        (id, id)
    };
    change_list(doc, page.id, |list| list.push(Obj::Ref(id)));
    let _ = redraw(doc, owner, &mut work.pages);
    if matches!(m.kind, Kind::Check | Kind::Radio) {
        doc.change(id, |d| d.set("AS", "Off"));
    }
    work.pages.insert(m.page);
    Some(id)
}

/// The size of its letters: that of the page's own, where a box of this height has room.
fn letters(flags: u32, high: f64, body: f64) -> f64 {
    let size = if flags & LINES != 0 { body } else { body.min((high - 2.0) / 1.2) };
    (size.max(4.0) * 2.0).round() / 2.0
}

const HELV: &str = "Helv";
const TIMES: &str = "TiRo";

/// The form knows the font its fields are written in.
fn font(doc: &mut Doc, feet: bool) {
    let (name, base) = if feet { (TIMES, "Times-Roman") } else { (HELV, "Helvetica") };
    let Some(form) = form_dict(doc) else { return };
    let mut resources = doc.dict_at(&form, "DR");
    let mut fonts = doc.dict_at(&resources, "Font");
    if fonts.has(name) {
        return;
    }
    let font = doc.add(Dict::new().with("Type", "Font").with("Subtype", "Type1").with("BaseFont", base).with("Encoding", "WinAnsiEncoding"));
    fonts.set(name, font);
    resources.set("Font", fonts);
    change_form(doc, |form| form.set("DR", resources));
}

/// The state its look was drawn for before.
fn restate(doc: &mut Doc, id: Id, was: &Dict) {
    let on = crate::form::on_state(doc, was).unwrap_or_else(|| b"Yes".to_vec());
    let shown = doc.at(was, "AS").name().map_or_else(|| b"Off".to_vec(), <[u8]>::to_vec);
    doc.change(id, |d| d.set("AS", Obj::Name(on)));
    let node = nodes(doc).into_iter().find(|n| n.id == id);
    if let Some(node) = node
        && let Some(kind) = kind_of(doc, &node.dict)
    {
        crate::form::draw_tick(doc, &node, kind);
    }
    doc.change(id, |d| d.set("AS", Obj::Name(shown)));
}

fn edge(d: &mut Dict, on: bool) {
    let mut looks = d.get("MK").and_then(Obj::dict).cloned().unwrap_or_default();
    // An edge the file came with stays as it is.
    if on == looks.has("BC") {
        return;
    }
    if on {
        looks.set("BC", numbers(&[EDGE]));
        d.set("BS", Dict::new().with("W", Obj::Real(0.75)).with("S", "S"));
    } else {
        looks.remove("BC");
        d.remove("BS");
    }
    if looks.0.is_empty() {
        d.remove("MK");
    } else {
        d.set("MK", looks);
    }
}

/// What holds for the field and not for its box.
fn settings(d: &mut Dict, m: &Making, kept: &Kept) {
    let old = d.get("Ff").and_then(Obj::int).unwrap_or(0);
    let mut ff = old;
    let mut put = |bit: u32, on: bool| ff = if on { ff | 1 << bit } else { ff & !(1 << bit) };
    put(1, m.flags & REQUIRED != 0);
    match m.kind {
        Kind::Text => {
            put(12, m.flags & LINES != 0);
            put(24, m.flags & CELLS != 0 && m.longest > 0);
            if m.longest > 0 {
                d.set("MaxLen", i64::from(m.longest));
            } else {
                d.remove("MaxLen");
            }
        }
        Kind::Choice => {
            put(17, true);
            put(18, m.flags & TYPED != 0);
        }
        Kind::List => put(21, m.flags & MANY != 0),
        _ => {}
    }
    if matches!(m.kind, Kind::Choice | Kind::List) {
        // What an option is kept as can be another word than it shows.
        let one = |shown: &String| match kept.iter().find(|(kept, s)| s == shown && kept != s) {
            Some((kept, _)) => Obj::Array(vec![Obj::text(kept), Obj::text(shown)]),
            None => Obj::text(shown),
        };
        d.set("Opt", m.options.iter().map(one).collect::<Vec<_>>());
    }
    if ff != old || ff != 0 {
        d.set("Ff", ff);
    }
}

/// The form itself, where the file has none.
fn begin(doc: &mut Doc) {
    if form_dict(doc).is_none() {
        let form = Dict::new().with("Fields", Vec::<Obj>::new()).with("DA", Obj::Str(b"/Helv 0 Tf 0 g".to_vec()));
        let form = doc.add(form);
        let root = doc.root_id();
        doc.change(root, |d| d.set("AcroForm", Obj::Ref(form)));
        font(doc, false);
    }
}

/// A name no other field has, from what a person calls it.
fn named(label: &str, kind: Kind, names: &mut HashSet<String>) -> String {
    let plain = label.replace('.', " ").split_whitespace().collect::<Vec<_>>().join(" ");
    let mut name: String = plain.chars().take(60).collect::<String>().trim().to_owned();
    if name.is_empty() {
        name = match kind {
            Kind::Text => "Text",
            Kind::Check => "Tick",
            Kind::Radio => "Question",
            Kind::Choice | Kind::List => "Choice",
            Kind::Signature => "Signature",
            Kind::Button => "Button",
        }
        .to_owned();
    }
    let free = (1..).map(|n: u32| if n == 1 { name.clone() } else { format!("{name} {n}") }).find(|n| !names.contains(n)).unwrap_or_default();
    names.insert(free.clone());
    free
}
