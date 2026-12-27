use andromeda_preview_helper::proto::{
    self, ERR_RANGE, Msg, OP_ANNOT_ADD, OP_ANNOT_COLOR, OP_ANNOT_REMOVE, OP_COPY_CROP, OP_COPY_HIDDEN, OP_COPY_HIDE, OP_COPY_INFO, OP_COPY_MADE, OP_COPY_MAKE, OP_COPY_OPEN, OP_COPY_PICTURE, OP_COPY_SAVE, OP_EDIT_REPLY, OP_FIELD_SET, OP_FIELDS, OP_HIDE_FIND, OP_HIDE_FOUND, OP_MARKS, OP_MARKS_REPLY, OP_BLOCK_OPEN, OP_BLOCK_REMOVE, OP_BLOCK_REPLY, OP_BLOCK_WRITE, OP_BLOCKS, OP_BLOCKS_REPLY, OP_PICTURE_ADD, OP_PICTURE_PLACE,
    OP_REDO, OP_SAVE, OP_SAVED, OP_SEAL_BEFORE, OP_SEAL_LOOK, OP_SEAL_OPEN, OP_SEAL_OUT, OP_SEALS, OP_SEALS_REPLY, OP_UNDO,
};
use command_fds::{CommandFdExt, FdMapping};
use rustix::fd::{AsFd, OwnedFd};
use rustix::net::{AddressFamily, SocketFlags, SocketType};
use std::io::{Read, Seek, SeekFrom, Write};
use std::process::{Child, Command};

const ANNOT_HIGHLIGHT: u32 = andromeda_pdf::marks::Kind::Highlight as u32;
const ANNOT_NOTE: u32 = andromeda_pdf::marks::Kind::Note as u32;
const ANNOT_INK: u32 = andromeda_pdf::marks::Kind::Ink as u32;
const ANNOT_STAMP: u32 = andromeda_pdf::marks::Kind::Stamp as u32;

struct Helper {
    sock: OwnedFd,
    child: Child,
}

impl Helper {
    fn start(path: &std::path::Path) -> Self {
        Self::of_kind("pdf", path)
    }

    fn of_kind(kind: &str, path: &std::path::Path) -> Self {
        let (ours, theirs) =
            rustix::net::socketpair(AddressFamily::UNIX, SocketType::SEQPACKET, SocketFlags::CLOEXEC, None).unwrap();
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_andromeda-preview-helper"));
        cmd.arg(kind).arg(path).env_clear();
        cmd.fd_mappings(vec![FdMapping { parent_fd: theirs, child_fd: 3 }]).unwrap();
        Self { sock: ours, child: cmd.spawn().unwrap() }
    }

    fn ask(&self, msg: Msg, fd: Option<OwnedFd>) -> Msg {
        self.ask_data(msg, fd).0
    }

    fn ask_data(&self, msg: Msg, fd: Option<OwnedFd>) -> (Msg, Option<OwnedFd>) {
        self.ask_with(msg, &[], fd)
    }

    fn ask_with(&self, msg: Msg, payload: &[u8], fd: Option<OwnedFd>) -> (Msg, Option<OwnedFd>) {
        let fds: Vec<_> = fd.iter().map(AsFd::as_fd).collect();
        proto::send_with(self.sock.as_fd(), &msg, payload, &fds).unwrap();
        proto::recv(self.sock.as_fd()).unwrap().expect("helper closed the socket")
    }

    /// The marks of page 1: box, id, kind and colour.
    fn marks(&self) -> Vec<([f32; 4], u32, u32, u32)> {
        let (reply, fd) = self.ask_data(Msg::new(OP_MARKS, 0, 0, 0, 0), None);
        assert_eq!(reply.op, OP_MARKS_REPLY, "error code {}", reply.a);
        let mut bytes = Vec::new();
        if let Some(fd) = fd {
            let mut file = std::fs::File::from(fd);
            file.seek(SeekFrom::Start(0)).unwrap();
            file.read_to_end(&mut bytes).unwrap();
        }
        assert_eq!(bytes.len(), reply.b as usize * 48);
        let word = |r: &[u8], i: usize| u32::from_le_bytes(r[i * 4..i * 4 + 4].try_into().unwrap());
        bytes
            .chunks_exact(48)
            .map(|r| ([0, 1, 2, 3].map(|i| f32::from_bits(word(r, i))), word(r, 4), word(r, 5), word(r, 6)))
            .collect()
    }

    fn save(&self) -> tempfile::NamedTempFile {
        let out = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
        let target = std::fs::OpenOptions::new().write(true).open(out.path()).unwrap();
        assert_eq!(self.ask(Msg::new(OP_SAVE, 0, 0, 0, 0), Some(OwnedFd::from(target))).op, OP_SAVED);
        out
    }
}

impl Drop for Helper {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn body(bytes: &[u8]) -> OwnedFd {
    let mut f = tempfile::tempfile().unwrap();
    f.write_all(bytes).unwrap();
    OwnedFd::from(f)
}

fn f32s(values: &[f32]) -> Vec<u8> {
    values.iter().flat_map(|v| v.to_le_bytes()).collect()
}

fn one_page_pdf() -> tempfile::NamedTempFile {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 200.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    cr.move_to(20.0, 50.0);
    cr.show_text("Sign here").unwrap();
    drop(cr);
    surface.finish();
    file
}

/// The annotations on page 1 of the saved file, read back through poppler: the type, and whether paper shows it.
fn saved_marks(path: &std::path::Path) -> Vec<(poppler::AnnotType, bool)> {
    let doc = poppler::Document::from_file(&glib::filename_to_uri(path, None).unwrap(), None).unwrap();
    doc.page(0)
        .unwrap()
        .annot_mapping()
        .iter()
        .map(|m| {
            use glib::translate::{FromGlib, ToGlibPtr};
            // poppler-rs has no accessor for PopplerAnnotMapping.annot; the mapping owns it while `m` lives.
            #[allow(unsafe_code)]
            unsafe {
                let raw: *const poppler::ffi::PopplerAnnotMapping = m.to_glib_none().0;
                let flags = poppler::ffi::poppler_annot_get_flags((*raw).annot);
                (
                    poppler::AnnotType::from_glib(poppler::ffi::poppler_annot_get_annot_type((*raw).annot)),
                    flags & poppler::ffi::POPPLER_ANNOT_FLAG_PRINT != 0,
                )
            }
        })
        .collect()
}

#[test]
fn annotations_survive_a_save_and_a_removed_one_does_not() {
    let file = one_page_pdf();
    let helper = Helper::start(file.path());

    let mut highlight = 1u32.to_le_bytes().to_vec();
    highlight.extend(f32s(&[20.0, 30.0, 120.0, 55.0]));
    let added = helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_HIGHLIGHT, 0xffd400, 0), Some(body(&highlight)));
    assert_eq!(added.op, OP_EDIT_REPLY, "error code {}", added.a);

    let mut note = f32s(&[200.0, 40.0]);
    note.extend(4u32.to_le_bytes());
    note.extend(b"Asha");
    note.extend_from_slice("Check the date".as_bytes());
    let note_id = helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_NOTE, 0xffd400, 0), Some(body(&note))).b;
    let (reply, fd) = helper.ask_data(Msg::new(proto::OP_ANNOT_TEXT, 0, note_id, 0, 0), None);
    assert_eq!((reply.op, reply.a), (proto::OP_ANNOT_TEXT_REPLY, 14));
    let mut said = String::new();
    let mut file = std::fs::File::from(fd.unwrap());
    file.seek(SeekFrom::Start(0)).unwrap();
    file.read_to_string(&mut said).unwrap();
    assert_eq!(&said[..14], "Check the date");
    let (reply, _) = helper.ask_data(Msg::new(proto::OP_ANNOT_TEXT, 0, added.b, 0, 0), None);
    assert_eq!((reply.op, reply.a), (proto::OP_ANNOT_TEXT_REPLY, 0), "a highlight says nothing by itself");
    assert_eq!(helper.ask(Msg::new(proto::OP_ANNOT_TEXT, 0, 99, 0, 0), None).op, proto::OP_ERROR);

    let mut ink = f32s(&[2.0]);
    ink.extend(1u32.to_le_bytes());
    ink.extend(3u32.to_le_bytes());
    ink.extend(f32s(&[20.0, 150.0, 60.0, 120.0, 100.0, 160.0]));
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_INK, 0x0000ff, 0), Some(body(&ink))).op, OP_EDIT_REPLY);

    let mut stamp = f32s(&[150.0, 120.0, 270.0, 180.0]);
    stamp.extend(2u32.to_le_bytes());
    stamp.extend(2u32.to_le_bytes());
    stamp.extend([0u8, 0, 0, 255].repeat(4));
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_STAMP, 0, 0), Some(body(&stamp))).op, OP_EDIT_REPLY);

    assert_eq!(helper.ask(Msg::new(OP_ANNOT_REMOVE, 0, note_id, 0, 0), None).op, OP_EDIT_REPLY);

    let out = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let target = std::fs::OpenOptions::new().write(true).open(out.path()).unwrap();
    assert_eq!(helper.ask(Msg::new(OP_SAVE, 0, 0, 0, 0), Some(OwnedFd::from(target))).op, OP_SAVED);

    let saved = saved_marks(out.path());
    for kind in [poppler::AnnotType::Highlight, poppler::AnnotType::Ink, poppler::AnnotType::Stamp] {
        assert!(saved.contains(&(kind, true)), "{kind:?} missing, or off the paper, in: {saved:?}");
    }
    assert!(!saved.iter().any(|(kind, _)| *kind == poppler::AnnotType::Text), "the removed note was saved: {saved:?}");
}

#[test]
fn malformed_body_is_refused_and_the_helper_keeps_serving() {
    let file = one_page_pdf();
    let helper = Helper::start(file.path());
    // Says 5 rects, carries one.
    let mut bad = 5u32.to_le_bytes().to_vec();
    bad.extend(f32s(&[0.0, 0.0, 1.0, 1.0]));
    let reply = helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_HIGHLIGHT, 0, 0), Some(body(&bad)));
    assert_eq!(reply.op, proto::OP_ERROR);
    let mut good = 1u32.to_le_bytes().to_vec();
    good.extend(f32s(&[0.0, 0.0, 10.0, 10.0]));
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_HIGHLIGHT, 0, 0), Some(body(&good))).op, OP_EDIT_REPLY);
}

#[test]
fn a_mark_already_in_the_file_changes_colour_goes_and_comes_back() {
    let file = one_page_pdf();
    let first = Helper::start(file.path());
    let mut highlight = 1u32.to_le_bytes().to_vec();
    highlight.extend(f32s(&[20.0, 30.0, 120.0, 55.0]));
    // Twice over the same words: two marks with the same box.
    for rgb in [0x00ff_d400, 0x0000_ff00] {
        let added = first.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_HIGHLIGHT, rgb, 0), Some(body(&highlight)));
        assert_eq!(added.op, OP_EDIT_REPLY);
    }
    let marked = first.save();

    // Another session, which made none of them.
    let helper = Helper::start(marked.path());
    let marks = helper.marks();
    assert_eq!(marks.len(), 2, "{marks:?}");
    let (area, id, kind, rgb) = marks[0];
    assert_eq!((kind, rgb), (ANNOT_HIGHLIGHT, 0x00ff_d400));
    for (got, want) in area.iter().zip([20.0, 30.0, 120.0, 55.0]) {
        assert!((got - want).abs() < 1.0, "{area:?}");
    }
    assert_ne!(id, marks[1].1);
    assert_eq!(helper.marks(), marks, "the ids stay");

    assert_eq!(helper.ask(Msg::new(OP_ANNOT_COLOR, 0, id, 0x0012_3456, 0), None).b, id);
    assert_eq!(helper.marks()[0].3, 0x0012_3456);

    assert_eq!(helper.ask(Msg::new(OP_ANNOT_REMOVE, 0, id, 0, 0), None).op, OP_EDIT_REPLY);
    assert_eq!(helper.marks().iter().map(|m| m.1).collect::<Vec<_>>(), [marks[1].1]);
    assert_eq!(helper.ask(Msg::new(OP_UNDO, 0, 0, 0, 0), None).c, 1);
    assert_eq!(helper.marks().len(), 2);
    assert_eq!(helper.ask(Msg::new(OP_REDO, 0, 0, 0, 0), None).c, 2);
    assert_eq!(helper.ask(Msg::new(OP_REDO, 0, 0, 0, 0), None).op, proto::OP_ERROR);
    assert_eq!(saved_marks(helper.save().path()), [(poppler::AnnotType::Highlight, true)]);
    // A save ends nothing: the change before it can still go back.
    assert_eq!(helper.ask(Msg::new(OP_UNDO, 0, 0, 0, 0), None).op, OP_EDIT_REPLY);
    assert_eq!(helper.marks().len(), 2);
}

/// One text field, with the letters of every script this computer has.
#[test]
fn a_field_fills_in_inside_the_sandbox() {
    use andromeda_pdf::object::{Dict, Obj, numbers};
    let file = one_page_pdf();
    let mut doc = andromeda_pdf::Doc::open(std::fs::read(file.path()).unwrap(), b"").unwrap();
    let page = doc.pages()[0].id;
    let field = doc.add(
        Dict::new().with("Subtype", "Widget").with("FT", "Tx").with("T", Obj::text("name")).with("Rect", numbers(&[20.0, 20.0, 280.0, 60.0])),
    );
    doc.change(page, |d| d.set("Annots", vec![Obj::Ref(field)]));
    let root = doc.root_id();
    doc.change(root, |d| d.set("AcroForm", Dict::new().with("Fields", vec![Obj::Ref(field)])));
    doc.commit(vec![0]);
    std::fs::write(file.path(), doc.current().as_ref()).unwrap();

    let helper = Helper::start(file.path());
    let fields = || {
        let (reply, fd) = helper.ask_data(Msg::new(OP_FIELDS, 0, 0, 0, 0), None);
        assert_eq!((reply.op, reply.b), (proto::OP_FIELDS_REPLY, 1), "{reply:?}");
        let mut bytes = Vec::new();
        let mut file = std::fs::File::from(fd.unwrap());
        file.seek(SeekFrom::Start(0)).unwrap();
        file.read_to_end(&mut bytes).unwrap();
        bytes
    };
    let first = fields();
    let id = u32::from_le_bytes(first[20..24].try_into().unwrap());
    assert_eq!(id, field.0);
    for value in ["Asha Rai", "क्षेत्र, काठमाडौं", "عربي 漢字", "Żółć"] {
        let reply = helper.ask(Msg::new(OP_FIELD_SET, 0, id, 0, 0), Some(body(value.as_bytes())));
        assert_eq!((reply.op, reply.a), (OP_EDIT_REPLY, 1), "{value}: {reply:?}");
        assert!(String::from_utf8_lossy(&fields()).contains(value));
        let (page, _) = helper.ask_data(Msg::new(proto::OP_RENDER, 0, 600, 600, 0), None);
        assert_eq!(page.op, proto::OP_PAGE);
    }
    // Its letters come from a font of this computer, not the boxes that stand for one that did not open: with no path
    // outside the sandbox allowed, cairo has to find it all the same.
    let saved = helper.save();
    let saved = poppler::Document::from_file(&glib::filename_to_uri(saved.path(), None).unwrap(), None).unwrap();
    let fonts = poppler::FontInfo::new(&saved);
    let mut names = Vec::new();
    if let Some(mut font) = fonts.scan(1) {
        loop {
            names.push(font.full_name().unwrap_or_default().to_string());
            if !font.next() {
                break;
            }
        }
    }
    assert!(names.len() > 1, "{names:?}");
    assert_eq!(helper.ask(Msg::new(OP_FIELD_SET, 0, 9999, 0, 0), None).a, proto::ERR_RANGE);
}

#[test]
fn places_become_fields_and_go() {
    use andromeda_pdf::object::{Dict, Stream};
    let file = one_page_pdf();
    let mut doc = andromeda_pdf::Doc::open(std::fs::read(file.path()).unwrap(), b"").unwrap();
    let page = doc.pages()[0].id;
    let line = b"q 1 0 0 1 0 0 cm 0.8 w 40 40 m 260 40 l S 40 60 10 10 re S Q".to_vec();
    let line = doc.add(Stream { dict: Dict::new(), data: Some(std::sync::Arc::new(line)) });
    doc.change(page, |d| d.set("Contents", line));
    doc.commit(vec![0]);
    std::fs::write(file.path(), doc.current().as_ref()).unwrap();

    let helper = Helper::start(file.path());
    let places = helper.ask(Msg::new(proto::OP_PLACES, 0, 0, 0, 0), None);
    assert_eq!((places.op, places.c & 2), (proto::OP_FIELDS_REPLY, 2), "{places:?}");
    assert_eq!(helper.ask(Msg::new(proto::OP_PLACES, 7, 0, 0, 0), None).a, ERR_RANGE);

    let field = |id: u32, area: [f32; 4], label: &str, value: Option<&str>| {
        let mut out = Vec::new();
        out.extend(area.iter().flat_map(|v| v.to_le_bytes()));
        let value_long = value.map_or(0, |v| v.len() + 1);
        for v in [id, 0, 1, 0, 0, 0, 0, u32::try_from(label.len()).unwrap(), 0, u32::try_from(value_long).unwrap()] {
            out.extend(v.to_le_bytes());
        }
        (out, [label, value.unwrap_or_default()].concat())
    };
    let all = |fields: &[(Vec<u8>, String)]| {
        let mut out = u32::try_from(fields.len()).unwrap().to_le_bytes().to_vec();
        out.extend(fields.iter().flat_map(|f| f.0.clone()));
        out.extend(fields.iter().flat_map(|f| f.1.bytes()));
        out
    };
    let two = all(&[field(0, [20.0, 20.0, 200.0, 40.0], "Name", Some("Asha आशा")), field(0, [20.0, 60.0, 200.0, 80.0], "Place", None)]);
    let made = helper.ask(Msg::new(proto::OP_FIELDS_MAKE, 0, 0, 1, 0), Some(body(&two)));
    assert_eq!((made.op, made.a, made.c), (OP_EDIT_REPLY, 1, 1), "{made:?}");
    let count = || helper.ask(Msg::new(OP_FIELDS, 0, 0, 0, 0), None).b;
    assert_eq!(count(), 2);
    let moved = all(&[field(made.b, [40.0, 20.0, 220.0, 40.0], "Full name", None)]);
    assert_eq!(helper.ask(Msg::new(proto::OP_FIELDS_MAKE, 0, 0, 0, 0), Some(body(&moved))).b, made.b);
    assert_eq!(helper.ask(Msg::new(proto::OP_PLACES, 0, 0, 0, 0), None).c & 2, 0, "it is a form now");
    assert_eq!(helper.ask(Msg::new(proto::OP_FIELDS_DROP, 0, 0, 0, 0), Some(body(&made.b.to_le_bytes()))).op, OP_EDIT_REPLY);
    assert_eq!(count(), 1);
    assert_eq!(helper.ask(Msg::new(proto::OP_FIELDS_DROP, 0, 0, 0, 0), Some(body(&made.b.to_le_bytes()))).a, ERR_RANGE);
    // A body that is cut, one that promises too much, and a kind that is none.
    let mut odd = two.clone();
    odd[28] = 99;
    for bad in [&two[..two.len() - 1], &[255; 8][..], &[][..], &odd[..]] {
        assert_eq!(helper.ask(Msg::new(proto::OP_FIELDS_MAKE, 0, 0, 0, 0), Some(body(bad))).a, proto::ERR_BAD_REQUEST);
    }
    assert_eq!(count(), 1);
}

#[test]
fn a_copy_locks_and_pages_leave_as_pictures() {
    let file = one_page_pdf();
    let helper = Helper::of_kind("copy", std::path::Path::new("-"));
    let source = OwnedFd::from(std::fs::File::open(file.path()).unwrap());
    let info = helper.ask(Msg::new(OP_COPY_OPEN, 0, 0, 0, 0), Some(source));
    assert_eq!((info.op, info.c, info.d), (OP_COPY_INFO, 1, 0));
    assert_eq!(u64::from(info.a), file.as_file().metadata().unwrap().len());

    let make = |payload: &[u8]| helper.ask_with(Msg::new(OP_COPY_MAKE, 0, 0, 0, 0), payload, None).0;
    let same = make(&[andromeda_preview_helper::copy::KEEP, 0]);
    assert_eq!((same.op, same.a), (OP_COPY_MADE, info.a));
    let crop = helper.ask(Msg::new(OP_COPY_CROP, 0, 100, 80, 100), None);
    assert_eq!((crop.op, crop.a), (proto::OP_ERROR, ERR_RANGE), "there is no picture to compare");

    assert_eq!(make(b"\x28\x01open me").op, OP_COPY_MADE);
    let out = tempfile::NamedTempFile::new().unwrap();
    let target = || Some(OwnedFd::from(std::fs::OpenOptions::new().write(true).truncate(true).open(out.path()).unwrap()));
    assert_eq!(helper.ask(Msg::new(OP_COPY_SAVE, 0, 0, 0, 0), target()).op, OP_SAVED);
    let uri = glib::filename_to_uri(out.path(), None).unwrap();
    assert!(poppler::Document::from_file(&uri, None).is_err());
    assert_eq!(poppler::Document::from_file(&uri, Some("open me")).unwrap().n_pages(), 1);

    assert_eq!(helper.ask(Msg::new(OP_COPY_PICTURE, 0, 600, 0, 0), target()).op, OP_SAVED);
    let png = cairo::ImageSurface::create_from_png(&mut std::fs::File::open(out.path()).unwrap()).unwrap();
    assert_eq!((png.width(), png.height()), (600, 400));
    assert_eq!(helper.ask(Msg::new(OP_COPY_PICTURE, 0, 600, 1, 0), target()).op, OP_SAVED);
    assert!(std::fs::read(out.path()).unwrap().starts_with(&[0xff, 0xd8]));
}

fn pages_pdf(names: &[&str]) -> tempfile::NamedTempFile {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 200.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    for name in names {
        cr.move_to(20.0, 50.0);
        cr.show_text(name).unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    surface.finish();
    file
}

fn u32s(values: &[u32]) -> Vec<u8> {
    values.iter().flat_map(|v| v.to_le_bytes()).collect()
}

/// What each page of a saved file says.
fn said(path: &std::path::Path) -> Vec<String> {
    let doc = poppler::Document::from_file(&glib::filename_to_uri(path, None).unwrap(), None).unwrap();
    (0..doc.n_pages()).map(|i| doc.page(i).unwrap().text().unwrap().trim().to_owned()).collect()
}

/// The answer to an edit: the pages it changed, where each was, and how many changes the document holds.
fn edited(reply: &(Msg, Option<OwnedFd>)) -> (Vec<u32>, Vec<u32>, u32) {
    assert_eq!(reply.0.op, OP_EDIT_REPLY, "error code {}", reply.0.a);
    let mut bytes = Vec::new();
    if let Some(fd) = &reply.1 {
        let mut file = std::fs::File::from(fd.try_clone().unwrap());
        file.seek(SeekFrom::Start(0)).unwrap();
        file.read_to_end(&mut bytes).unwrap();
    }
    let all: Vec<u32> = bytes.as_chunks::<4>().0.iter().map(|b| u32::from_le_bytes(*b)).collect();
    assert_eq!(all.len(), (reply.0.a + reply.0.d) as usize);
    let (changed, was) = all.split_at(reply.0.a as usize);
    (changed.to_vec(), was.to_vec(), reply.0.c)
}

#[test]
fn pages_move_turn_and_come_from_another_file() {
    const NEW: u32 = u32::MAX;
    let file = pages_pdf(&["one", "two", "three"]);
    let helper = Helper::start(file.path());
    let list = |op: u32, a: u32, pages: &[u32]| edited(&helper.ask_data(Msg::new(op, a, 0, 0, 0), Some(body(&u32s(pages)))));
    assert_eq!(list(proto::OP_PAGES_ARRANGE, 0, &[2, 0]), (vec![0, 1], vec![2, 0], 1));
    assert_eq!(said(helper.save().path()), ["three", "one"]);
    assert_eq!(edited(&helper.ask_data(Msg::new(OP_UNDO, 0, 0, 0, 0), None)), (vec![0, 1, 2], vec![1, NEW, 0], 0));
    assert_eq!(list(proto::OP_PAGES_ARRANGE, 0, &[0, 1, 2]), (vec![], vec![], 0), "the order it has is no change");
    assert_eq!(list(proto::OP_PAGES_TURN, 1, &[1]), (vec![1], vec![0, 1, 2], 1));
    assert_eq!(edited(&helper.ask_data(Msg::new(proto::OP_PAGES_BLANK, 3, 0, 0, 0), None)).1, [0, 1, 2, NEW]);

    // Two pages of another file go before the second page.
    let other = pages_pdf(&["a", "b", "c"]);
    let from = Helper::start(other.path());
    assert_eq!(from.ask(Msg::new(proto::OP_PAGES_PICK, 0, 0, 0, 0), Some(body(&u32s(&[2, 0])))).op, OP_SAVED);
    let part = tempfile::NamedTempFile::new().unwrap();
    let target = std::fs::OpenOptions::new().write(true).open(part.path()).unwrap();
    assert_eq!(from.ask(Msg::new(proto::OP_PAGES_OUT, 0, 0, 0, 0), Some(OwnedFd::from(target))).op, OP_SAVED);
    let into = Some(OwnedFd::from(std::fs::File::open(part.path()).unwrap()));
    let reply = helper.ask_data(Msg::new(proto::OP_PAGES_IN, 1, 0, 0, 0), into);
    assert_eq!((reply.0.b, edited(&reply).1), (2, vec![0, NEW, NEW, 1, 2, 3]));
    assert_eq!(said(helper.save().path()), ["one", "c", "a", "two", "three", ""]);

    // A photo is a page in its own colours.
    let red: Vec<u8> = [200, 40, 20, 255].repeat(6);
    assert_eq!(helper.ask_data(Msg::new(proto::OP_PAGES_IN, 0, 3, 2, 0), Some(body(&red))).0.b, 1);
    let saved = helper.save();
    let document = poppler::Document::from_file(&format!("file://{}", saved.path().display()), None).unwrap();
    let surface = cairo::ImageSurface::create(cairo::Format::Rgb24, 200, 200).unwrap();
    document.page(0).unwrap().render(&cairo::Context::new(&surface).unwrap());
    let (stride, mut surface) = (surface.stride() as usize, surface);
    let at = 30 * stride + 30 * 4;
    assert_eq!(surface.data().unwrap()[at..at + 3], [20, 40, 200]);
    helper.ask_data(Msg::new(OP_UNDO, 0, 0, 0, 0), None);
    assert_eq!(helper.ask(Msg::new(proto::OP_PAGES_ARRANGE, 0, 0, 0, 0), Some(body(&u32s(&[9])))).a, ERR_RANGE);
}

#[test]
fn page_numbers_and_a_watermark_are_read_back() {
    let file = pages_pdf(&["one", "two"]);
    let helper = Helper::start(file.path());
    // Letter size, first number, zero, digits, sheets, lines; then place, kind, way and words of each.
    let numbers = [
        &10_f32.to_le_bytes()[..],
        &5_i32.to_le_bytes(),
        &u32s(&[u32::from('०'), 1, 1, 2]),
        &u32s(&[4, 0, 3, 3]),
        b"{n}",
        &u32s(&[0, 1, 0, 6]),
        b"Report",
    ]
    .concat();
    let mark = [&0xcc_0000_u32.to_le_bytes()[..], &0.25_f32.to_le_bytes(), &u32s(&[0, 5]), b"Draft"].concat();
    let all = u32s(&[0, 1]);
    let put = |op: u32, what: &[u8]| edited(&helper.ask_data(Msg::new(op, 0, 0, 0, 0), Some(body(&[what, &all].concat())))).2;
    assert_eq!((put(proto::OP_PAGES_NUMBER, &numbers), put(proto::OP_PAGES_WATERMARK, &mark)), (1, 2));
    let (reply, fd) = helper.ask_data(Msg::new(proto::OP_STAMPS, 0, 0, 0, 0), None);
    let mut bytes = Vec::new();
    let mut read = std::fs::File::from(fd.unwrap());
    read.seek(SeekFrom::Start(0)).unwrap();
    read.read_to_end(&mut bytes).unwrap();
    assert_eq!((reply.op, reply.a as usize, bytes), (proto::OP_STAMPS_REPLY, numbers.len(), [numbers, mark].concat()));
    let text = said(helper.save().path());
    assert!(text[1].contains('६') && text[1].contains("Draft"), "{text:?}");
}

#[test]
fn words_are_found_and_hidden_in_a_copy() {
    let bytes = |fd: Option<OwnedFd>| {
        let mut out = Vec::new();
        if let Some(fd) = fd {
            let mut file = std::fs::File::from(fd);
            file.seek(SeekFrom::Start(0)).unwrap();
            file.read_to_end(&mut out).unwrap();
        }
        out
    };
    let word = |all: &[u8], i: usize| u32::from_le_bytes(all[i * 4..i * 4 + 4].try_into().unwrap());
    let file = pages_pdf(&["Asha Rai, 9841234567", "Dear Asha Rai", "nobody"]);
    let helper = Helper::start(file.path());
    let find = |page: u32, words: &str| {
        let (reply, fd) = helper.ask_with(Msg::new(OP_HIDE_FIND, page, 0, 0, 0), words.as_bytes(), None);
        assert_eq!((reply.op, reply.a, reply.c), (OP_HIDE_FOUND, page, 0), "error code {}", reply.a);
        (reply.b, bytes(fd))
    };
    let (count, kinds) = find(0, "");
    assert!(count >= 1 && kinds.ends_with(b"9841234567"));
    assert_eq!(find(2, "Asha Rai").0, 0);
    // The same name in the other script, in the second place of what was asked.
    let (count, other) = find(0, "nobody\n\u{906}\u{936}\u{93e} \u{930}\u{93e}\u{908}");
    assert_eq!((count, word(&other, 0)), (1, 0x1_0000 + 257));

    let mut body = u32s(&[0]);
    for page in [0, 1] {
        let (count, found) = find(page, "asha rai");
        assert_eq!((count, word(&found, 0), word(&found, 1)), (1, 256, 1));
        body.extend(u32s(&[page, 1]));
        body.extend_from_slice(&found[12..28]);
    }
    let copy = Helper::of_kind("copy", std::path::Path::new("-"));
    assert_eq!(copy.ask(Msg::new(OP_COPY_OPEN, 0, 0, 0, 0), Some(OwnedFd::from(std::fs::File::open(file.path()).unwrap()))).op, OP_COPY_INFO);
    let mut places = tempfile::tempfile().unwrap();
    places.write_all(&body).unwrap();
    places.seek(SeekFrom::Start(0)).unwrap();
    let told = copy.ask(Msg::new(OP_COPY_HIDE, 0, 0, 0, 0), Some(places.into()));
    assert_eq!((told.op, told.a, told.b, told.c, told.d), (OP_COPY_HIDDEN, 2, 0, 0, 0));
    let out = tempfile::NamedTempFile::new().unwrap();
    let target = OwnedFd::from(std::fs::OpenOptions::new().write(true).open(out.path()).unwrap());
    assert_eq!(copy.ask(Msg::new(OP_COPY_SAVE, 0, 0, 0, 0), Some(target)).op, OP_SAVED);
    let said = said(out.path());
    assert!(said[0].contains("9841234567") && said[1].starts_with("Dear") && said[2] == "nobody", "{said:?}");
    assert!(said.iter().all(|page| !page.contains("Asha")), "{said:?}");
}

#[test]
fn a_document_is_sealed_and_says_who_did_it() {
    let dir = tempfile::tempdir().unwrap();
    let at = |name: &str| dir.path().join(name);
    let openssl = |args: &str| {
        let args: Vec<&str> = args.split('|').collect();
        assert!(Command::new("openssl").args(args).current_dir(dir.path()).output().unwrap().status.success());
    };
    let write = |name: &str| Some(OwnedFd::from(std::fs::File::create(at(name)).unwrap()));
    openssl("req|-x509|-newkey|ec|-pkeyopt|ec_paramgen_curve:prime256v1|-nodes|-keyout|key|-out|own.pem|-days|9|-subj|/CN=Asha Rai");

    let file = pages_pdf(&["The rent", "Second page"]);
    let helper = Helper::start(file.path());
    assert_eq!(helper.ask(Msg::new(OP_SEALS, 0, 0, 0, 0), None).b, 0);
    assert_eq!(helper.ask(Msg::new(OP_SEAL_OUT, 0, 0, 0, 0), write("early")).a, ERR_RANGE, "nothing to show yet");
    let mut look = u32s(&[0, 1, 20.0_f32.to_bits(), 40.0_f32.to_bits(), 200.0_f32.to_bits(), 90.0_f32.to_bits(), 0, 0, 0]);
    for text in ["Asha Rai", "Sealed today", ""] {
        look.extend(u32s(&[u32::try_from(text.len()).unwrap()]));
        look.extend_from_slice(text.as_bytes());
    }
    let mut body = tempfile::tempfile().unwrap();
    body.write_all(&look).unwrap();
    body.seek(SeekFrom::Start(0)).unwrap();
    assert_eq!(helper.ask(Msg::new(OP_SEAL_LOOK, 0, 0, 0, 0), Some(body.into())).op, OP_SAVED);
    let open = helper.ask(Msg::new(OP_SEAL_OUT, 0, 0, 0, 0), write("open.pdf"));
    assert_eq!(open.op, OP_SEAL_OPEN, "error code {}", open.a);

    let mut bytes = std::fs::read(at("open.pdf")).unwrap();
    let (start, room) = (open.a as usize, open.c as usize);
    std::fs::write(at("told"), [&bytes[..start - 1], &bytes[start + room + 1..]].concat()).unwrap();
    openssl("cms|-sign|-binary|-cades|-in|told|-signer|own.pem|-inkey|key|-outform|DER|-out|made");
    let hex: String = std::fs::read(at("made")).unwrap().iter().map(|b| format!("{b:02X}")).collect();
    bytes[start..start + hex.len()].copy_from_slice(hex.as_bytes());
    std::fs::write(at("sealed.pdf"), &bytes).unwrap();

    let helper = Helper::start(&at("sealed.pdf"));
    let (reply, fd) = helper.ask_data(Msg::new(OP_SEALS, 0, 0, 0, 0), None);
    assert_eq!((reply.op, reply.b), (OP_SEALS_REPLY, 1));
    let mut told = Vec::new();
    let mut fd = std::fs::File::from(fd.unwrap());
    fd.seek(SeekFrom::Start(0)).unwrap();
    fd.read_to_end(&mut told).unwrap();
    assert_eq!(told[12..16], 1_u32.to_le_bytes(), "on the second page");
    assert!(String::from_utf8_lossy(&told).contains("Asha Rai"));
    assert_eq!(helper.ask(Msg::new(OP_SEAL_BEFORE, 0, 0, 0, 0), write("before.pdf")).op, OP_SAVED);
    assert_eq!(std::fs::read(at("before.pdf")).unwrap(), bytes);
    assert_eq!(helper.ask(Msg::new(OP_SEAL_BEFORE, 1, 0, 0, 0), write("none")).a, ERR_RANGE);
}

fn data(fd: Option<OwnedFd>) -> Vec<u8> {
    let mut bytes = Vec::new();
    if let Some(fd) = fd {
        let mut file = std::fs::File::from(fd);
        file.seek(SeekFrom::Start(0)).unwrap();
        file.read_to_end(&mut bytes).unwrap();
    }
    bytes
}

fn word(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}

/// A page with two lines of text and a picture.
fn page_with_words() -> tempfile::NamedTempFile {
    let out = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(400.0, 300.0, out.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.select_font_face("Liberation Serif", cairo::FontSlant::Normal, cairo::FontWeight::Normal);
    cr.set_font_size(14.0);
    for (y, words) in [(50.0, "The first line of it"), (100.0, "Another one")] {
        cr.move_to(40.0, y);
        cr.show_text(words).unwrap();
    }
    let mut photo = cairo::ImageSurface::create(cairo::Format::ARgb32, 40, 30).unwrap();
    photo.data().unwrap().fill(200);
    cr.set_source_surface(&photo, 200.0, 200.0).unwrap();
    cr.paint().unwrap();
    drop(cr);
    surface.finish();
    out
}

/// Everything after the caret places of a block reply that begins at `at`: where that is.
fn after_places(b: &[u8], at: usize) -> usize {
    at + 40 + word(b, at + 36) as usize * 20
}

#[test]
fn the_words_of_a_page_are_changed_key_by_key_and_undone_in_one_step() {
    let file = page_with_words();
    let helper = Helper::start(file.path());
    let (reply, fd) = helper.ask_data(Msg::new(OP_BLOCKS, 0, 0, 0, 0), None);
    assert_eq!((reply.op, reply.b, reply.c, reply.d), (OP_BLOCKS_REPLY, 3, 0, 1));
    let blocks = data(fd);
    assert_eq!((0..3).map(|i| word(&blocks, i * 24 + 16)).collect::<Vec<_>>(), [0, 0, 4]);

    let (reply, fd) = helper.ask_data(Msg::new(OP_BLOCK_OPEN, 0, 1, 0, 0), None);
    assert_eq!(reply.op, OP_BLOCK_REPLY);
    let open = data(fd);
    // As many places for the caret as letters, and one more.
    assert_eq!(word(&open, 36), 12);
    let tail = after_places(&open, 0);
    assert_eq!((word(&open, tail), word(&open, tail + 4)), (0, 1));
    let text = open.windows(11).position(|w| w == b"Another one").unwrap();
    assert!(open[text + 11..].ends_with(b"Liberation Serif"));

    let mut look = open[tail + 8..text - 4].to_vec();
    let write = |text: &str| {
        let mut bytes = u32::MAX.to_le_bytes().to_vec();
        bytes.extend(1_u32.to_le_bytes());
        bytes.extend(&look);
        bytes.extend(u32::try_from(text.len()).unwrap().to_le_bytes());
        bytes.extend(text.as_bytes());
        helper.ask_data(Msg::new(OP_BLOCK_WRITE, 0, 0, 0, 0), Some(self::body(&bytes)))
    };
    for text in ["Another onew", "Another onewo", "Another two"] {
        let (reply, fd) = write(text);
        assert_eq!((reply.op, reply.a, reply.c), (OP_EDIT_REPLY, 1, 1), "{text}");
        let bytes = data(fd);
        assert_eq!((word(&bytes, 0), word(&bytes, 40) as usize), (0, text.chars().count() + 1));
    }
    // The words that were there are no change.
    assert_eq!(write("Another one").0.c, 0);
    assert_eq!(write("Another two").0.c, 1);
    let saved = helper.save();
    let doc = poppler::Document::from_file(&format!("file://{}", saved.path().display()), None).unwrap();
    assert!(doc.page(0).unwrap().text().unwrap().contains("Another two"));

    assert_eq!(helper.ask(Msg::new(OP_UNDO, 0, 0, 0, 0), None).c, 0);
    // What the block was is no longer so.
    look.clear();
    let (reply, _) = helper.ask_data(Msg::new(OP_BLOCK_REMOVE, 0, 1, 7, 0), None);
    assert_eq!((reply.op, reply.a), (proto::OP_ERROR, ERR_RANGE));
    assert_eq!(helper.ask(Msg::new(OP_BLOCK_REMOVE, 0, 1, 0, 0), None).c, 1);
    let (reply, fd) = helper.ask_data(Msg::new(OP_BLOCKS, 0, 0, 0, 0), None);
    assert_eq!((reply.b, reply.c), (2, 1));
    let place: Vec<u8> = [100.0_f32, 100.0, 180.0, 160.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    drop(fd);
    let (reply, _) = helper.ask_with(Msg::new(OP_PICTURE_PLACE, 0, 1, 1, 0), &place, None);
    assert_eq!((reply.op, reply.c), (OP_EDIT_REPLY, 2));
    let blocks = data(helper.ask_data(Msg::new(OP_BLOCKS, 0, 0, 0, 0), None).1);
    let at = |i: usize| f32::from_bits(word(&blocks, 24 + i * 4));
    assert!((at(0) - 100.0).abs() < 0.1 && (at(3) - 160.0).abs() < 0.1, "{:?}", [0, 1, 2, 3].map(at));

    // Two pixels beside each other, into a square: as wide as it, half as high, in its middle.
    let mut pixels = f32s(&[20.0, 200.0, 60.0, 240.0]);
    pixels.extend(u32s(&[2, 1]));
    pixels.extend([255, 0, 0, 255, 0, 0, 255, 255]);
    let (reply, _) = helper.ask_data(Msg::new(OP_PICTURE_ADD, 0, 0, 2, 0), Some(self::body(&pixels)));
    assert_eq!((reply.op, reply.c), (OP_EDIT_REPLY, 3));
    let (reply, fd) = helper.ask_data(Msg::new(OP_BLOCKS, 0, 0, 0, 0), None);
    assert_eq!(reply.b, 3);
    let blocks = data(fd);
    let at = [0, 1, 2, 3].map(|i| f32::from_bits(word(&blocks, 48 + i * 4)));
    assert!(at.iter().zip([20.0, 210.0, 60.0, 230.0]).all(|(a, b)| (a - b).abs() < 0.1), "{at:?}");
}

/// The strings and numbers of a reply that follows no fixed grid.
struct Parts(Vec<u8>, usize);

impl Parts {
    fn take<const N: usize>(&mut self) -> [u8; N] {
        self.1 += N;
        self.0[self.1 - N..self.1].try_into().unwrap()
    }

    fn u32(&mut self) -> u32 {
        u32::from_le_bytes(self.take())
    }

    fn text(&mut self) -> String {
        let long = self.u32() as usize;
        self.1 += long;
        String::from_utf8(self.0[self.1 - long..self.1].to_vec()).unwrap()
    }
}

#[test]
fn marks_on_words_and_shapes_are_listed_with_what_was_said() {
    let file = one_page_pdf();
    let helper = Helper::start(file.path());
    let words = {
        let (reply, fd) = helper.ask_with(Msg::new(proto::OP_SELECT, 0, proto::SELECT_LINE, 0, 0), &f32s(&[30.0, 45.0, 31.0, 45.0]), None);
        assert!(reply.b > 0, "the page has words");
        let mut bytes = Vec::new();
        let mut file = std::fs::File::from(fd.unwrap());
        file.seek(SeekFrom::Start(0)).unwrap();
        file.read_to_end(&mut bytes).unwrap();
        (bytes[..16].to_vec(), String::from_utf8(bytes[16 * reply.b as usize..].to_vec()).unwrap())
    };
    let mut line = 1u32.to_le_bytes().to_vec();
    line.extend(&words.0);
    let under = helper.ask(Msg::new(OP_ANNOT_ADD, 0, 7, 0xe5484d, 0), Some(body(&line))).b;
    let arrow = helper.ask(Msg::new(OP_ANNOT_ADD, 0, 9, 0xe5484d, 0), Some(body(&f32s(&[150.0, 150.0, 200.0, 120.0, 2.0])))).b;
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, 5, 0, 0), Some(body(&line))).op, proto::OP_ERROR, "nobody makes the marks of others");
    assert_eq!(helper.ask_with(Msg::new(proto::OP_ANNOT_SHAPE, 0, arrow, 0, 0), &f32s(&[150.0, 150.0, 220.0, 100.0]), None).0.op, OP_EDIT_REPLY);
    assert_eq!(helper.ask_with(Msg::new(proto::OP_ANNOT_SHAPE, 0, under, 0, 0), &f32s(&[150.0, 150.0, 220.0, 100.0]), None).0.op, proto::OP_ERROR);
    assert_eq!(helper.marks().iter().map(|m| m.2).collect::<Vec<_>>(), [7, 9]);

    assert_eq!(helper.ask(Msg::new(proto::OP_ANNOT_REWRITE, 0, under, 0, 0), Some(body("Right?".as_bytes()))).op, OP_EDIT_REPLY);
    let mut said = "आशा".len().to_le_bytes()[..4].to_vec();
    said.extend("आशाYes, it is".as_bytes());
    let answer = helper.ask(Msg::new(proto::OP_REMARK_ANSWER, 0, under, 0, 0), Some(body(&said)));
    assert_eq!(answer.op, OP_EDIT_REPLY, "error code {}", answer.a);
    assert_eq!(helper.ask_with(Msg::new(proto::OP_REMARK_DONE, 0, under, 1, 0), "Asha".as_bytes(), None).0.op, OP_EDIT_REPLY);

    let (reply, fd) = helper.ask_data(Msg::new(proto::OP_REMARKS, 0, 0, 0, 0), None);
    assert_eq!((reply.op, reply.b), (proto::OP_REMARKS_REPLY, 2));
    let mut bytes = Vec::new();
    let mut file = std::fs::File::from(fd.unwrap());
    file.seek(SeekFrom::Start(0)).unwrap();
    file.read_to_end(&mut bytes).unwrap();
    let mut r = Parts(bytes, 0);
    assert_eq!([r.u32(), r.u32(), r.u32(), r.u32(), r.u32()], [under, 0, 7, 0xe5484d, 1]);
    let _: [u8; 16] = r.take();
    assert!(i64::from_le_bytes(r.take()) > 1_700_000_000);
    assert_eq!((r.text(), r.text(), r.text()), (String::new(), "Right?".into(), words.1.trim().to_owned()));
    assert_eq!((r.u32(), r.u32()), (1, answer.b));
    let _: [u8; 8] = r.take();
    assert_eq!((r.text(), r.text()), ("आशा".into(), "Yes, it is".into()));
    assert_eq!([r.u32(), r.u32(), r.u32()], [arrow, 0, 9]);
}

/// id, depth, page, how far down, title.
type Chapter = (u32, u32, u32, f32, String);

fn chapters(bytes: &[u8], count: usize) -> Vec<Chapter> {
    let u = |i: usize| u32::from_le_bytes(bytes[i * 4..][..4].try_into().unwrap());
    let mut text = count * 20;
    (0..count)
        .map(|r| {
            let long = u(r * 5 + 4) as usize;
            text += long;
            (u(r * 5), u(r * 5 + 1), u(r * 5 + 2), f32::from_bits(u(r * 5 + 3)), String::from_utf8(bytes[text - long..text].to_vec()).unwrap())
        })
        .collect()
}

#[test]
fn a_pdf_gets_the_chapters_its_headings_say_and_loses_them_again() {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(400.0, 300.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for name in ["Opening hours", "Lending books", "Reading room"] {
        for (size, y, text) in [(20.0, 60.0, name), (10.0, 90.0, "Whoever has a card may take five books home for three weeks."), (10.0, 110.0, "One that comes back late costs a little for each day.")] {
            cr.set_font_size(size);
            cr.move_to(30.0, y);
            cr.show_text(text).unwrap();
        }
        cr.show_page().unwrap();
    }
    drop(cr);
    surface.finish();
    let helper = Helper::start(file.path());
    assert_eq!(helper.ask(Msg::new(proto::OP_HEADINGS, 2, 0, 0, 0), None).op, proto::OP_ERROR);
    let mut next = 0;
    let found = loop {
        let (reply, fd) = helper.ask_data(Msg::new(proto::OP_HEADINGS, next, 0, 0, 0), None);
        assert_eq!(reply.op, proto::OP_HEADINGS_REPLY);
        next = reply.a;
        if next == 3 {
            break chapters(&data(fd), reply.b as usize);
        }
    };
    assert_eq!(found.iter().map(|c| (c.0, c.2, c.4.as_str())).collect::<Vec<_>>(), [(0, 0, "Opening hours"), (0, 1, "Lending books"), (0, 2, "Reading room")]);
    assert!(found.iter().all(|c| (20.0..60.0).contains(&c.3)), "{found:?}");

    let told = |list: &[Chapter]| {
        let mut out = u32::try_from(list.len()).unwrap().to_le_bytes().to_vec();
        for c in list {
            for v in [c.0, c.1, c.2, c.3.to_bits(), u32::try_from(c.4.len()).unwrap()] {
                out.extend(v.to_le_bytes());
            }
        }
        out.extend(list.iter().flat_map(|c| c.4.bytes()));
        out
    };
    let mut list = found;
    list[1].1 = 1;
    list[2].4 = "पढ्ने कोठा".into();
    let set = |list: &[Chapter]| helper.ask(Msg::new(proto::OP_OUTLINE_SET, 0, 0, 0, 0), Some(body(&told(list))));
    assert_eq!(set(&list).op, proto::OP_EDIT_REPLY);
    let now = || {
        let (reply, fd) = helper.ask_data(Msg::new(proto::OP_OUTLINE, 0, 0, 0, 0), None);
        fd.map(|fd| chapters(&data(Some(fd)), reply.b as usize)).unwrap_or_default()
    };
    let have = now();
    assert_eq!(have.iter().map(|c| (c.1, c.2, c.4.as_str())).collect::<Vec<_>>(), [(0, 0, "Opening hours"), (1, 1, "Lending books"), (0, 2, "पढ्ने कोठा")]);
    assert!(have.iter().all(|c| c.0 != 0));
    // One the document does not have, and a page it does not have.
    assert_eq!(set(&[(9999, 0, 0, -1.0, "No".into())]).op, proto::OP_ERROR);
    assert_eq!(set(&[(0, 0, 9, -1.0, "No".into())]).op, proto::OP_ERROR);
    assert_eq!(now(), have);
    assert_eq!(set(&[]).op, proto::OP_EDIT_REPLY);
    assert!(now().is_empty());
    assert_eq!(helper.ask(Msg::new(proto::OP_UNDO, 0, 0, 0, 0), None).op, proto::OP_EDIT_REPLY);
    assert_eq!(now().len(), 3);
}

#[test]
fn links_are_made_changed_and_taken_away() {
    let file = pages_pdf(&["Opening hours", "Lending books"]);
    let helper = Helper::start(file.path());
    let set = |id: u32, kind: u32, page: u32, down: f32, areas: &[[f32; 4]], address: &str| {
        let mut out = down.to_le_bytes().to_vec();
        out.extend(u32::try_from(areas.len()).unwrap().to_le_bytes());
        out.extend(areas.iter().flatten().flat_map(|v| v.to_le_bytes()));
        out.extend(address.bytes());
        helper.ask(Msg::new(proto::OP_LINK_SET, 0, id, kind, page), Some(body(&out)))
    };
    // Each one's kind, where it goes and its id.
    let now = || {
        let (reply, fd) = helper.ask_data(Msg::new(proto::OP_LINKS, 0, 0, 0, 0), None);
        assert_eq!(reply.op, proto::OP_LINKS_REPLY);
        let bytes = fd.map(|fd| data(Some(fd))).unwrap_or_default();
        let u = |i: usize| u32::from_le_bytes(bytes[i * 4..][..4].try_into().unwrap());
        (0..reply.b as usize).map(|r| (u(r * 8 + 4), u(r * 8 + 5), u(r * 8 + 6))).collect::<Vec<_>>()
    };
    let lines = [[20.0, 30.0, 200.0, 44.0], [20.0, 46.0, 90.0, 60.0]];
    let made = set(0, proto::LINK_URI, 0, -1.0, &lines, "https://example.org/");
    assert_eq!(made.op, proto::OP_EDIT_REPLY);
    assert_eq!(now().iter().map(|l| (l.0, l.1)).collect::<Vec<_>>(), [(proto::LINK_URI, 20); 2]);
    assert_eq!(now()[0].2, made.b);
    // Its other line goes with it.
    assert_eq!(set(now()[1].2, proto::LINK_PAGE, 1, 100.0, &[], "").op, proto::OP_EDIT_REPLY);
    assert_eq!(now().iter().map(|l| (l.0, l.1)).collect::<Vec<_>>(), [(proto::LINK_PAGE, 1); 2]);
    // A page and a link that are not there, no kind, and a body that is cut off.
    for (id, kind, page) in [(0, proto::LINK_PAGE, 9), (9999, proto::LINK_PAGE, 1), (0, 7, 0)] {
        assert_eq!(set(id, kind, page, -1.0, &lines, "").op, proto::OP_ERROR);
    }
    let cut = [&(-1.0_f32).to_le_bytes()[..], &9_u32.to_le_bytes()].concat();
    assert_eq!(helper.ask(Msg::new(proto::OP_LINK_SET, 0, 0, proto::LINK_PAGE, 1), Some(body(&cut))).op, proto::OP_ERROR);
    assert_eq!(helper.ask(Msg::new(proto::OP_LINK_REMOVE, 0, 9999, 0, 0), None).op, proto::OP_ERROR);
    assert_eq!(now().len(), 2);
    assert_eq!(helper.ask(Msg::new(proto::OP_LINK_REMOVE, 0, now()[0].2, 0, 0), None).op, proto::OP_EDIT_REPLY);
    assert!(now().is_empty());
    assert_eq!(helper.ask(Msg::new(proto::OP_UNDO, 0, 0, 0, 0), None).op, proto::OP_EDIT_REPLY);
    assert_eq!(now().len(), 2);
}

#[test]
fn pages_go_on_sheets_of_one_size() {
    let file = pages_pdf(&["One", "Two"]);
    let helper = Helper::start(file.path());
    let ask = |grow: u32, sheet: [f32; 2], pages: &[u32]| {
        let mut out: Vec<u8> = sheet.iter().flat_map(|v| v.to_le_bytes()).collect();
        out.extend(u32s(pages));
        helper.ask_data(Msg::new(proto::OP_PAGES_SIZE, grow, 0, 0, 0), Some(body(&out)))
    };
    let (pages, _, depth) = edited(&ask(1, [595.0, 842.0], &[1]));
    assert_eq!((pages, depth), (vec![1], 1));
    let saved = helper.save();
    let doc = poppler::Document::from_file(&glib::filename_to_uri(saved.path(), None).unwrap(), None).unwrap();
    assert_eq!((0..2).map(|i| doc.page(i).unwrap().size()).collect::<Vec<_>>(), [(300.0, 200.0), (842.0, 595.0)]);
    assert_eq!(said(saved.path()), ["One", "Two"]);
    // It has that size now, there is no third page, and no such sheet.
    for (sheet, page) in [([842.0, 595.0], 1), ([595.0, 842.0], 2), ([1.0, 842.0], 0)] {
        assert_eq!(ask(1, sheet, &[page]).0.op, proto::OP_ERROR);
    }
}

#[test]
fn a_document_is_cut_by_size() {
    let file = pages_pdf(&["One", "Two", "Three"]);
    let helper = Helper::start(file.path());
    let ask = |bytes: u32| helper.ask_data(Msg::new(proto::OP_PAGES_PARTS, 0, bytes, 0, 0), None);
    let rows = |bytes: u32| {
        let (reply, fd) = ask(bytes);
        assert_eq!(reply.op, proto::OP_PAGES_PARTS_REPLY);
        let all: Vec<u32> = data(fd).as_chunks::<4>().0.iter().map(|v| u32::from_le_bytes(*v)).collect();
        assert_eq!(all.len(), reply.a as usize * 3);
        all.as_chunks::<3>().0.iter().map(|r| (r[0], r[1])).collect::<Vec<_>>()
    };
    assert_eq!(rows(10_000_000), [(0, 3)]);
    assert_eq!(rows(1), [(0, 1), (1, 1), (2, 1)]);
    assert_eq!(ask(0).0.op, proto::OP_ERROR);
}

#[test]
fn the_pictures_inside_come_out_as_they_are() {
    let jpeg = andromeda_pdf::copy::jpeg(48, 32, (0..48 * 32 * 3_u32).map(|i| (i / 40) as u8).collect(), 80).unwrap();
    let mut photo = cairo::ImageSurface::create(cairo::Format::Rgb24, 48, 32).unwrap();
    photo.data().unwrap().fill(90);
    photo.set_mime_data("image/jpeg", jpeg.clone()).unwrap();
    // A disc with nothing round it.
    let logo = cairo::ImageSurface::create(cairo::Format::ARgb32, 60, 60).unwrap();
    let cr = cairo::Context::new(&logo).unwrap();
    cr.set_source_rgb(0.2, 0.4, 0.6);
    cr.arc(30.0, 30.0, 25.0, 0.0, 7.0);
    cr.fill().unwrap();
    cr.set_source_rgb(1.0, 1.0, 1.0);
    cr.rectangle(20.0, 20.0, 20.0, 20.0);
    cr.fill().unwrap();
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 200.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for x in [20.0, 60.0] {
        cr.set_source_surface(&photo, x, 20.0).unwrap();
        cr.paint().unwrap();
        cr.show_page().unwrap();
    }
    cr.set_source_surface(&logo, 20.0, 20.0).unwrap();
    cr.paint().unwrap();
    drop(cr);
    surface.finish();

    let helper = Helper::of_kind("copy", std::path::Path::new("-"));
    helper.ask(Msg::new(OP_COPY_OPEN, 0, 0, 0, 0), Some(OwnedFd::from(std::fs::File::open(file.path()).unwrap())));
    let out = tempfile::NamedTempFile::new().unwrap();
    let target = || Some(OwnedFd::from(std::fs::OpenOptions::new().write(true).truncate(true).open(out.path()).unwrap()));
    let lift = |which: u32| helper.ask(Msg::new(proto::OP_COPY_LIFT, which, 0, 0, 0), target());
    assert_eq!(lift(0).op, proto::OP_ERROR, "none was looked for");
    let (told, rows) = helper.ask_with(Msg::new(proto::OP_COPY_INSIDE, 0, 0, 3, 0), &[], None);
    assert_eq!((told.op, told.a), (proto::OP_COPY_INSIDE_REPLY, 2));
    assert_eq!(data(rows), u32s(&[0, 1, 2, 0]));
    assert_eq!(lift(0).op, OP_SAVED);
    assert_eq!(std::fs::read(out.path()).unwrap(), jpeg);
    assert_eq!(lift(1).op, OP_SAVED);
    let mut png = cairo::ImageSurface::create_from_png(&mut std::fs::File::open(out.path()).unwrap()).unwrap();
    assert_eq!((png.width(), png.height(), png.format()), (60, 60, cairo::Format::ARgb32));
    let stride = usize::try_from(png.stride()).unwrap();
    let data = png.data().unwrap();
    assert_eq!((data[3], &data[30 * stride + 4 * 30..30 * stride + 4 * 31]), (0, &[255; 4][..]));
    assert_eq!(&data[30 * stride + 4 * 10..30 * stride + 4 * 11], [153, 102, 51, 255]);
    drop(data);
    let (told, _) = helper.ask_with(Msg::new(proto::OP_COPY_INSIDE, 0, 1, 1, 0), &[], None);
    assert_eq!((told.a, lift(1).op), (1, proto::OP_ERROR));
}

#[test]
fn a_page_says_its_words_and_where_they_stand() {
    let file = pages_pdf(&["Dear Asha Rai", ""]);
    let helper = Helper::start(file.path());
    let (reply, fd) = helper.ask_with(Msg::new(proto::OP_FLOW, 0, 0, 0, 0), &[], None);
    assert_eq!((reply.op, reply.a, reply.b), (proto::OP_FLOW_REPLY, 0, 1));
    let bytes = data(fd);
    assert_eq!((word(&bytes, 0), word(&bytes, 4), word(&bytes, 8)), (0, 13, 3));
    assert_eq!(&bytes[12..25], b"Dear Asha Rai");
    let second = &bytes[25 + 24..25 + 48];
    assert_eq!((word(second, 4 * 0), word(second, 4 * 1)), (5, 9));
    let x = f32::from_bits(word(second, 4 * 2));
    let y = f32::from_bits(word(second, 4 * 3));
    assert!((60.0..80.0).contains(&x) && (30.0..45.0).contains(&y), "{x} {y}");
    assert_eq!(helper.ask(Msg::new(proto::OP_FLOW, 1, 0, 0, 0), None).b, 0);
    assert_eq!(helper.ask(Msg::new(proto::OP_FLOW, 2, 0, 0, 0), None).a, ERR_RANGE);
}

#[test]
fn a_page_comes_as_blocks_that_flow() {
    let file = pages_pdf(&["Dear Asha Rai", ""]);
    let helper = Helper::start(file.path());
    let (reply, fd) = helper.ask_with(Msg::new(proto::OP_FLOWING, 0, 0, 0, 0), &[], None);
    assert_eq!((reply.op, reply.a, reply.b), (proto::OP_FLOWING_REPLY, 0, 1));
    let bytes = data(fd);
    assert_eq!((word(&bytes, 0), word(&bytes, 4)), (0, 0));
    assert_eq!((word(&bytes, 24), word(&bytes, 28), word(&bytes, 32)), (13, 3, 0));
    assert_eq!(&bytes[36..49], b"Dear Asha Rai");
    assert_eq!(bytes.len(), 49 + 3 * 24);
    assert_eq!(helper.ask(Msg::new(proto::OP_FLOWING, 1, 0, 0, 0), None).b, 0);
    assert_eq!(helper.ask(Msg::new(proto::OP_FLOWING, 2, 0, 0, 0), None).a, ERR_RANGE);
}
