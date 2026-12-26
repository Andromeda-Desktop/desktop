use andromeda_preview_helper::annotate::{ANNOT_HIGHLIGHT, ANNOT_INK, ANNOT_NOTE, ANNOT_STAMP};
use andromeda_preview_helper::proto::{
    self, Msg, OP_ANNOT_ADD, OP_ANNOT_COLOR, OP_ANNOT_REMOVE, OP_ANNOT_REPLY, OP_ANNOT_SHOW, OP_MARKS, OP_MARKS_REPLY,
    OP_SAVE, OP_SAVED,
};
use command_fds::{CommandFdExt, FdMapping};
use rustix::fd::{AsFd, OwnedFd};
use rustix::net::{AddressFamily, SocketFlags, SocketType};
use std::io::{Read, Seek, SeekFrom, Write};
use std::process::{Child, Command};

struct Helper {
    sock: OwnedFd,
    child: Child,
}

impl Helper {
    fn start(path: &std::path::Path) -> Self {
        let (ours, theirs) =
            rustix::net::socketpair(AddressFamily::UNIX, SocketType::SEQPACKET, SocketFlags::CLOEXEC, None).unwrap();
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_andromeda-preview-helper"));
        cmd.arg("pdf").arg(path).env_clear();
        cmd.fd_mappings(vec![FdMapping { parent_fd: theirs, child_fd: 3 }]).unwrap();
        Self { sock: ours, child: cmd.spawn().unwrap() }
    }

    fn ask(&self, msg: Msg, fd: Option<OwnedFd>) -> Msg {
        self.ask_data(msg, fd).0
    }

    fn ask_data(&self, msg: Msg, fd: Option<OwnedFd>) -> (Msg, Option<OwnedFd>) {
        let fds: Vec<_> = fd.iter().map(AsFd::as_fd).collect();
        proto::send_with(self.sock.as_fd(), &msg, &[], &fds).unwrap();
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
        assert_eq!(bytes.len(), reply.b as usize * 28);
        let word = |r: &[u8], i: usize| u32::from_le_bytes(r[i * 4..i * 4 + 4].try_into().unwrap());
        bytes
            .chunks_exact(28)
            .map(|r| ([0, 1, 2, 3].map(|i| f32::from_bits(word(r, i))), word(r, 4), word(r, 5), word(r, 6)))
            .collect()
    }

    fn save(&self, forget: u32) -> tempfile::NamedTempFile {
        let out = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
        let target = std::fs::OpenOptions::new().write(true).open(out.path()).unwrap();
        assert_eq!(self.ask(Msg::new(OP_SAVE, forget, 0, 0, 0), Some(OwnedFd::from(target))).op, OP_SAVED);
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
    assert_eq!(added.op, OP_ANNOT_REPLY, "error code {}", added.a);

    let mut note = f32s(&[200.0, 40.0]);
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

    let mut ink = 1u32.to_le_bytes().to_vec();
    ink.extend(3u32.to_le_bytes());
    ink.extend(f32s(&[20.0, 150.0, 60.0, 120.0, 100.0, 160.0]));
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_INK, 0x0000ff, 0), Some(body(&ink))).op, OP_ANNOT_REPLY);

    let mut stamp = f32s(&[150.0, 120.0, 270.0, 180.0]);
    stamp.extend(2u32.to_le_bytes());
    stamp.extend(2u32.to_le_bytes());
    stamp.extend([0u8, 0, 0, 255].repeat(4));
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_STAMP, 0, 0), Some(body(&stamp))).op, OP_ANNOT_REPLY);

    assert_eq!(helper.ask(Msg::new(OP_ANNOT_REMOVE, 0, note_id, 0, 0), None).op, OP_ANNOT_REPLY);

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
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_ADD, 0, ANNOT_HIGHLIGHT, 0, 0), Some(body(&good))).op, OP_ANNOT_REPLY);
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
        assert_eq!(added.op, OP_ANNOT_REPLY);
    }
    let marked = first.save(0);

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

    assert_eq!(helper.ask(Msg::new(OP_ANNOT_SHOW, 0, id, 0, 0), None).op, OP_ANNOT_REPLY);
    assert_eq!(helper.marks().iter().map(|m| m.1).collect::<Vec<_>>(), [marks[1].1]);
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_SHOW, 0, id, 1, 0), None).op, OP_ANNOT_REPLY);
    assert_eq!(helper.marks().len(), 2);

    // A copy for the printer keeps the hidden mark in the document; a save drops it.
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_SHOW, 0, id, 0, 0), None).op, OP_ANNOT_REPLY);
    assert_eq!(saved_marks(helper.save(0).path()).len(), 2);
    assert_eq!(saved_marks(helper.save(1).path()), [(poppler::AnnotType::Highlight, true)]);
    assert_eq!(helper.ask(Msg::new(OP_ANNOT_SHOW, 0, id, 1, 0), None).op, proto::OP_ERROR);
    assert_eq!(helper.marks().len(), 1);
}
