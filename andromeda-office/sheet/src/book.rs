//! An open workbook: what the window asks of it, in the engine's own commands, and what it has to know after each.

use crate::paint::{Painter, View};
use gridcraft_core::{CellRef, MAX_ROWS, RangeRef, Value};
use gridcraft_engine::display;
use gridcraft_engine::{DocState, Session, Trust};
use gridcraft_model::{HAlign, LineInfo, Underline, VAlign, VertAlign, Visibility, Workbook};
use serde_json::{Value as Json, json};
use std::collections::BTreeMap;
use std::sync::Arc;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// It is locked, and no password or a wrong one came with it.
    Password,
    /// Not an Excel file at all.
    NotSheet,
    Damaged,
}

/// The engine's commands that the window may give: none that reads or writes files, runs what a file brought with it,
/// or is about windows of a program this is not.
const KNOWN: &[&str] = &[
    "cell.", "range.", "edit.", "selection.", "home.", "sheet.", "data.", "insert.", "table.", "chart.", "pivot.", "object.", "shape.", "arrange.",
    "slicer.", "formulas.", "review.", "view.", "pageLayout.", "link.open", "analysis.", "control.", "history.", "draw.", "wordArt.",
];
/// Those that change nothing in the file.
const LOOKS: &[&str] = &[
    "selection.", "sheet.activate", "sheet.next", "sheet.previous", "sheet.read", "cell.get", "edit.find", "edit.goTo", "edit.copy", "edit.cut",
    "edit.selectAll", "edit.clearClipboard", "history.list", "view.zoom",
];
const BARRED: &[&str] = &["data.fromTextCsv", "data.getData", "data.solverLoadModel", "view.newWindow", "insert.picture"];

pub struct Book {
    session: Session,
    painter: Painter,
    /// Goes up with every change, and `lines` with every one of where rows and columns stand.
    turn: u64,
    lines: u64,
    last: Arc<Workbook>,
    /// The formulas know what they depend on.
    ready: bool,
    name: String,
    /// Changes the workbook holds: those that were made less those that were taken back.
    changes: usize,
}

/// A double click on the fill handle fills down as far as the column beside goes: the one before, or else the one after.
fn down_beside(s: &Session, mut with: Json) -> Result<Json, String> {
    let d = s.active().ok_or("no workbook is open")?;
    let from = with.get("source").and_then(Json::as_str).and_then(RangeRef::parse).ok_or("there is nothing to fill from")?;
    let sheet = &d.wb.sheets[d.wb.active_sheet()];
    let filled = |row: u32, col: u32| sheet.value_ref(CellRef { row, col }).is_some_and(|v| !matches!(v, Value::Empty));
    let end = |col: u32| {
        let mut row = from.end.row;
        while row + 1 < MAX_ROWS && filled(row + 1, col) {
            row += 1;
        }
        row
    };
    // Cells that are filled already right below set the end, as in Excel.
    let own = end(from.start.col);
    let before = from.start.col.checked_sub(1).map_or(0, end);
    let last = if own > from.end.row { own } else if before > from.end.row { before } else { end(from.end.col + 1) };
    if last <= from.end.row {
        return Err("There is no filled column beside it to go by.".into());
    }
    with["target"] = json!(RangeRef::new(from.start, CellRef { row: last, col: from.end.col }).a1());
    Ok(with)
}

fn hex(c: gridcraft_model::Color, wb: &Workbook) -> Json {
    c.hex(&wb.theme).map_or(Json::Null, Json::String)
}

impl Book {
    /// Opens a workbook: .xlsx and its kin, .xlsb, .xls, .ods, and .csv, whose fields stay as they are written.
    ///
    /// # Errors
    /// What is wrong with it.
    pub fn open(name: &str, bytes: &[u8], password: Option<&str>) -> Result<Self, Error> {
        use gridcraft_xlsx::{Format, sniff};
        let kind = sniff(bytes);
        let (mut wb, _) = gridcraft_engine::io::open_bytes_with(name, bytes, password, true).map_err(|e| {
            let said = e.to_string();
            if kind == Format::Encrypted {
                Error::Password
            } else if said.contains(gridcraft_engine::io::PASSWORD_REQUIRED) {
                Error::Password
            } else if matches!(kind, Format::Xlsx | Format::Xls | Format::Xlsb | Format::Ods) {
                Error::Damaged
            } else {
                Error::NotSheet
            }
        })?;
        if wb.sheets.is_empty() {
            return Err(Error::Damaged);
        }
        // A program that isn't Excel can leave formulas without their results. Everything else shows as it was saved.
        let blank = wb.sheets.iter().any(|s| s.cells.iter().any(|(_, c)| c.formula.is_some() && c.value.is_empty()));
        let mut calc = gridcraft_calc::Calc::new();
        if blank {
            calc.recalc_all_with_saved_unavailable(&mut wb);
        }
        let _ = gridcraft_engine::cmd::print::look::set_text_width(|style, text| crate::text::width(&style.font, text));
        let mut session = Session::new();
        session.add_document(DocState::with_calc(wb, calc, None, name.to_owned(), Trust::FromFile));
        let last = session.active().map(|d| d.wb.clone()).ok_or(Error::Damaged)?;
        Ok(Self { session, painter: Painter::default(), turn: 1, lines: 1, last, ready: blank, name: name.to_owned(), changes: 0 })
    }

    #[must_use]
    pub fn name(&self) -> &str {
        &self.name
    }

    fn wb(&self) -> Arc<Workbook> {
        self.session.active().map_or_else(|| self.last.clone(), |d| d.wb.clone())
    }

    #[must_use]
    pub fn count(&self) -> usize {
        self.last.sheets.len()
    }

    /// Finds out what each formula depends on. Until then the sheets can be looked at, and the first change waits for it.
    pub fn get_ready(&mut self) {
        if !self.ready {
            self.ready = true;
            if let Some(d) = self.session.active_mut() {
                let wb = d.wb.clone();
                d.calc.rebuild(&wb);
            }
        }
    }

    /// Draws a part of a sheet: blue, green, red, alpha for each pixel.
    pub fn draw(&mut self, sheet: usize, view: View) -> Option<Vec<u8>> {
        let wb = self.wb();
        self.painter.draw(&wb, self.turn, sheet, view)
    }

    /// The places of the photos in a part of a sheet, in its pixels.
    #[must_use]
    pub fn photos(&self, sheet: usize, v: View) -> Vec<[f64; 4]> {
        let Some(sh) = self.last.sheets.get(sheet) else { return Vec::new() };
        sh.images
            .iter()
            .map(|i| {
                let a = &i.anchor;
                let (x, y) = (sh.col_left(a.cell.col) + f64::from(a.dx), sh.row_top(a.cell.row) + f64::from(a.dy));
                [x, y, x + f64::from(a.width), y + f64::from(a.height)].map(|p| p * v.scale)
            })
            .map(|[a, b, c, d]| [a - v.x, b - v.y, c - v.x, d - v.y])
            .filter(|p| p[2] > 0.0 && p[3] > 0.0 && p[0] < f64::from(v.w) && p[1] < f64::from(v.h))
            .collect()
    }

    /// Where the rows and columns of a sheet stand, and which cells are one: the usual height and width, then how many
    /// rows, columns and blocks there are, then a row or column and its size for each that has one of its own, and the
    /// first and last row and column of each block.
    #[must_use]
    pub fn lines(&self, sheet: usize) -> Option<Vec<u8>> {
        let sh = self.last.sheets.get(sheet)?;
        let mut out = Vec::with_capacity(20 + 8 * (sh.rows.len() + sh.cols.len()) + 16 * sh.merges.len());
        out.extend(sh.default_row_height.to_le_bytes());
        out.extend(sh.default_col_width.to_le_bytes());
        let sized = |lines: &BTreeMap<u32, LineInfo>| lines.iter().filter(|(_, i)| i.hidden || i.size.is_some()).map(|(l, i)| (*l, if i.hidden { 0.0 } else { i.size.unwrap_or(0.0) })).collect::<Vec<_>>();
        let (rows, cols) = (sized(&sh.rows), sized(&sh.cols));
        for n in [rows.len(), cols.len(), sh.merges.len()] {
            out.extend((n as u32).to_le_bytes());
        }
        for (line, size) in rows.into_iter().chain(cols) {
            out.extend(line.to_le_bytes());
            out.extend(size.max(0.0).to_le_bytes());
        }
        for m in &sh.merges {
            for v in [m.start.row, m.start.col, m.end.row, m.end.col] {
                out.extend(v.to_le_bytes());
            }
        }
        Some(out)
    }

    /// Gives the engine a command that changes nothing in the file: what is chosen, where the view is, what is found.
    /// What comes back is its own answer, or why it would not.
    ///
    /// # Errors
    /// Words for the person.
    pub fn look(&mut self, id: &str, with: Json) -> Result<Json, String> {
        if !LOOKS.iter().any(|k| id.starts_with(k)) {
            return Err(format!("{id} is not a look"));
        }
        let done = self.session.run(id, with);
        self.look_again();
        done
    }

    /// Makes changes, all of them one step to take back or none. Each comes with what was chosen when it was made.
    ///
    /// # Errors
    /// Words for the person.
    pub fn change(&mut self, all: Vec<(String, Json, Json)>) -> Result<(), String> {
        self.get_ready();
        let before = self.wb();
        let label = all.first().map(|a| a.0.clone()).unwrap_or_default();
        let one = all.len() == 1;
        let run = |s: &mut Session| -> Result<(), String> {
            for (id, with, at) in all {
                if !KNOWN.iter().any(|k| id.starts_with(k)) || BARRED.contains(&id.as_str()) {
                    return Err(format!("{id} is not a command here"));
                }
                if at.is_object() {
                    s.run("selection.set", at)?;
                }
                let with = if id == "edit.autoFill" && with.get("target").is_none() { down_beside(s, with)? } else { with };
                s.run(&id, with)?;
            }
            Ok(())
        };
        let done = if one {
            run(&mut self.session)
        } else {
            let mut why = None;
            let all = self.session.grouped(&label, |s| {
                run(s).map_err(|e| {
                    why = Some(e.clone());
                    gridcraft_engine::EngineError::Other(e)
                })
            });
            all.map_err(|e| why.unwrap_or_else(|| e.to_string()))
        };
        // A full history has as many steps as before.
        if done.is_ok() && !Arc::ptr_eq(&before, &self.wb()) {
            self.changes += 1;
        }
        self.look_again();
        done
    }

    /// Takes the last change back, or makes it again.
    ///
    /// # Errors
    /// There is none.
    pub fn turn_back(&mut self, again: bool) -> Result<(), String> {
        self.session.run(if again { "edit.redo" } else { "edit.undo" }, json!({}))?;
        self.changes = if again { self.changes + 1 } else { self.changes.saturating_sub(1) };
        self.look_again();
        Ok(())
    }

    #[must_use]
    pub fn changes(&self) -> usize {
        self.changes
    }

    fn look_again(&mut self) {
        let now = self.wb();
        if Arc::ptr_eq(&now, &self.last) {
            return;
        }
        let same = now.sheets.len() == self.last.sheets.len()
            && now.sheets.iter().zip(&self.last.sheets).all(|(a, b)| {
                Arc::ptr_eq(a, b)
                    || a.default_row_height == b.default_row_height && a.default_col_width == b.default_col_width && a.merges == b.merges && a.rows == b.rows && a.cols == b.cols
            });
        if !same {
            self.lines += 1;
        }
        self.turn += 1;
        self.last = now;
    }

    /// What the window shows around the sheet: the sheets, what is chosen, what is in the cell and how it looks.
    #[must_use]
    pub fn state(&self) -> Json {
        let Some(d) = self.session.active() else { return Json::Null };
        let wb = &d.wb;
        let si = wb.active_sheet();
        let sheets: Vec<Json> = wb
            .sheets
            .iter()
            .map(|s| {
                let used = s.used_range().map_or(CellRef::default(), |u| u.end);
                json!({
                    "name": s.name,
                    "hidden": s.visibility != Visibility::Visible,
                    "color": s.tab_color.map_or(Json::Null, |c| hex(c, wb)),
                    "freeze": s.freeze.map_or([0, 0], |f| [f.0, f.1]),
                    "headings": s.show_headings,
                    "zoom": s.zoom,
                    "used": [used.row, used.col],
                    "top": [s.view_top_left.row, s.view_top_left.col],
                    "guarded": s.is_protected(),
                })
            })
            .collect();
        let sel = &d.selection;
        let cell = |c: CellRef| json!([c.row, c.col]);
        let range = |r: &RangeRef| json!([r.start.row, r.start.col, r.end.row, r.end.col]);
        let mut out = json!({
            "turn": self.turn,
            "lines": self.lines,
            "sheet": si,
            "sheets": sheets,
            "active": cell(sel.active),
            "chosen": sel.ranges.iter().map(range).collect::<Vec<_>>(),
            "changed": d.is_dirty(),
            "undo": d.undo.last().map(|e| e.label.clone()),
            "redo": d.redo.last().map(|e| e.label.clone()),
            "undos": d.undo.len(),
            "mark": self.session.clipboard.as_ref().and_then(|c| (c.doc_uid == d.uid).then(|| json!({"sheet": c.sheet, "range": range(&c.range), "cut": c.cut}))),
        });
        if let (Some(sh), Json::Object(out)) = (wb.sheets.get(si), &mut out) {
            let at = sel.active;
            let hidden = display::formula_hidden(wb, sh, at);
            out.insert("text".into(), if hidden { json!("") } else { json!(display::edit_text(wb, sh, at)) });
            out.insert("shown".into(), json!(display::cell_text(wb, sh, at)));
            out.insert("formula".into(), json!(!hidden && sh.cell(at).is_some_and(|c| c.formula.is_some())));
            out.insert("number".into(), json!(matches!(sh.value_ref(at), Some(Value::Number(_)))));
            let style = wb.styles.get(sh.style_id(at));
            let f = &style.font;
            out.insert(
                "looks".into(),
                json!({
                    "bold": f.bold,
                    "italic": f.italic,
                    "underline": f.underline != Underline::None,
                    "strike": f.strike,
                    "raised": match f.vert { VertAlign::Baseline => 0, VertAlign::Superscript => 1, VertAlign::Subscript => 2 },
                    "font": f.name,
                    "size": f.size,
                    "color": hex(f.color, wb),
                    "fill": if style.fill.pattern == gridcraft_model::PatternType::None { Json::Null } else { hex(style.fill.fg, wb) },
                    "side": match style.align.h {
                        HAlign::General => "",
                        HAlign::Left => "left",
                        HAlign::Center => "center",
                        HAlign::Right => "right",
                        HAlign::Fill => "fill",
                        HAlign::Justify => "justify",
                        HAlign::CenterAcross => "across",
                        HAlign::Distributed => "spread",
                    },
                    "upright": match style.align.v { VAlign::Top => "top", VAlign::Center => "middle", VAlign::Bottom => "bottom", VAlign::Justify => "justify", VAlign::Distributed => "spread" },
                    "wrap": style.align.wrap,
                    "format": style.num_fmt.as_str(),
                    "merged": sh.merge_at(at).is_some(),
                    "locked": style.protection.locked,
                }),
            );
            if !sel.is_single_cell() && !sel.is_one_merged_cell(sh) {
                let s = display::stats(sh, &sel.ranges);
                let code = style.num_fmt.as_str();
                let say = |n: f64| display::value_text_as(wb, &Value::Number(n), if code == "@" { "General" } else { code });
                out.insert(
                    "sum".into(),
                    json!({
                        "count": s.count,
                        "numbers": s.numeric,
                        "sum": (s.numeric > 0).then(|| say(s.sum)),
                        "average": s.average.map(say),
                        "min": (s.numeric > 0).then(|| say(s.min)),
                        "max": (s.numeric > 0).then(|| say(s.max)),
                    }),
                );
            }
        }
        out
    }

    /// Everything is as it was saved now.
    pub fn saved(&mut self) {
        if let Some(d) = self.session.active_mut() {
            d.saved = d.wb.clone();
        }
    }
}
