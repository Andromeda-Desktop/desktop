//! An Excel file, opened, calculated and drawn by our own engine (`andromeda-office`). A sheet has no pages: the window
//! asks for the parts of it that it shows, and gives the engine's commands by name.

use crate::decode::{MAX_TILE, sealed};
use crate::paper::Paper;
use crate::proto::{
    ERR_BAD_REQUEST, ERR_DAMAGED, ERR_DECODE, ERR_NOT_PDF, ERR_PASSWORD, ERR_RANGE, ERR_TOO_LARGE, ERR_VALUE, KIND_SHEET, Msg,
    OP_EDIT_REPLY, OP_INFO, OP_INFO_REPLY, OP_PAGE, OP_REDO, OP_SHEET, OP_SHEET_CHANGE, OP_UNDO, OP_SHEET_LINES, OP_SHEET_LINES_REPLY, OP_SHEET_READY, OP_SHEET_REPLY, OP_SHEET_TILE,
};
use crate::word::Reply;
use andromeda_sheet::book::{Book, Error};
use andromeda_sheet::paint::View;
use rustix::fd::OwnedFd;
use serde_json::{Value as Json, json};
use std::fs::File;
use std::io::Read;

/// A larger file is no workbook that somebody made.
const MAX_FILE: u64 = 1 << 30;
/// The most that goes in at once.
const MAX_ASKED: u64 = 64 << 20;

pub struct SheetFile {
    book: Book,
    paper: Paper,
    /// Why the last change was not made.
    refused: Option<String>,
}

fn number(value: usize) -> u32 {
    u32::try_from(value).unwrap_or(u32::MAX)
}

impl SheetFile {
    /// `name` tells how a file without a mark of its own is read: .csv or .tsv.
    ///
    /// # Errors
    /// `ERR_PASSWORD` for a locked file, `ERR_NOT_PDF` for one that is no Excel file, `ERR_DAMAGED` for a broken one.
    pub fn open(name: &str, file: File, password: &[u8]) -> Result<Self, u32> {
        let password = match password {
            [] => None,
            _ => Some(std::str::from_utf8(password).map_err(|_| ERR_BAD_REQUEST)?),
        };
        let mut bytes = Vec::new();
        file.take(MAX_FILE + 1).read_to_end(&mut bytes).map_err(|_| ERR_DECODE)?;
        if bytes.len() as u64 > MAX_FILE {
            return Err(ERR_TOO_LARGE);
        }
        let book = Book::open(name, &bytes, password).map_err(|e| match e {
            Error::Password => ERR_PASSWORD,
            Error::NotSheet => ERR_NOT_PDF,
            Error::Damaged => ERR_DAMAGED,
        })?;
        Ok(Self { book, paper: Paper::White, refused: None })
    }

    pub fn set_paper(&mut self, paper: Paper) {
        self.paper = paper;
    }

    /// Answers a request.
    ///
    /// # Errors
    /// `ERR_*`.
    pub fn answer(&mut self, req: &Msg, fd: Option<OwnedFd>) -> Reply {
        match req.op {
            OP_INFO => Ok((Msg::new(OP_INFO_REPLY, KIND_SHEET, number(self.book.count()), 0, 0), None)),
            OP_SHEET => self.run(fd),
            OP_SHEET_CHANGE | OP_UNDO | OP_REDO => self.change(req, fd),
            OP_SHEET_TILE => self.tile(req),
            OP_SHEET_LINES => {
                let lines = self.book.lines(req.a as usize).ok_or(ERR_RANGE)?;
                Ok((Msg::new(OP_SHEET_LINES_REPLY, req.a, 0, 0, 0), Some(sealed("preview-lines", &lines)?)))
            }
            OP_SHEET_READY => {
                self.book.get_ready();
                Ok((Msg::new(OP_SHEET_REPLY, 0, 0, 0, 0), None))
            }
            _ => Err(ERR_BAD_REQUEST),
        }
    }

    fn asked(fd: OwnedFd) -> Result<Vec<(String, Json, Json)>, u32> {
        let mut body = Vec::new();
        File::from(fd).take(MAX_ASKED + 1).read_to_end(&mut body).map_err(|_| ERR_BAD_REQUEST)?;
        if body.len() as u64 > MAX_ASKED {
            return Err(ERR_TOO_LARGE);
        }
        let asked: Json = serde_json::from_slice(&body).map_err(|_| ERR_BAD_REQUEST)?;
        let all = match asked {
            Json::Array(all) => all,
            one => vec![one],
        };
        all.into_iter()
            .map(|mut one| {
                let id = one.get("do").and_then(Json::as_str).ok_or(ERR_BAD_REQUEST)?.to_owned();
                let with = one.get_mut("with").map_or(json!({}), Json::take);
                let at = one.get_mut("at").map_or(Json::Null, Json::take);
                Ok((id, with, at))
            })
            .collect()
    }

    fn run(&mut self, fd: Option<OwnedFd>) -> Reply {
        let mut out = json!({});
        if let Some(fd) = fd {
            // One after the other; the first that is refused ends it.
            for (id, with, _) in Self::asked(fd)? {
                match self.book.look(&id, with) {
                    Ok(answer) => out["answer"] = answer,
                    Err(why) => {
                        out["refused"] = json!(why);
                        break;
                    }
                }
            }
        }
        if let Some(why) = self.refused.take() {
            out["refused"] = json!(why);
        }
        out["state"] = self.book.state();
        let bytes = serde_json::to_vec(&out).map_err(|_| ERR_DECODE)?;
        Ok((Msg::new(OP_SHEET_REPLY, number(bytes.len()), 0, 0, 0), Some(sealed("preview-sheet", &bytes)?)))
    }

    fn change(&mut self, req: &Msg, fd: Option<OwnedFd>) -> Reply {
        let done = match req.op {
            OP_SHEET_CHANGE => self.book.change(Self::asked(fd.ok_or(ERR_BAD_REQUEST)?)?),
            _ => self.book.turn_back(req.op == OP_REDO),
        };
        if let Err(why) = done {
            self.refused = Some(why);
            return Err(ERR_VALUE);
        }
        Ok((Msg::new(OP_EDIT_REPLY, 0, 0, number(self.book.changes()), 0), None))
    }

    fn tile(&mut self, req: &Msg) -> Reply {
        let (w, h) = (req.d >> 16, req.d & 0xFFFF);
        if w == 0 || h == 0 || w > MAX_TILE || h > MAX_TILE || !(100..=8000).contains(&req.e) {
            return Err(ERR_TOO_LARGE);
        }
        let view = View { scale: f64::from(req.e) / 1000.0, x: f64::from(req.b), y: f64::from(req.c), w, h };
        let mut data = self.book.draw(req.a as usize, view).ok_or(ERR_RANGE)?;
        let stride = w * 4;
        if self.paper != Paper::White {
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let keep: Vec<[usize; 4]> = self
                .book
                .photos(req.a as usize, view)
                .iter()
                .map(|p| [p[0].max(0.0) as usize, p[1].max(0.0) as usize, p[2].min(f64::from(w)) as usize, p[3].min(f64::from(h)) as usize])
                .collect();
            self.paper.apply(&mut data, stride as usize, w as usize, &keep);
        }
        Ok((Msg::new(OP_PAGE, req.a, w, h, stride), Some(sealed("preview-page", &data)?)))
    }
}
