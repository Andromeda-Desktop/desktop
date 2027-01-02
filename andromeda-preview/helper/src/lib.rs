//! Per-file decoder for `andromeda-preview` (docs/search.md §5). It parses untrusted files, so it runs
//! confined (see [`sandbox`]) and talks to the window only through the socket on fd 3.

mod card;
pub mod compare;
pub mod copy;
pub mod decode;
mod edit;
mod flow;
pub mod font;
mod hide;
mod links;
mod making;
pub mod media;
pub mod office;
mod old;
mod outline;
mod page_edit;
mod pages;
pub mod paper;
pub mod proto;
mod remarks;
pub mod scans;
mod seal;
pub mod select;
pub mod sheet;
pub mod turn;
pub mod word;
pub mod words;
pub mod system_fonts;
pub use andromeda_sandbox as sandbox;

use proto::{
    ERR_BAD_REQUEST, KIND_TEXT, Msg, OP_AUDIO, OP_COVER, OP_FIND, OP_FRAME, OP_INFO, OP_INFO_REPLY, OP_LINKS, OP_OUTLINE, OP_RELEASE, OP_RENDER,
    OP_RENDER_TILE, OP_SELECT, OP_TAGS, OP_TEXT,
};
use rustix::fd::{AsFd, BorrowedFd};
use std::fs::File;

pub enum Source {
    Text(File),
    /// "Save a copy", before the window sends the document and after.
    Copy(Option<copy::Copying>),
    /// Two versions of a document, as they come.
    Compare(Option<compare::Opening>),
    OpeningPdf(File),
    Pdf(decode::Pdf),
    /// A Word file, before the first request and after.
    OpeningWord(File),
    Word(Box<word::WordFile>),
    /// An Excel file with its name, before the first request and after.
    OpeningSheet(String, File),
    Sheet(Box<sheet::SheetFile>),
    Media(media::Media),
    Font(font::Font),
}

/// Answers requests until the window closes the socket.
///
/// # Errors
/// A socket error.
pub fn serve(sock: BorrowedFd<'_>, mut source: Source) -> std::io::Result<()> {
    while let Some((req, mut payload, req_fd)) = proto::recv_with(sock)? {
        if let Source::OpeningPdf(file) = source {
            let opened = if req.op == OP_INFO {
                let result = decode::Pdf::open_with_password(file, &payload);
                payload.fill(0);
                std::hint::black_box(&payload);
                result
            } else {
                decode::Pdf::open_with_password(file, &[])
            };
            match opened {
                Ok(pdf) => source = Source::Pdf(pdf),
                Err((code, detail)) => {
                    proto::send_with(sock, &Msg::error(code), detail.as_bytes(), &[])?;
                    return Ok(());
                }
            }
        }
        if let Source::OpeningWord(file) = source {
            let opened = word::WordFile::open(file, if req.op == OP_INFO { &payload } else { &[] });
            payload.fill(0);
            std::hint::black_box(&payload);
            match opened {
                Ok(word) => source = Source::Word(Box::new(word)),
                Err(code) => {
                    proto::send(sock, &Msg::error(code), None)?;
                    return Ok(());
                }
            }
        }
        if let Source::OpeningSheet(name, file) = source {
            let opened = sheet::SheetFile::open(&name, file, if req.op == OP_INFO { &payload } else { &[] });
            payload.fill(0);
            std::hint::black_box(&payload);
            match opened {
                Ok(sheet) => source = Source::Sheet(Box::new(sheet)),
                Err(code) => {
                    proto::send(sock, &Msg::error(code), None)?;
                    return Ok(());
                }
            }
        }
        // No reply: the window asks for its pages again after it.
        if let (Source::Pdf(pdf), proto::OP_PAPER) = (&mut source, req.op) {
            pdf.set_paper(paper::Paper::from_wire(req.a));
            continue;
        }
        if let Source::Word(word) = &mut source {
            if req.op == proto::OP_PAPER {
                word.set_paper(paper::Paper::from_wire(req.a));
                continue;
            }
            let writes = matches!(req.op, proto::OP_SAVE | proto::OP_UNDO | proto::OP_REDO | proto::OP_PEN_CHANGE);
            match if writes { word.change(&req, req_fd) } else { word.answer(&req, &payload) } {
                Ok((msg, fd)) => proto::send(sock, &msg, fd.as_ref().map(AsFd::as_fd))?,
                Err(code) => proto::send(sock, &Msg::error(code), None)?,
            }
            continue;
        }
        if let Source::Sheet(sheet) = &mut source {
            if req.op == proto::OP_PAPER {
                sheet.set_paper(paper::Paper::from_wire(req.a));
                continue;
            }
            match sheet.answer(&req, req_fd) {
                Ok((msg, fd)) => proto::send(sock, &msg, fd.as_ref().map(AsFd::as_fd))?,
                Err(code) => proto::send(sock, &Msg::error(code), None)?,
            }
            continue;
        }
        if let Source::Media(m) = &mut source {
            match req.op {
                OP_AUDIO => match m.start_audio(req_fd) {
                    Ok(msg) => proto::send(sock, &msg, None)?,
                    Err(code) => proto::send(sock, &Msg::error(code), None)?,
                },
                proto::OP_PEAKS => match m.peaks(req.a) {
                    Ok((msg, fd)) => proto::send(sock, &msg, Some(fd.as_fd()))?,
                    Err(code) => proto::send(sock, &Msg::error(code), None)?,
                },
                OP_TAGS | OP_COVER => match if req.op == OP_TAGS { m.tag_text() } else { m.cover() } {
                    Ok((msg, fd)) => proto::send(sock, &msg, Some(fd.as_fd()))?,
                    Err(code) => proto::send(sock, &Msg::error(code), None)?,
                },
                // Releases get no reply: the window sends them as it drops frames.
                OP_RELEASE => m.release(req.a),
                OP_INFO => proto::send(sock, &m.info(), None)?,
                OP_FRAME => match m.next_frame() {
                    Ok(f) => {
                        let fds: Vec<_> = f.fds.iter().map(AsFd::as_fd).collect();
                        proto::send_with(sock, &f.msg, &f.payload, &fds)?;
                    }
                    Err(code) => proto::send(sock, &Msg::error(code), None)?,
                },
                _ => proto::send(sock, &Msg::error(ERR_BAD_REQUEST), None)?,
            }
            continue;
        }
        if let Source::Compare(held) = &mut source {
            let reply = match (held.as_mut(), req.op) {
                (_, proto::OP_COMPARE_OPEN) => compare::Comparing::open(held, req_fd).map(|m| (m, None)),
                (Some(compare::Opening::Both(c)), proto::OP_COMPARE) => c.reply(None),
                (Some(compare::Opening::Both(c)), proto::OP_COMPARE_LOOK) => c.reply(Some(req.a)),
                _ => Err(ERR_BAD_REQUEST),
            };
            match reply {
                Ok((msg, fd)) => proto::send(sock, &msg, fd.as_ref().map(AsFd::as_fd))?,
                Err(code) => proto::send(sock, &Msg::error(code), None)?,
            }
            continue;
        }
        if let Source::Copy(copying) = &mut source {
            let reply = match (copying.as_mut(), req.op) {
                (_, proto::OP_COPY_OPEN) => copy::Copying::open(req_fd).map(|(opened, msg, fd)| {
                    *copying = Some(opened);
                    (msg, fd)
                }),
                (Some(c), proto::OP_COPY_MAKE) => {
                    let made = c.make(&payload).map(|m| (m, None));
                    payload.fill(0);
                    std::hint::black_box(&payload);
                    made
                }
                (Some(c), proto::OP_COPY_HIDE) => c.hide(req_fd).map(|m| (m, None)),
                (Some(c), proto::OP_COPY_CROP) => c.crop(req.a == 1, req.b, req.c, req.d).map(|(m, fd)| (m, Some(fd))),
                (Some(c), proto::OP_COPY_SAVE) => c.save(req_fd).map(|m| (m, None)),
                (Some(c), proto::OP_COPY_INSIDE) => c.inside(req.b, req.c),
                (Some(c), proto::OP_COPY_LIFT) => c.lift(req.a, req_fd).map(|m| (m, None)),
                (Some(c), proto::OP_COPY_PICTURE) => c.picture(req.a, req.b, req.c == 1, req_fd).map(|m| (m, None)),
                (Some(c), proto::OP_COPY_OFFICE) => c.office(req.a, req.b, req.c, req_fd),
                (Some(c), proto::OP_COPY_FAR) => c.tell(req_fd).map(|m| (m, None)),
                (Some(c), proto::OP_COPY_WORDS) => Ok((c.words(req.b, req.c), None)),
                _ => Err(ERR_BAD_REQUEST),
            };
            match reply {
                Ok((msg, fd)) => proto::send(sock, &msg, fd.as_ref().map(AsFd::as_fd))?,
                Err(code) => proto::send(sock, &Msg::error(code), None)?,
            }
            continue;
        }
        let reply = match (&mut source, req.op) {
            (Source::Text(_), OP_INFO) => Ok((Msg::new(OP_INFO_REPLY, KIND_TEXT, 1, 0, 0), None)),
            (Source::Text(file), proto::OP_CARD) => card::reply(file, req.a).map(|(m, fd)| (m, Some(fd))),
            (Source::Text(file), OP_TEXT) => decode::text_reply(file).map(|(m, fd)| (m, Some(fd))),
            (Source::Pdf(pdf), OP_INFO) => Ok((pdf.info(), None)),
            (Source::Pdf(pdf), proto::OP_SIZES) => pdf.sizes(req.a).map(|(m, fd)| (m, Some(fd))),
            (Source::Pdf(pdf), OP_RENDER) => pdf.render(req.a, req.b, req.c).map(|(m, fd)| (m, Some(fd))),
            (Source::Pdf(pdf), OP_RENDER_TILE) => {
                pdf.render_tile(req.a, req.b, req.c, req.d, req.e >> 16, req.e & 0xFFFF).map(|(m, fd)| (m, Some(fd)))
            }
            (Source::Pdf(pdf), OP_FIND) => pdf.find(req.a, &payload),
            (Source::Pdf(pdf), proto::OP_HIDE_FIND) => pdf.finds(req.a, &payload),
            (Source::Pdf(pdf), OP_LINKS) => pdf.links(req.a),
            (Source::Pdf(pdf), proto::OP_LINK_SET) => pdf.set_link(req.a, req.b, req.c, req.d, req_fd),
            (Source::Pdf(pdf), proto::OP_LINK_REMOVE) => pdf.drop_link(req.b),
            (Source::Pdf(pdf), OP_OUTLINE) => pdf.outline(),
            (Source::Pdf(pdf), proto::OP_OUTLINE_SET) => pdf.set_outline(req_fd),
            (Source::Pdf(pdf), proto::OP_HEADINGS) => pdf.headings(req.a),
            (Source::Pdf(pdf), proto::OP_FLOW) => pdf.flow(req.a),
            (Source::Pdf(pdf), proto::OP_FLOWING) => pdf.flowing(req.a),
            (Source::Pdf(pdf), OP_SELECT) => pdf.select(req.a, req.b, &payload),
            (Source::Pdf(pdf), proto::OP_ANNOT_ADD) => pdf.annotate(req.a, req.b, req.c, req_fd),
            (Source::Pdf(pdf), proto::OP_ANNOT_REMOVE) => pdf.remove_annot(req.b),
            (Source::Pdf(pdf), proto::OP_MARKS) => pdf.marks(req.a),
            (Source::Pdf(pdf), proto::OP_ANNOT_PLACE) => pdf.place_annot(req.b, &payload),
            (Source::Pdf(pdf), proto::OP_ANNOT_REWRITE) => pdf.rewrite_annot(req.b, req.c == 1, req_fd),
            (Source::Pdf(pdf), proto::OP_TYPE_AT) => pdf.type_at(req.a, &payload),
            (Source::Pdf(pdf), proto::OP_BLOCKS) => pdf.blocks(req.a),
            (Source::Pdf(pdf), proto::OP_BLOCK_OPEN) => pdf.open_block(req.a, req.b, req.c),
            (Source::Pdf(pdf), proto::OP_BLOCK_WRITE) => pdf.write_block(req_fd),
            (Source::Pdf(pdf), proto::OP_BLOCK_REMOVE) => pdf.remove_block(req.a, req.b, req.c),
            (Source::Pdf(pdf), proto::OP_PICTURE_PLACE) => pdf.place_picture(req.a, req.b, req.c, &payload),
            (Source::Pdf(pdf), proto::OP_PICTURE_SWAP) => pdf.swap_picture(req.a, req.b, req.c, req_fd),
            (Source::Pdf(pdf), proto::OP_PICTURE_ADD) => pdf.add_picture(req.a, req.c, req_fd),
            (Source::Pdf(pdf), proto::OP_ANNOT_TEXT) => pdf.annot_text(req.b),
            (Source::Pdf(pdf), proto::OP_ANNOT_COLOR) => pdf.color_annot(req.b, req.c),
            (Source::Pdf(pdf), proto::OP_ANNOT_SHAPE) => pdf.reshape(req.b, &payload),
            (Source::Pdf(pdf), proto::OP_REMARKS) => pdf.remarks(req.a == 1),
            (Source::Pdf(pdf), proto::OP_REMARK_ANSWER) => pdf.answer(req.b, req_fd),
            (Source::Pdf(pdf), proto::OP_REMARK_DONE) => pdf.finish(req.b, req.c == 1, &payload),
            (Source::Pdf(pdf), proto::OP_FIELDS) => pdf.fields(),
            (Source::Pdf(pdf), proto::OP_FIELD_SET) => pdf.fill(req.b, req_fd),
            (Source::Pdf(pdf), proto::OP_FORM_CLEAR) => pdf.clear_form(),
            (Source::Pdf(pdf), proto::OP_PLACES) => pdf.places(req.a),
            (Source::Pdf(pdf), proto::OP_FIELDS_MAKE) => pdf.make_fields(req.c == 0, req_fd),
            (Source::Pdf(pdf), proto::OP_FIELDS_DROP) => pdf.drop_fields(req_fd),
            (Source::Pdf(pdf), proto::OP_UNDO | proto::OP_REDO) => pdf.step(req.op == proto::OP_UNDO),
            (Source::Pdf(pdf), proto::OP_PAGES_ARRANGE) => pdf.arrange_pages(req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_TURN) => pdf.turn_pages(req.a, req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_BLANK) => pdf.blank_page(req.a),
            (Source::Pdf(pdf), proto::OP_PAGES_PICK) => pdf.pick_pages(req_fd).map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_PAGES_OUT) => pdf.pages_out(req_fd).map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_PAGES_IN) => pdf.pages_in(req.a, (req.b, req.c), req.d, req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_PARTS) => pdf.page_parts(req.b),
            (Source::Pdf(pdf), proto::OP_PAGES_CROP) => pdf.crop_pages(req.a == 1, req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_SIZE) => pdf.size_pages(req.a == 1, req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_NUMBER) => pdf.number_pages(req.a == 1, req_fd),
            (Source::Pdf(pdf), proto::OP_PAGES_WATERMARK) => pdf.watermark_pages(req.a == 1, req_fd),
            (Source::Pdf(pdf), proto::OP_SCAN_MAKE) => pdf.scan_make(req.a),
            (Source::Pdf(pdf), proto::OP_SCAN_ANY) => pdf.scan_any().map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_SCAN_PIXELS) => pdf.scan_pixels().map(|(m, fd)| (m, Some(fd))),
            (Source::Pdf(pdf), proto::OP_SCAN_KEEP) => pdf.scan_keep(req.a, req_fd).map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_SCAN_GO) => pdf.scan_go(req.a == 1),
            (Source::Pdf(pdf), proto::OP_STAMPS) => pdf.stamps(),
            (Source::Pdf(pdf), proto::OP_SEALS) => pdf.seals(req_fd),
            (Source::Pdf(pdf), proto::OP_SEAL_LOOK) => pdf.seal_look(req_fd).map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_SEAL_OUT) => pdf.seal_open(req_fd).map(|m| (m, None)),
            (Source::Pdf(pdf), proto::OP_SEAL_BEFORE) => pdf.as_sealed(req.a, req_fd).map(|m| (m, None)),
            (Source::Font(font), OP_RENDER) => font.specimen(req.b, req.c, req.d, req.e).map(|(m, fd)| (m, Some(fd))),
            (Source::Pdf(pdf), proto::OP_SAVE) => pdf.save(req.a == 1, req_fd).map(|m| (m, None)),
            _ => Err(ERR_BAD_REQUEST),
        };
        match reply {
            Ok((msg, fd)) => proto::send(sock, &msg, fd.as_ref().map(AsFd::as_fd))?,
            Err(code) => proto::send(sock, &Msg::error(code), None)?,
        }
    }
    Ok(())
}
