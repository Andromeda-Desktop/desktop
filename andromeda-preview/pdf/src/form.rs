//! Forms: what can be filled in, and filling it in. A field's value and what its box shows are written together, so
//! every program shows the same, also one that knows nothing of forms.

use crate::doc::{Doc, packed};
use crate::encoding::Face;
use crate::fonts::Font;
use crate::format::{Calculation, Format};
use crate::object::{Dict, Id, Obj, Parser, Token, decode_text, numbers};
use crate::text::{Align, Frame, Style, draw};
use std::collections::{BTreeSet, HashMap, HashSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Text = 1,
    Check = 2,
    /// One of several, of which one is on.
    Radio = 3,
    /// A choice from a list that opens.
    Choice = 4,
    /// A list that is open; several can be picked with [`MANY`].
    List = 5,
    Button = 6,
    Signature = 7,
}

/// Flags of a field ([`Field::flags`]).
pub const READ_ONLY: u32 = 1;
pub const REQUIRED: u32 = 1 << 1;
pub const LINES: u32 = 1 << 2;
pub const PASSWORD: u32 = 1 << 3;
pub const CELLS: u32 = 1 << 4;
/// A choice that also takes words of one's own.
pub const TYPED: u32 = 1 << 5;
pub const MANY: u32 = 1 << 6;
/// It is worked out from other fields.
pub const COMPUTED: u32 = 1 << 7;

/// One box of a form on a page. Several can show the same field.
#[derive(Clone, Debug)]
pub struct Field {
    /// The object number of the box, which [`fill`] takes.
    pub id: u32,
    /// The object number of the field it belongs to: the buttons of one question share it.
    pub group: u32,
    pub page: u32,
    /// Points from the top left of the page as it shows.
    pub area: [f64; 4],
    pub kind: Kind,
    pub flags: u32,
    /// What it holds; for a check box or a radio button "1" when it is on. Picked options of a list: one to a line.
    pub value: String,
    /// What a person calls it: the tooltip, else the name.
    pub label: String,
    /// What can be picked, as shown.
    pub options: Vec<String>,
    /// The longest value; 0 for any.
    pub longest: u32,
    /// Points; for a field that picks its own, the size it picked.
    pub size: f64,
    pub rgb: u32,
    pub align: Align,
    pub face: Face,
    /// The family of this computer that shows how its font looks.
    pub family: String,
}

pub(crate) struct Node {
    pub id: Id,
    /// The dictionary with what it has from the fields above it.
    pub dict: Dict,
    /// The field that holds the value: the box itself, or the one above it.
    pub field: Id,
    pub name: String,
}

/// The keys a field has from those above it.
const INHERITED: [&str; 8] = ["FT", "V", "DV", "Ff", "MaxLen", "Opt", "DA", "Q"];
const MAX_FIELDS: usize = 20_000;

fn collect(doc: &Doc, id: Id, above: &Dict, above_id: Option<Id>, name: &str, seen: &mut HashSet<Id>, out: &mut Vec<Node>) {
    if out.len() >= MAX_FIELDS || seen.len() > 4 * MAX_FIELDS || !seen.insert(id) {
        return;
    }
    let object = doc.get(id);
    let Some(own) = object.dict() else { return };
    let mut dict = own.clone();
    for key in INHERITED {
        if !dict.has(key)
            && let Some(v) = above.get(key)
        {
            dict.set(key, v.clone());
        }
    }
    let part = doc.text_at(own, "T");
    let name = match (&part, name) {
        (Some(part), "") => part.clone(),
        (Some(part), name) => format!("{name}.{part}"),
        (None, name) => name.to_owned(),
    };
    // A box without a name of its own is one of the boxes of the field above it.
    let field = if part.is_none() { above_id.unwrap_or(id) } else { id };
    let kids: Vec<Id> = doc.at(own, "Kids").array().unwrap_or_default().iter().filter_map(Obj::id).collect();
    if kids.is_empty() {
        out.push(Node { id, dict, field, name });
        return;
    }
    let mut pass = Dict::new();
    for key in INHERITED {
        if let Some(v) = dict.get(key) {
            pass.set(key, v.clone());
        }
    }
    if let Some(v) = own.get("TU") {
        pass.set("TU", v.clone());
    } else if let Some(v) = above.get("TU") {
        pass.set("TU", v.clone());
    }
    for kid in kids {
        collect(doc, kid, &pass, Some(field), &name, seen, out);
    }
}

pub(crate) fn form_dict(doc: &Doc) -> Option<Dict> {
    doc.at(&doc.root(), "AcroForm").dict().cloned()
}

/// Whether the file says that it holds a signature.
pub(crate) fn sealed(doc: &Doc) -> bool {
    form_dict(doc).is_some_and(|f| doc.at(&f, "SigFlags").int().unwrap_or(0) & 1 != 0)
}

pub(crate) fn nodes(doc: &Doc) -> Vec<Node> {
    let mut out = Vec::new();
    let Some(form) = form_dict(doc) else { return out };
    let mut seen = HashSet::new();
    for id in doc.at(&form, "Fields").array().unwrap_or_default().iter().filter_map(Obj::id) {
        collect(doc, id, &Dict::new(), None, "", &mut seen, &mut out);
    }
    // Some programs leave boxes out of the list: they are on their pages all the same.
    for page in doc.pages().iter() {
        let object = doc.get(page.id);
        let Some(dict) = object.dict() else { continue };
        for id in doc.at(dict, "Annots").array().unwrap_or_default().iter().filter_map(Obj::id) {
            if !seen.contains(&id)
                && let Some(d) = doc.get(id).dict()
                && d.is("Subtype", "Widget")
                && (d.has("FT") || d.has("Parent"))
            {
                collect(doc, id, &d.get("Parent").map(|p| doc.resolve(p)).and_then(|p| p.dict().cloned()).unwrap_or_default(),
                        d.get("Parent").and_then(Obj::id), "", &mut seen, &mut out);
            }
        }
    }
    out
}

/// The names its fields have.
pub(crate) fn names(doc: &Doc) -> HashSet<String> {
    nodes(doc).into_iter().map(|n| n.name).collect()
}

/// The page of each box, by object number.
pub(crate) fn places(doc: &Doc) -> HashMap<u32, u32> {
    let mut out = HashMap::new();
    for (i, page) in (0u32..).zip(doc.pages().iter()) {
        if let Some(dict) = doc.get(page.id).dict() {
            for id in doc.at(dict, "Annots").array().unwrap_or_default().iter().filter_map(Obj::id) {
                out.entry(id.0).or_insert(i);
            }
        }
    }
    out
}

pub(crate) fn kind_of(doc: &Doc, dict: &Dict) -> Option<Kind> {
    let flags = doc.at(dict, "Ff").int().unwrap_or(0);
    Some(match doc.at(dict, "FT").name()? {
        b"Tx" => Kind::Text,
        b"Btn" if flags & (1 << 16) != 0 => Kind::Button,
        b"Btn" if flags & (1 << 15) != 0 => Kind::Radio,
        b"Btn" => Kind::Check,
        b"Ch" if flags & (1 << 17) != 0 => Kind::Choice,
        b"Ch" => Kind::List,
        b"Sig" => Kind::Signature,
        _ => return None,
    })
}

pub(crate) fn flags_of(doc: &Doc, dict: &Dict, kind: Kind) -> u32 {
    let ff = doc.at(dict, "Ff").int().unwrap_or(0);
    let has = |bit: u32| ff & (1 << bit) != 0;
    let mut out = 0;
    let mut put = |on: bool, flag: u32| out |= if on { flag } else { 0 };
    put(has(0), READ_ONLY);
    put(has(1), REQUIRED);
    match kind {
        Kind::Text => {
            put(has(12), LINES);
            put(has(13), PASSWORD);
            put(has(24) && !has(12) && !has(13) && doc.at(dict, "MaxLen").int().unwrap_or(0) > 0, CELLS);
        }
        Kind::Choice => put(has(18), TYPED),
        Kind::List => put(has(21), MANY),
        _ => {}
    }
    put(calculation(doc, dict).is_some(), COMPUTED);
    out
}

/// The script behind an event of a field, such as "F" (how it shows) or "C" (how it is worked out).
fn script(doc: &Doc, dict: &Dict, event: &str) -> Option<String> {
    let actions = doc.dict_at(dict, "AA");
    let action = doc.dict_at(&actions, event);
    match action.get("JS")? {
        Obj::Str(s) => Some(decode_text(s)),
        Obj::Ref(id) => match doc.get(*id) {
            Obj::Str(s) => Some(decode_text(&s)),
            Obj::Stream(_) => doc.data(*id, crate::qpdf::Decode::General).map(|d| decode_text(&d)),
            _ => None,
        },
        _ => None,
    }
}

fn calculation(doc: &Doc, dict: &Dict) -> Option<Calculation> {
    Calculation::read(&script(doc, dict, "C")?)
}

/// The states of a check box or radio button that are on, by its looks: all but "Off".
pub(crate) fn on_state(doc: &Doc, dict: &Dict) -> Option<Vec<u8>> {
    let looks = doc.dict_at(&doc.dict_at(dict, "AP"), "N");
    looks.0.iter().map(|(k, _)| k).find(|k| k.as_slice() != b"Off").cloned()
}

/// The options of a choice: what the file keeps and what shows.
pub(crate) fn options(doc: &Doc, dict: &Dict) -> Vec<(String, String)> {
    let one = |v: &Obj| match doc.resolve(v) {
        Obj::Str(s) => {
            let text = decode_text(&s);
            Some((text.clone(), text))
        }
        Obj::Array(pair) => {
            let text = |i: usize| pair.get(i).map(|v| doc.resolve(v)).and_then(|v| v.string().map(decode_text));
            let kept = text(0)?;
            Some((kept.clone(), text(1).unwrap_or(kept)))
        }
        _ => None,
    };
    doc.at(dict, "Opt").array().unwrap_or_default().iter().filter_map(one).collect()
}

/// The values a field holds: one, or a list's several.
pub(crate) fn values(doc: &Doc, dict: &Dict) -> Vec<String> {
    let one = |v: &Obj| match v {
        Obj::Str(s) => Some(decode_text(s)),
        Obj::Name(n) => Some(String::from_utf8_lossy(n).into_owned()),
        _ => None,
    };
    match doc.at(dict, "V") {
        Obj::Array(items) => items.iter().filter_map(|v| one(&doc.resolve(v))).collect(),
        Obj::Stream(_) => {
            let data = dict.get("V").and_then(Obj::id).and_then(|id| doc.data(id, crate::qpdf::Decode::General));
            data.map(|d| decode_text(&d)).into_iter().collect()
        }
        v => one(&v).into_iter().collect(),
    }
}

/// The font, size and colour a field writes with.
fn style(doc: &Doc, form: &Dict, dict: &Dict) -> Style {
    let text = doc.at(dict, "DA").string().or(doc.at(form, "DA").string()).map(<[u8]>::to_vec).unwrap_or_default();
    let mut parser = Parser::new(&text);
    let mut held: Vec<Obj> = Vec::new();
    let (mut font, mut size, mut ink, mut rgb) = (Vec::new(), 0.0, b"0 g".to_vec(), [0.0; 3]);
    while let Some(token) = parser.token() {
        match token {
            Token::Value(v) => held.push(v),
            Token::Op(op) => {
                let n: Vec<f64> = held.iter().filter_map(Obj::number).collect();
                match (op.as_slice(), n.as_slice()) {
                    (b"Tf", [.., s]) => {
                        size = s.clamp(0.0, 1000.0);
                        font = held.first().and_then(Obj::name).unwrap_or_default().to_vec();
                    }
                    (b"g", [v]) => rgb = [*v; 3],
                    (b"rg", [r, g, b]) => rgb = [*r, *g, *b],
                    (b"k", [c, m, y, k]) => rgb = [c, m, y].map(|v| (1.0 - v) * (1.0 - k)),
                    _ => {}
                }
                if matches!(op.as_slice(), b"g" | b"rg" | b"k") && !n.is_empty() {
                    ink.clear();
                    for v in &n {
                        crate::object::write_real(*v, &mut ink);
                        ink.push(b' ');
                    }
                    ink.extend_from_slice(&op);
                }
                held.clear();
            }
        }
    }
    let name = String::from_utf8_lossy(&font).into_owned();
    // The font can be in the form's resources or in what the box shows now.
    let look = doc.dict_at(&doc.dict_at(dict, "AP"), "N");
    let found = [doc.dict_at(form, "DR"), doc.dict_at(dict, "DR"), doc.dict_at(&look, "Resources")]
        .iter()
        .find_map(|r| doc.dict_at(r, "Font").get(&name).cloned());
    let given = found.as_ref().map(|f| doc.resolve(f)).and_then(|f| f.dict().cloned());
    if let (Some(resource), Some(given)) = (&found, &given) {
        return Style { font: Font::read(doc, given), name, resource: resource.clone(), nepali: String::new(), old: None, size, ink, rgb, align: Align::Left };
    }
    // A standard font of the same kind, under a name no other font in the file has.
    let face = Face::from_name(&name);
    let resource = face.standard_dict().into();
    Style { font: Font::standard(&face), name: "AndromedaText".into(), resource, nepali: String::new(), old: None, size, ink, rgb, align: Align::Left }
}

fn align_of(doc: &Doc, form: &Dict, dict: &Dict) -> Align {
    match doc.at(dict, "Q").int().or(doc.at(form, "Q").int()) {
        Some(1) => Align::Center,
        Some(2) => Align::Right,
        _ => Align::Left,
    }
}

fn pack_rgb(rgb: [f64; 3]) -> u32 {
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let byte = |v: f64| (v.clamp(0.0, 1.0) * 255.0).round() as u32;
    byte(rgb[0]) << 16 | byte(rgb[1]) << 8 | byte(rgb[2])
}

/// Everything that can be filled in, page by page from top to bottom as the file orders it.
#[must_use]
pub fn fields(doc: &Doc) -> Vec<Field> {
    let Some(form) = form_dict(doc) else { return Vec::new() };
    let pages = doc.pages();
    let places = places(doc);
    let mut out = Vec::new();
    for node in nodes(doc) {
        let (Some(kind), Some(&page)) = (kind_of(doc, &node.dict), places.get(&node.id.0)) else { continue };
        let hidden = doc.at(&node.dict, "F").int().unwrap_or(0) & (2 | 32) != 0;
        let rect = doc.numbers_at(&node.dict, "Rect");
        let (Ok(rect), false) = (<[f64; 4]>::try_from(rect), hidden) else { continue };
        let area = pages[page as usize].rect_to_shown(rect);
        if area[2] - area[0] < 1.0 || area[3] - area[1] < 1.0 {
            continue;
        }
        let held = values(doc, &node.dict);
        let options = if matches!(kind, Kind::Choice | Kind::List) { options(doc, &node.dict) } else { Vec::new() };
        let value = match kind {
            Kind::Check | Kind::Radio => {
                let state = doc.at(&node.dict, "AS");
                let on = state.name().is_some_and(|s| s != b"Off");
                if on { "1".to_owned() } else { String::new() }
            }
            Kind::Signature => if node.dict.has("V") { "1".to_owned() } else { String::new() },
            Kind::Button => String::new(),
            _ => held
                .iter()
                .map(|v| options.iter().find(|(kept, _)| kept == v).map_or_else(|| v.clone(), |(_, shown)| shown.clone()))
                .collect::<Vec<_>>()
                .join("\n"),
        };
        let style = style(doc, &form, &node.dict);
        let flags = flags_of(doc, &node.dict, kind);
        let height = area[3] - area[1];
        let size = if style.size > 0.0 {
            style.size
        } else if flags & LINES != 0 || kind == Kind::List {
            12.0
        } else {
            (height / 1.35).max(4.0)
        };
        out.push(Field {
            id: node.id.0,
            group: node.field.0,
            page,
            area,
            kind,
            flags,
            value,
            label: doc.text_at(&node.dict, "TU").filter(|t| !t.trim().is_empty()).unwrap_or(node.name),
            options: options.into_iter().map(|(_, shown)| shown).collect(),
            longest: doc.at(&node.dict, "MaxLen").int().and_then(|v| u32::try_from(v).ok()).unwrap_or(0),
            size,
            rgb: pack_rgb(style.rgb),
            align: align_of(doc, &form, &node.dict),
            family: crate::near::family(&style.font),
            face: style.font.face,
        });
    }
    out.sort_by_key(|f| f.page);
    out
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refused {
    Unknown,
    ReadOnly,
    /// What the form wants instead, in its own words or ours.
    Value,
    Failed(String),
}

/// Fills in the box `id` with `value`, as [`Field::value`] has it, and works out what follows from it. Returns the
/// pages that changed.
///
/// # Errors
/// Why the form does not take it.
pub fn fill(doc: &mut Doc, id: u32, value: &str) -> Result<Vec<u32>, Refused> {
    let result = put(doc, id, value);
    if result.is_err() {
        doc.rollback();
    }
    let pages: Vec<u32> = result?.into_iter().collect();
    doc.commit(pages.clone());
    Ok(pages)
}

/// Empties every field, or brings back what the form came with where it says so.
///
/// # Errors
/// When a box could not be drawn.
pub fn clear(doc: &mut Doc) -> Result<Vec<u32>, Refused> {
    let mut pages = BTreeSet::new();
    let mut done = HashSet::new();
    let all = nodes(doc);
    for node in &all {
        let Some(kind) = kind_of(doc, &node.dict) else { continue };
        if !done.insert(node.field) || matches!(kind, Kind::Button | Kind::Signature) || flags_of(doc, &node.dict, kind) & READ_ONLY != 0 {
            continue;
        }
        let first = doc.at(&node.dict, "DV");
        if matches!(kind, Kind::Check | Kind::Radio) {
            let state = first.name().unwrap_or(b"Off").to_vec();
            set_state(doc, &all, node.field, &state);
        } else {
            set_value(doc, node.field, first);
        }
        if let Err(e) = redraw(doc, node.field, &mut pages) {
            doc.rollback();
            return Err(e);
        }
    }
    let pages: Vec<u32> = pages.into_iter().collect();
    doc.commit(pages.clone());
    Ok(pages)
}

pub(crate) fn put(doc: &mut Doc, id: u32, value: &str) -> Result<BTreeSet<u32>, Refused> {
    let all = nodes(doc);
    let node = all.iter().find(|n| n.id.0 == id).ok_or(Refused::Unknown)?;
    let kind = kind_of(doc, &node.dict).ok_or(Refused::Unknown)?;
    let flags = flags_of(doc, &node.dict, kind);
    if flags & READ_ONLY != 0 {
        return Err(Refused::ReadOnly);
    }
    let mut pages = BTreeSet::new();
    match kind {
        Kind::Button | Kind::Signature => return Err(Refused::Unknown),
        Kind::Check | Kind::Radio => {
            let on = on_state(doc, &node.dict).unwrap_or_else(|| b"Yes".to_vec());
            let no_empty = kind == Kind::Radio && doc.at(&node.dict, "Ff").int().unwrap_or(0) & (1 << 14) != 0;
            if value.is_empty() && no_empty {
                return Ok(pages); // one of them stays on
            }
            let state = if value.is_empty() { b"Off".to_vec() } else { on };
            // Boxes that share a state name within a question can be told apart only by their place.
            set_state(doc, &all, node.field, &state);
            if kind == Kind::Radio && !value.is_empty() && doc.at(&node.dict, "Ff").int().unwrap_or(0) & (1 << 25) == 0 {
                for other in all.iter().filter(|n| n.field == node.field && n.id != node.id) {
                    doc.change(other.id, |d| d.set("AS", "Off"));
                }
            }
        }
        Kind::Text => {
            let longest = doc.at(&node.dict, "MaxLen").int().and_then(|v| usize::try_from(v).ok()).filter(|v| *v > 0);
            let value: String = value.chars().take(longest.unwrap_or(usize::MAX)).collect();
            let format = script(doc, &node.dict, "F").and_then(|s| Format::read(&s));
            let value = match &format {
                Some(f) if !value.trim().is_empty() => f.take(&value).ok_or(Refused::Value)?,
                _ => value,
            };
            if let Some(range) = script(doc, &node.dict, "V").and_then(|s| crate::format::Range::read(&s))
                && !value.trim().is_empty()
                && !range.allows(&value)
            {
                return Err(Refused::Value);
            }
            set_value(doc, node.field, if value.is_empty() { Obj::Null } else { Obj::text(&value) });
        }
        Kind::Choice | Kind::List => {
            let options = options(doc, &node.dict);
            let picked: Vec<(Option<usize>, String)> = value
                .split('\n')
                .filter(|v| !v.is_empty())
                .map(|v| {
                    let at = options.iter().position(|(_, shown)| shown == v);
                    (at, at.map_or_else(|| v.to_owned(), |i| options[i].0.clone()))
                })
                .collect();
            if picked.iter().any(|(at, _)| at.is_none()) && flags & TYPED == 0 {
                return Err(Refused::Value);
            }
            let kept = match picked.as_slice() {
                [] => Obj::Null,
                [(_, one)] => Obj::text(one),
                several if flags & MANY != 0 => Obj::Array(several.iter().map(|(_, v)| Obj::text(v)).collect()),
                _ => return Err(Refused::Value),
            };
            set_value(doc, node.field, kept);
            let mut at: Vec<i64> = picked.iter().filter_map(|(at, _)| i64::try_from((*at)?).ok()).collect();
            at.sort_unstable();
            doc.change(node.field, |d| {
                d.set("I", Obj::Array(at.into_iter().map(Obj::Int).collect()));
            });
        }
    }
    redraw(doc, node.field, &mut pages)?;
    calculate(doc, &mut pages)?;
    settle_form(doc, &mut pages)?;
    Ok(pages)
}

/// Gives each box that has no look of its own the one its form means, before it leaves that form. True when one had none.
pub(crate) fn dress(doc: &mut Doc) -> bool {
    let Some(form) = form_dict(doc) else { return false };
    let all = matches!(doc.at(&form, "NeedAppearances"), Obj::Bool(true));
    let bare: BTreeSet<Id> = nodes(doc)
        .iter()
        .filter(|n| {
            matches!(kind_of(doc, &n.dict), Some(Kind::Text | Kind::Choice | Kind::List | Kind::Check | Kind::Radio))
                && (all || !doc.dict_at(&n.dict, "AP").has("N"))
        })
        .map(|n| n.field)
        .collect();
    let mut pages = BTreeSet::new();
    for &field in &bare {
        // One that cannot be drawn stays as it is.
        let _ = redraw(doc, field, &mut pages);
    }
    doc.commit(Vec::new());
    !bare.is_empty()
}

/// Takes out what would make another program show something else than the boxes do.
fn settle_form(doc: &mut Doc, pages: &mut BTreeSet<u32>) -> Result<(), Refused> {
    let Some(form) = form_dict(doc) else { return Ok(()) };
    if matches!(doc.at(&form, "NeedAppearances"), Obj::Bool(true)) {
        // Programs would draw every box their own way: the ones without a look get ours, and the wish goes.
        let bare: BTreeSet<Id> = nodes(doc)
            .iter()
            .filter(|n| {
                matches!(kind_of(doc, &n.dict), Some(Kind::Text | Kind::Choice | Kind::List)) && !doc.dict_at(&n.dict, "AP").has("N")
            })
            .map(|n| n.field)
            .collect();
        for field in bare {
            redraw(doc, field, pages)?;
        }
    }
    change_form(doc, |form| {
        // The other kind of form some files hold beside this one still has the old values.
        for key in ["XFA", "NeedAppearances"] {
            form.remove(key);
        }
    });
    if doc.root().has("NeedsRendering") {
        let root = doc.root_id();
        doc.change(root, |d| {
            d.remove("NeedsRendering");
        });
    }
    Ok(())
}

/// Changes the form's own dictionary, wherever it is; nothing is written when it stays the same.
pub(crate) fn change_form(doc: &mut Doc, f: impl FnOnce(&mut Dict)) {
    let root = doc.root_id();
    let holder = doc.root().get("AcroForm").and_then(Obj::id).unwrap_or(root);
    let mut object = doc.get(holder);
    let form = if holder == root { object.dict_mut().and_then(|d| d.get_mut("AcroForm")).and_then(Obj::dict_mut) } else { object.dict_mut() };
    let Some(form) = form else { return };
    let before = form.clone();
    f(form);
    if *form != before {
        doc.set(holder, object);
    }
}

fn set_value(doc: &mut Doc, field: Id, value: Obj) {
    doc.change(field, |d| {
        // A formatted copy of the text would show in place of the new one.
        d.remove("RV");
        if value.is_null() {
            d.remove("V");
        } else {
            d.set("V", value);
        }
    });
}

/// Every box of the field shows `state` when it has it, and off otherwise.
fn set_state(doc: &mut Doc, all: &[Node], field: Id, state: &[u8]) {
    doc.change(field, |d| d.set("V", Obj::Name(state.to_vec())));
    for node in all.iter().filter(|n| n.field == field) {
        let has = on_state(doc, &node.dict).is_none_or(|on| on == state);
        let shown = if has { state.to_vec() } else { b"Off".to_vec() };
        doc.change(node.id, |d| d.set("AS", Obj::Name(shown)));
    }
}

/// Works out the fields that follow from others, in the order the form gives.
fn calculate(doc: &mut Doc, pages: &mut BTreeSet<u32>) -> Result<(), Refused> {
    let Some(form) = form_dict(doc) else { return Ok(()) };
    let all = nodes(doc);
    let order: Vec<Id> = doc.at(&form, "CO").array().unwrap_or_default().iter().filter_map(Obj::id).collect();
    if order.is_empty() {
        return Ok(());
    }
    for id in order {
        let Some(node) = all.iter().find(|n| n.field == id || n.id == id) else { continue };
        let Some(formula) = calculation(doc, &node.dict) else { continue };
        let value_of = |name: &str| {
            let mut found: Vec<f64> = Vec::new();
            let mut seen = HashSet::new();
            for n in all.iter().filter(|n| n.name == name || n.name.strip_prefix(name).is_some_and(|r| r.starts_with('.'))) {
                if seen.insert(n.field) {
                    let dict = doc.get(n.field).dict().cloned().unwrap_or_default();
                    let text = values(doc, &dict).into_iter().next().unwrap_or_default();
                    found.push(crate::format::parse_number(&text).unwrap_or(0.0));
                }
            }
            found
        };
        let text = crate::format::plain_number(formula.result(&value_of));
        let old = values(doc, &doc.get(node.field).dict().cloned().unwrap_or_default());
        if old.first().map(String::as_str) != Some(&text) {
            let field = node.field;
            set_value(doc, field, Obj::text(&text));
            redraw(doc, field, pages)?;
        }
    }
    Ok(())
}

/// Draws every box of a field again.
pub(crate) fn redraw(doc: &mut Doc, field: Id, pages: &mut BTreeSet<u32>) -> Result<(), Refused> {
    let Some(form) = form_dict(doc) else { return Ok(()) };
    let places = places(doc);
    for node in nodes(doc).into_iter().filter(|n| n.field == field) {
        if let Some(&page) = places.get(&node.id.0) {
            pages.insert(page);
        }
        match kind_of(doc, &node.dict) {
            Some(Kind::Text | Kind::Choice | Kind::List) => draw_box(doc, &form, &node).map_err(Refused::Failed)?,
            Some(kind @ (Kind::Check | Kind::Radio)) if on_state(doc, &node.dict).is_none() => draw_tick(doc, &node, kind),
            _ => {}
        }
    }
    Ok(())
}

/// The size of the box, its quarter turns and the width of its line.
fn measure(doc: &Doc, dict: &Dict) -> (f64, f64, i64, f64) {
    let r = doc.numbers_at(dict, "Rect");
    let (w, h) = if r.len() == 4 { ((r[2] - r[0]).abs(), (r[3] - r[1]).abs()) } else { (0.0, 0.0) };
    let looks = doc.dict_at(dict, "MK");
    let turns = doc.at(&looks, "R").int().unwrap_or(0).rem_euclid(360) / 90;
    let line = doc.at(&doc.dict_at(dict, "BS"), "W").number();
    let line = line.or_else(|| doc.numbers_at(dict, "Border").get(2).copied()).unwrap_or(1.0).clamp(0.0, 12.0);
    if turns % 2 == 1 { (h, w, turns, line) } else { (w, h, turns, line) }
}

fn color_op(values: &[f64], stroke: bool) -> Vec<u8> {
    let op: &[u8] = match (values.len(), stroke) {
        (1, false) => b"g",
        (3, false) => b"rg",
        (4, false) => b"k",
        (1, true) => b"G",
        (3, true) => b"RG",
        (4, true) => b"K",
        _ => return Vec::new(),
    };
    let mut out = Vec::new();
    for v in values {
        crate::object::write_real(*v, &mut out);
        out.push(b' ');
    }
    out.extend_from_slice(op);
    out.push(b'\n');
    out
}

/// The fill and the edge the form gives the box.
fn background(doc: &Doc, dict: &Dict, w: f64, h: f64, line: f64) -> Vec<u8> {
    let looks = doc.dict_at(dict, "MK");
    let mut out = Vec::new();
    let fill = color_op(&doc.numbers_at(&looks, "BG"), false);
    if !fill.is_empty() {
        out.extend_from_slice(b"q ");
        out.extend(fill);
        out.extend_from_slice(format!("0 0 {w:.2} {h:.2} re f Q\n").as_bytes());
    }
    let edge = color_op(&doc.numbers_at(&looks, "BC"), true);
    if !edge.is_empty() && line > 0.0 {
        let style = doc.dict_at(dict, "BS");
        out.extend_from_slice(b"q ");
        out.extend(edge);
        out.extend_from_slice(format!("{line:.2} w ").as_bytes());
        if style.is("S", "D") {
            out.extend_from_slice(b"[3] 0 d ");
        }
        if style.is("S", "U") {
            out.extend_from_slice(format!("0 {y:.2} m {w:.2} {y:.2} l S Q\n", y = line / 2.0).as_bytes());
        } else {
            out.extend_from_slice(
                format!("{a:.2} {a:.2} {:.2} {:.2} re S Q\n", w - line, h - line, a = line / 2.0).as_bytes(),
            );
        }
    }
    out
}

fn turned(turns: i64, w: f64, h: f64) -> Option<Obj> {
    Some(numbers(&match turns {
        1 => [0.0, 1.0, -1.0, 0.0, h, 0.0],
        2 => [-1.0, 0.0, 0.0, -1.0, w, h],
        3 => [0.0, -1.0, 1.0, 0.0, 0.0, w],
        _ => return None,
    }))
}

fn form_object(w: f64, h: f64, turns: i64, resources: Dict) -> Dict {
    let mut form = Dict::new()
        .with("Type", "XObject")
        .with("Subtype", "Form")
        .with("BBox", numbers(&[0.0, 0.0, w, h]))
        .with("Resources", resources);
    if let Some(m) = turned(turns, w, h) {
        form.set("Matrix", m);
    }
    form
}

fn draw_box(doc: &mut Doc, form: &Dict, node: &Node) -> Result<(), String> {
    let kind = kind_of(doc, &node.dict);
    let flags = kind.map_or(0, |k| flags_of(doc, &node.dict, k));
    let (w, h, turns, line) = measure(doc, &node.dict);
    if w <= 0.0 || h <= 0.0 {
        return Ok(());
    }
    let mut style = style(doc, form, &node.dict);
    style.align = align_of(doc, form, &node.dict);
    let held = values(doc, &node.dict);
    let shown = |v: &String| {
        let options = options(doc, &node.dict);
        options.iter().find(|(kept, _)| kept == v).map_or_else(|| v.clone(), |(_, s)| s.clone())
    };
    let mut content = background(doc, &node.dict, w, h, line);
    let mut resources = Dict::new();
    let edge = if doc.dict_at(&node.dict, "MK").has("BC") { line } else { 0.0 };
    if kind == Some(Kind::List) {
        draw_list(doc, node, &mut style, (w, h, edge), &held, &mut content, &mut resources)?;
    } else {
        let mut text = held.first().map(shown).unwrap_or_default();
        if kind == Some(Kind::Text) {
            if let Some(format) = script(doc, &node.dict, "F").and_then(|s| Format::read(&s))
                && !text.is_empty()
            {
                let (formatted, red) = format.show(&text);
                text = formatted;
                if red {
                    style.ink = b"1 0 0 rg".to_vec();
                    style.rgb = [1.0, 0.0, 0.0];
                }
            }
            if flags & PASSWORD != 0 {
                text = "*".repeat(text.chars().count());
            }
        }
        if !text.is_empty() {
            let cells = (flags & CELLS != 0).then(|| doc.at(&node.dict, "MaxLen").int().and_then(|v| usize::try_from(v).ok())).flatten();
            let frame = Frame { width: w, height: h, pad: edge.max(1.0) * 2.0, lines: flags & LINES != 0, cells, shrink: true };
            let drawn = draw(doc, &text, &style, &frame)?;
            content.extend_from_slice(b"/Tx BMC ");
            content.extend(drawn.content);
            content.extend_from_slice(b" EMC");
            resources = drawn.resources;
        }
    }
    let look = doc.add(packed(form_object(w, h, turns, resources), content));
    doc.change(node.id, |d| d.set("AP", Dict::new().with("N", look)));
    Ok(())
}

fn draw_list(
    doc: &mut Doc, node: &Node, style: &mut Style, (w, h, edge): (f64, f64, f64), held: &[String], content: &mut Vec<u8>,
    resources: &mut Dict,
) -> Result<(), String> {
    if style.size <= 0.0 {
        style.size = 12.0;
    }
    let row = style.size * 1.15;
    let all = options(doc, &node.dict);
    let first = all.iter().position(|(kept, _)| held.contains(kept)).unwrap_or(0);
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let fits = ((h / row).floor() as usize).max(1);
    let top = if first < fits { 0 } else { first };
    let mut fonts = Dict::new();
    let mut objects = Dict::new();
    for (i, (kept, shown)) in all.iter().skip(top).take(fits + 1).enumerate() {
        let y = h - edge - (i + 1) as f64 * row;
        if held.contains(kept) {
            content.extend_from_slice(format!("q 0.6 0.757 0.855 rg {edge:.2} {y:.2} {:.2} {row:.2} re f Q\n", w - 2.0 * edge).as_bytes());
        }
        let drawn = draw(doc, shown, style, &Frame { width: w, height: row, pad: edge.max(1.0) * 2.0, ..Frame::default() })?;
        // Each shaped row is a drawing of its own; the rows of one font share it.
        let mut own = drawn.content;
        if let Some(Obj::Dict(x)) = drawn.resources.get("XObject")
            && let Some(id) = x.get("Text")
        {
            let name = format!("Text{i}");
            objects.set(&name, id.clone());
            own = format!("q /{name} Do Q").into_bytes();
        }
        if let Some(Obj::Dict(f)) = drawn.resources.get("Font") {
            fonts = f.clone();
        }
        content.extend_from_slice(format!("q 0 0 {w:.2} {h:.2} re W n 1 0 0 1 0 {y:.2} cm ").as_bytes());
        content.extend(own);
        content.extend_from_slice(b" Q\n");
    }
    if !fonts.0.is_empty() {
        resources.set("Font", fonts);
    }
    if !objects.0.is_empty() {
        resources.set("XObject", objects);
    }
    Ok(())
}

/// A box that never had a look: a tick or a dot of our own, on and off.
pub(crate) fn draw_tick(doc: &mut Doc, node: &Node, kind: Kind) {
    let (w, h, turns, line) = measure(doc, &node.dict);
    let off = if kind == Kind::Radio { ring(doc, &node.dict, w, h, line) } else { background(doc, &node.dict, w, h, line) };
    let mut on = off.clone();
    on.extend(tick(w, h, kind == Kind::Radio));
    let state = doc.at(&node.dict, "AS").name().filter(|n| *n != b"Off").map_or_else(|| b"Yes".to_vec(), <[u8]>::to_vec);
    let on = doc.add(packed(form_object(w, h, turns, Dict::new()), on));
    let off = doc.add(packed(form_object(w, h, turns, Dict::new()), off));
    let mut looks = Dict::new().with("Off", off);
    looks.set(&String::from_utf8_lossy(&state), on);
    doc.change(node.id, |d| d.set("AP", Dict::new().with("N", looks)));
}

/// The same for a radio button, which is round.
fn ring(doc: &Doc, dict: &Dict, w: f64, h: f64, line: f64) -> Vec<u8> {
    let looks = doc.dict_at(dict, "MK");
    let (fill, edge) = (color_op(&doc.numbers_at(&looks, "BG"), false), color_op(&doc.numbers_at(&looks, "BC"), true));
    let (paint, line): (&[u8], f64) = match (fill.is_empty(), edge.is_empty() || line <= 0.0) {
        (true, true) => return Vec::new(),
        (true, false) => (b"S", line),
        (false, true) => (b"f", 0.0),
        (false, false) => (b"B", line),
    };
    let (cx, cy, r) = (w / 2.0, h / 2.0, (w.min(h) - line) / 2.0);
    let k = r * 0.5523;
    let mut out = b"q ".to_vec();
    out.extend(fill);
    out.extend(edge);
    out.extend_from_slice(format!(
        "{line:.2} w {:.2} {cy:.2} m {:.2} {:.2} {:.2} {:.2} {cx:.2} {:.2} c {:.2} {:.2} {:.2} {:.2} {:.2} {cy:.2} c \
         {:.2} {:.2} {:.2} {:.2} {cx:.2} {:.2} c {:.2} {:.2} {:.2} {:.2} {:.2} {cy:.2} c h ",
        cx + r, cx + r, cy + k, cx + k, cy + r, cy + r, cx - k, cy + r, cx - r, cy + k, cx - r, cx - r, cy - k, cx - k,
        cy - r, cy - r, cx + k, cy - r, cx + r, cy - k, cx + r,
    ).as_bytes());
    out.extend_from_slice(paint);
    out.extend_from_slice(b" Q\n");
    out
}

/// The operators of a tick, or of a radio button's dot, in the middle of a box.
#[must_use]
pub fn tick(w: f64, h: f64, dot: bool) -> Vec<u8> {
    let side = w.min(h);
    let (cx, cy) = (w / 2.0, h / 2.0);
    if dot {
        let r = side * 0.25;
        let k = r * 0.5523;
        return format!(
            "q 0 g {:.2} {cy:.2} m {:.2} {:.2} {:.2} {:.2} {cx:.2} {:.2} c {:.2} {:.2} {:.2} {:.2} {:.2} {cy:.2} c \
             {:.2} {:.2} {:.2} {:.2} {cx:.2} {:.2} c {:.2} {:.2} {:.2} {:.2} {:.2} {cy:.2} c f Q",
            cx + r, cx + r, cy + k, cx + k, cy + r, cy + r, cx - k, cy + r, cx - r, cy + k, cx - r, cx - r, cy - k, cx - k,
            cy - r, cy - r, cx + k, cy - r, cx + r, cy - k, cx + r,
        )
        .into_bytes();
    }
    format!(
        "q 0 G {:.2} w 1 J 1 j {:.2} {:.2} m {:.2} {:.2} l {:.2} {:.2} l S Q",
        side * 0.11, cx - side * 0.27, cy + side * 0.01, cx - side * 0.08, cy - side * 0.19, cx + side * 0.28, cy + side * 0.24,
    )
    .into_bytes()
}
