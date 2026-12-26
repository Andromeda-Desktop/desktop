use andromeda_preview_helper::proto::{
    self, ERR_BINARY, ERR_DAMAGED, ERR_RANGE, KIND_PDF, KIND_TEXT, Msg, OP_FIND, OP_FIND_REPLY, OP_INFO, OP_INFO_REPLY,
    OP_PAGE, OP_RENDER, OP_SELECT, OP_SELECT_REPLY, OP_TEXT, OP_TEXT_REPLY, SELECT_WORD,
};
use command_fds::{CommandFdExt, FdMapping};
use rustix::fd::{AsFd, OwnedFd};
use rustix::net::{AddressFamily, SocketFlags, SocketType};
use std::io::{Read, Seek, Write};
use std::process::{Child, Command};

struct Helper {
    sock: OwnedFd,
    child: Child,
}

impl Helper {
    fn start(kind: &str, path: &std::path::Path) -> Self {
        let (ours, theirs) =
            rustix::net::socketpair(AddressFamily::UNIX, SocketType::SEQPACKET, SocketFlags::CLOEXEC, None).unwrap();
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_andromeda-preview-helper"));
        cmd.arg(kind).arg(path).env_clear();
        cmd.fd_mappings(vec![FdMapping { parent_fd: theirs, child_fd: 3 }]).unwrap();
        Self { sock: ours, child: cmd.spawn().unwrap() }
    }

    fn ask(&self, msg: Msg) -> (Msg, Option<OwnedFd>) {
        proto::send(self.sock.as_fd(), &msg, None).unwrap();
        proto::recv(self.sock.as_fd()).unwrap().expect("helper closed the socket")
    }

    fn ask_with(&self, msg: Msg, payload: &[u8]) -> (Msg, Option<OwnedFd>) {
        proto::send_with(self.sock.as_fd(), &msg, payload, &[]).unwrap();
        proto::recv(self.sock.as_fd()).unwrap().expect("helper closed the socket")
    }
}

impl Drop for Helper {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn read_fd(fd: OwnedFd) -> Vec<u8> {
    let mut file = std::fs::File::from(fd);
    file.rewind().unwrap();
    let mut out = Vec::new();
    file.read_to_end(&mut out).unwrap();
    out
}

fn temp_with(bytes: &[u8]) -> tempfile::NamedTempFile {
    let mut f = tempfile::NamedTempFile::new().unwrap();
    f.write_all(bytes).unwrap();
    f
}

#[test]
fn text_file_returns_its_text() {
    let file = temp_with("héllo\nworld\n".as_bytes());
    let helper = Helper::start("text", file.path());
    assert_eq!(helper.ask(Msg::new(OP_INFO, 0, 0, 0, 0)).0.a, KIND_TEXT);
    let (reply, fd) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    assert_eq!(reply.op, OP_TEXT_REPLY);
    assert_eq!(reply.b, 0);
    assert_eq!(read_fd(fd.unwrap()), "héllo\nworld\n".as_bytes());
}

#[test]
fn long_text_is_cut_at_one_mebibyte_on_a_char_boundary() {
    // 3-byte characters: the 1 MiB limit falls inside one.
    let body = "€".repeat(400_000);
    let file = temp_with(body.as_bytes());
    let helper = Helper::start("text", file.path());
    let (reply, fd) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    assert_eq!(reply.b, 1);
    let text = String::from_utf8(read_fd(fd.unwrap())).unwrap();
    assert_eq!(text.len(), (1 << 20) / 3 * 3);
    assert!(text.chars().all(|c| c == '€'));
}

#[test]
fn invalid_utf8_reply_stays_within_one_mebibyte() {
    let file = temp_with(&vec![0xff; 1 << 20]);
    let helper = Helper::start("text", file.path());
    let (reply, fd) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    assert!(reply.a as usize <= 1 << 20);
    assert_eq!(reply.b, 1);
    assert_eq!(read_fd(fd.unwrap()).len(), reply.a as usize);
}

#[test]
fn second_text_request_returns_the_same_text() {
    let file = temp_with(b"again\n");
    let helper = Helper::start("text", file.path());
    let (_, first) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    let (_, second) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    assert_eq!(read_fd(first.unwrap()), read_fd(second.unwrap()));
}

#[test]
fn binary_file_is_refused_as_text() {
    let file = temp_with(&[0x7f, b'E', b'L', b'F', 0, 0, 1]);
    let helper = Helper::start("text", file.path());
    let (reply, fd) = helper.ask(Msg::new(OP_TEXT, 0, 0, 0, 0));
    assert_eq!((reply.op, reply.a), (proto::OP_ERROR, ERR_BINARY));
    assert!(fd.is_none());
}

/// One 200 x 100 pt page, left half black.
fn sample_pdf() -> tempfile::NamedTempFile {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(200.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.rectangle(0.0, 0.0, 100.0, 100.0);
    cr.set_source_rgb(0.0, 0.0, 0.0);
    cr.fill().unwrap();
    drop(cr);
    surface.finish();
    file
}

#[test]
fn every_page_has_its_own_size() {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(200.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for (w, h) in [(200.0, 100.0), (300.0, 420.0), (200.0, 100.0)] {
        surface.set_size(w, h).unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    surface.finish();
    let helper = Helper::start("pdf", file.path());
    let sizes = |first: u32| {
        let (reply, fd) = helper.ask(Msg::new(proto::OP_SIZES, first, 0, 0, 0));
        assert_eq!((reply.op, reply.a), (proto::OP_SIZES_REPLY, first));
        let bytes = read_fd(fd.unwrap());
        assert_eq!(bytes.len(), reply.b as usize * 8);
        bytes.chunks_exact(4).map(|v| f32::from_le_bytes(v.try_into().unwrap())).collect::<Vec<_>>()
    };
    assert_eq!(sizes(0), [200.0, 100.0, 300.0, 420.0, 200.0, 100.0]);
    assert_eq!(sizes(1), [300.0, 420.0, 200.0, 100.0]);
    let (reply, _) = helper.ask(Msg::new(proto::OP_SIZES, 3, 0, 0, 0));
    assert_eq!((reply.op, reply.a), (proto::OP_ERROR, proto::ERR_RANGE));
}

/// One 200 x 100 pt page: black text ink at the left, a mid-grey photo at (120, 20) of 40 x 30 pt, a white chart
/// with a thin line at (120, 60) of 40 x 30 pt.
fn page_with_pictures() -> tempfile::NamedTempFile {
    let picture = |grey: f64, line: bool| {
        let surface = cairo::ImageSurface::create(cairo::Format::Rgb24, 80, 60).unwrap();
        let cr = cairo::Context::new(&surface).unwrap();
        cr.set_source_rgb(grey, grey, grey);
        cr.paint().unwrap();
        if line {
            cr.set_source_rgb(0.0, 0.0, 0.0);
            cr.rectangle(0.0, 28.0, 80.0, 4.0);
            cr.fill().unwrap();
        }
        surface
    };
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(200.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.rectangle(0.0, 0.0, 50.0, 100.0);
    cr.fill().unwrap();
    for (y, grey, line) in [(20.0, 0.5, false), (60.0, 1.0, true)] {
        cr.save().unwrap();
        cr.translate(120.0, y);
        cr.scale(0.5, 0.5);
        cr.set_source_surface(picture(grey, line), 0.0, 0.0).unwrap();
        cr.paint().unwrap();
        cr.restore().unwrap();
    }
    drop(cr);
    surface.finish();
    file
}

#[test]
fn dark_paper_maps_the_page_and_keeps_its_photos() {
    let file = page_with_pictures();
    let helper = Helper::start("pdf", file.path());
    let draw = |msg: Msg| {
        let (page, fd) = helper.ask(msg);
        assert_eq!(page.op, OP_PAGE);
        let (stride, pixels) = (page.d as usize, read_fd(fd.unwrap()));
        move |x: usize, y: usize| u32::from_ne_bytes(pixels[y * stride + x * 4..][..4].try_into().unwrap())
    };
    let whole = Msg::new(OP_RENDER, 0, 400, 4096, 0);
    let white = draw(whole);
    assert_eq!((white(40, 100), white(160, 100)), (0xff00_0000, 0xffff_ffff));
    let photo = white(280, 70);

    // The paper has no reply: the next message answers the render.
    proto::send(helper.sock.as_fd(), &Msg::new(proto::OP_PAPER, proto::PAPER_DARK, 0, 0, 0), None).unwrap();
    let dark = draw(whole);
    assert_eq!((dark(40, 100), dark(160, 100)), (0xffdc_dce2, 0xff1b_1b20));
    assert_eq!(dark(280, 70), photo, "the photo keeps its colours");
    assert_eq!(dark(280, 130), 0xff1b_1b20, "a chart on white goes dark with the page");
    // The photo starts in the middle of this tile.
    let tile = draw(Msg { e: 100 << 16 | 60, ..Msg::new(proto::OP_RENDER_TILE, 0, 400, 200, 40) });
    assert_eq!((tile(10, 30), tile(80, 30)), (0xff1b_1b20, photo));

    proto::send(helper.sock.as_fd(), &Msg::new(proto::OP_PAPER, proto::PAPER_WHITE, 0, 0, 0), None).unwrap();
    assert_eq!(draw(whole)(160, 100), 0xffff_ffff);
}

#[test]
fn a_turned_page_renders_on_its_side_and_keeps_its_photos() {
    let file = page_with_pictures();
    let helper = Helper::start("pdf", file.path());
    // A quarter clockwise: the black left edge is on top now, and the photo's middle at (65, 140) pt.
    let turned = 1 << 30;
    proto::send(helper.sock.as_fd(), &Msg::new(proto::OP_PAPER, proto::PAPER_DARK, 0, 0, 0), None).unwrap();
    let draw = |msg: Msg, size: (u32, u32)| {
        let (page, fd) = helper.ask(msg);
        assert_eq!((page.op, page.a, page.b, page.c), (OP_PAGE, 0, size.0, size.1));
        let (stride, pixels) = (page.d as usize, read_fd(fd.unwrap()));
        move |x: usize, y: usize| pixels[y * stride + x * 4..][..3].to_vec()
    };
    let page = draw(Msg::new(OP_RENDER, turned, 200, 4096, 0), (200, 400));
    assert_eq!(page(100, 40), [0xe2, 0xdc, 0xdc]);
    assert_eq!(page(100, 160), [0x20, 0x1b, 0x1b]);
    let photo = page(130, 280);
    assert!(photo.iter().all(|c| (120..136).contains(c)), "{photo:?}");
    let tile = draw(Msg { e: 40 << 16 | 30, ..Msg::new(proto::OP_RENDER_TILE, turned, 200, 120, 270) }, (40, 30));
    assert_eq!(tile(10, 10), photo);
}

#[test]
fn pdf_page_renders_at_the_asked_width() {
    let file = sample_pdf();
    let helper = Helper::start("pdf", file.path());
    let (info, _) = helper.ask(Msg::new(OP_INFO, 0, 0, 0, 0));
    assert_eq!((info.op, info.a, info.b, info.c, info.d), (OP_INFO_REPLY, KIND_PDF, 1, 20000, 10000));

    let (page, fd) = helper.ask(Msg::new(OP_RENDER, 0, 400, 4096, 0));
    assert_eq!((page.op, page.b, page.c), (OP_PAGE, 400, 200));
    let stride = page.d as usize;
    let pixels = read_fd(fd.unwrap());
    assert!(pixels.len() >= stride * 200);
    let px = |x: usize, y: usize| u32::from_ne_bytes(pixels[y * stride + x * 4..][..4].try_into().unwrap());
    assert_eq!(px(50, 100), 0xff00_0000);
    assert_eq!(px(350, 100), 0xffff_ffff);
}

#[test]
fn pdf_tile_is_that_part_of_the_page() {
    let file = sample_pdf();
    let helper = Helper::start("pdf", file.path());
    // The page 4000 px wide: black left of x = 2000. The tile spans 1900..2100.
    let mut req = Msg::new(proto::OP_RENDER_TILE, 0, 4000, 1900, 900);
    req.e = 200 << 16 | 50;
    let (tile, fd) = helper.ask(req);
    assert_eq!((tile.op, tile.b, tile.c), (OP_PAGE, 200, 50));
    let stride = tile.d as usize;
    let pixels = read_fd(fd.unwrap());
    let px = |x: usize, y: usize| u32::from_ne_bytes(pixels[y * stride + x * 4..][..4].try_into().unwrap());
    assert_eq!(px(90, 25), 0xff00_0000);
    assert_eq!(px(110, 25), 0xffff_ffff);
}

#[test]
fn pdf_page_out_of_range_is_an_error() {
    let file = sample_pdf();
    let helper = Helper::start("pdf", file.path());
    let (reply, _) = helper.ask(Msg::new(OP_RENDER, 5, 400, 4096, 0));
    assert_eq!((reply.op, reply.a), (proto::OP_ERROR, ERR_RANGE));
}

#[test]
fn broken_pdf_is_an_error_and_ends_the_helper() {
    let file = temp_with(b"%PDF-1.7\nnot really");
    let mut helper = Helper::start("pdf", file.path());
    proto::send(helper.sock.as_fd(), &Msg::new(OP_INFO, 0, 0, 0, 0), None).unwrap();
    let (reply, detail, _) = proto::recv_with(helper.sock.as_fd()).unwrap().expect("helper closed the socket");
    assert_eq!((reply.op, reply.a), (proto::OP_ERROR, ERR_DAMAGED));
    assert!(!detail.is_empty());
    assert!(helper.child.wait().unwrap().success());
}

/// One 300 x 100 pt page with "Hello Quick Look" on a baseline 50 pt from the top.
fn stream(data: &[u8]) -> String {
    let hex: String = data.iter().map(|b| format!("{b:02x}")).collect();
    format!("<</Length {}/Filter/ASCIIHexDecode>>\nstream\n{hex}\nendstream", hex.len())
}

/// A PDF of these objects, the first of them its catalog.
fn written(objects: &[Vec<u8>]) -> tempfile::NamedTempFile {
    let mut pdf = b"%PDF-1.4\n".to_vec();
    let mut table = format!("xref\n0 {}\n0000000000 65535 f \n", objects.len() + 1);
    for (i, object) in objects.iter().enumerate() {
        table += &format!("{:010} 00000 n \n", pdf.len());
        pdf.extend([format!("{} 0 obj\n", i + 1).as_bytes(), object, b"\nendobj\n"].concat());
    }
    let start = pdf.len();
    pdf.extend(format!("{table}trailer\n<</Size {}/Root 1 0 R>>\nstartxref\n{start}\n%%EOF\n", objects.len() + 1).bytes());
    temp_with(&pdf)
}

/// The file says "Helvetica" and holds no font, as many forms and older files do.
#[test]
fn a_font_the_file_only_names_shows_its_words() {
    let words = b"BT /F1 40 Tf 20 80 Td (Hello) Tj ET";
    let objects = [
        "<</Type/Catalog/Pages 2 0 R>>".to_owned(),
        "<</Type/Pages/Kids[3 0 R]/Count 1>>".to_owned(),
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]/Contents 5 0 R/Resources<</Font<</F1 4 0 R>>>>>>".to_owned(),
        "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>".to_owned(),
        stream(words),
    ];
    let file = written(&objects.map(Into::into));
    let helper = Helper::start("pdf", file.path());
    let (page, fd) = helper.ask(Msg::new(OP_RENDER, 0, 200, 200, 0));
    assert_eq!(page.op, OP_PAGE, "error code {}", page.a);
    let dark = read_fd(fd.unwrap()).as_chunks::<4>().0.iter().filter(|p| p[0] < 128).count();
    assert!(dark > 300, "{dark} dark pixels");
}

fn text_pdf() -> tempfile::NamedTempFile {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    cr.move_to(20.0, 50.0);
    cr.show_text("Hello Quick Look").unwrap();
    drop(cr);
    surface.finish();
    file
}

fn rects(bytes: &[u8], count: usize) -> Vec<[f32; 4]> {
    bytes[..count * 16]
        .as_chunks::<16>()
        .0
        .iter()
        .map(|r| std::array::from_fn(|i| f32::from_le_bytes(r[i * 4..i * 4 + 4].try_into().unwrap())))
        .collect()
}

#[test]
fn find_returns_the_word_on_its_line_with_a_top_left_origin() {
    let file = text_pdf();
    let helper = Helper::start("pdf", file.path());
    let (reply, fd) = helper.ask_with(Msg::new(OP_FIND, 0, 0, 0, 0), b"quick");
    assert_eq!((reply.op, reply.a, reply.b), (OP_FIND_REPLY, 0, 1));
    let [x0, y0, x1, y1] = rects(&read_fd(fd.unwrap()), 1)[0];
    // The word sits right of "Hello " and its box spans the baseline at y = 50.
    assert!(x0 > 60.0 && x1 > x0 && x1 < 200.0, "x {x0}..{x1}");
    assert!(y0 > 25.0 && y0 < 50.0 && y1 > 45.0 && y1 < 60.0, "y {y0}..{y1}");

    let (none, fd) = helper.ask_with(Msg::new(OP_FIND, 0, 0, 0, 0), b"absent");
    assert_eq!((none.op, none.b), (OP_FIND_REPLY, 0));
    assert!(fd.is_none());
}

#[test]
fn select_over_the_line_returns_its_text_and_rects() {
    let file = text_pdf();
    let helper = Helper::start("pdf", file.path());
    let area: Vec<u8> = [0.0f32, 0.0, 300.0, 100.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    let (reply, fd) = helper.ask_with(Msg::new(OP_SELECT, 0, SELECT_WORD, 0, 0), &area);
    assert_eq!(reply.op, OP_SELECT_REPLY);
    let bytes = read_fd(fd.unwrap());
    let count = reply.b as usize;
    assert!(count >= 1);
    let text = std::str::from_utf8(&bytes[count * 16..][..reply.a as usize]).unwrap();
    assert_eq!(text.trim(), "Hello Quick Look");
    assert!(rects(&bytes, count).iter().all(|[x0, y0, x1, y1]| x1 > x0 && y1 > y0 && *y0 < 50.0));
}

/// Nepali as the fonts from before Unicode store it: "g]kfn" shows as "नेपाल" in them.
#[test]
fn nepali_of_an_old_font_is_found_and_copied_as_it_shows() {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(12.0);
    cr.move_to(20.0, 50.0);
    cr.show_text("g]kfn ;/sf/ lzIff ljefu").unwrap();
    drop(cr);
    surface.finish();
    let helper = Helper::start("pdf", file.path());
    let (reply, fd) = helper.ask_with(Msg::new(OP_FIND, 0, 0, 0, 0), "शिक्षा".as_bytes());
    assert_eq!((reply.op, reply.b), (OP_FIND_REPLY, 1));
    let [x0, _, x1, _] = rects(&read_fd(fd.unwrap()), 1)[0];
    assert!(x0 > 60.0 && x1 < 140.0, "x {x0}..{x1}");
    let area: Vec<u8> = [0.0_f32, 0.0, 300.0, 100.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    let (reply, fd) = helper.ask_with(Msg::new(OP_SELECT, 0, SELECT_WORD, 0, 0), &area);
    let bytes = read_fd(fd.unwrap());
    let text = std::str::from_utf8(&bytes[reply.b as usize * 16..][..reply.a as usize]).unwrap();
    assert_eq!(text.trim(), "नेपाल सरकार शिक्षा विभाग");
}

/// The tables of a font with nothing in it but which letters its glyphs are: the plain ones by its own list, glyph 10 as
/// the r over a letter (6 and 7), glyph 12 as another shape of the sign i (4).
fn letters_of_a_font() -> Vec<u8> {
    let words = |all: &[u16]| all.iter().flat_map(|w| w.to_be_bytes()).collect::<Vec<u8>>();
    let letters = [(1, 'क'), (2, 'म'), (3, 'ल'), (4, 'ि'), (5, 'ा'), (6, 'र'), (7, '्'), (8, 'छ'), (9, 'प'), (13, ' ')];
    let mut cmap = words(&[0, 1, 3, 10, 0, 12, 12, 0, 0, 16 + 12 * 10, 0, 0, 0, 10]);
    for (glyph, letter) in letters {
        cmap.extend([u32::from(letter), u32::from(letter), glyph].iter().flat_map(|w| w.to_be_bytes()));
    }
    // The version, and where the scripts (none), the features and the lookups are.
    let mut gsub = words(&[1, 0, 10, 12, 38]);
    gsub.extend(words(&[0, 2]));
    gsub.extend([b"rphf", &[0, 14][..], b"pres", &[0, 20]].concat());
    gsub.extend(words(&[0, 1, 0, 0, 1, 1]));
    gsub.extend(words(&[2, 6, 38]));
    // Two glyphs that become one, and one that becomes another.
    gsub.extend(words(&[4, 0, 1, 8, /**/ 1, 8, 1, 14, /**/ 1, 1, 6, /**/ 1, 4, /**/ 10, 2, 7]));
    gsub.extend(words(&[1, 0, 1, 8, /**/ 2, 8, 1, 12, /**/ 1, 1, 4]));
    let mut font = [&[0, 1, 0, 0][..], &words(&[2, 0, 0, 0])].concat();
    let mut at = 12 + 2 * 16;
    for (name, table) in [(b"GSUB", &gsub), (b"cmap", &cmap)] {
        font.extend(name);
        font.extend([0, at, table.len() as u32].iter().flat_map(|w| w.to_be_bytes()));
        at += table.len() as u32;
    }
    [font, gsub, cmap].concat()
}

/// Word names the glyphs of a syllable one by one after its letters, though they are drawn in another order.
#[test]
fn nepali_that_the_file_names_wrongly_is_read_from_its_font() {
    let says: String = [(12, 'म'), (2, 'ि'), (3, 'ल'), (5, 'ा'), (9, 'प'), (8, 'र'), (10, 'छ'), (13, ' ')]
        .iter()
        .map(|(glyph, letter)| format!("<{glyph:04x}> <{:04x}>\n", u32::from(*letter)))
        .collect();
    let says = format!("begincmap\n1 begincodespacerange\n<0000> <ffff>\nendcodespacerange\n8 beginbfchar\n{says}endbfchar\nendcmap");
    let file = written(&[
        b"<</Type/Catalog/Pages 2 0 R>>".to_vec(),
        b"<</Type/Pages/Kids[3 0 R]/Count 1>>".to_vec(),
        b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>>>>>".to_vec(),
        stream(b"BT /F1 20 Tf 20 50 Td <000c000200030005 0009 000d 00090008000a> Tj ET").into_bytes(),
        b"<</Type/Font/Subtype/Type0/BaseFont/AAAAAA+Own/Encoding/Identity-H/DescendantFonts[6 0 R]/ToUnicode 7 0 R>>".to_vec(),
        b"<</Type/Font/Subtype/CIDFontType2/BaseFont/AAAAAA+Own/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>\
          /DW 500/W[10[0]]/CIDToGIDMap/Identity/FontDescriptor 8 0 R>>".to_vec(),
        stream(says.as_bytes()).into_bytes(),
        b"<</Type/FontDescriptor/FontName/AAAAAA+Own/Flags 4/FontBBox[0 -200 1000 800]/ItalicAngle 0/Ascent 800/Descent -200/CapHeight 700\
          /StemV 80/FontFile2 9 0 R>>".to_vec(),
        stream(&letters_of_a_font()).into_bytes(),
    ]);
    let helper = Helper::start("pdf", file.path());
    let area: Vec<u8> = [0.0_f32, 0.0, 200.0, 100.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    let (reply, fd) = helper.ask_with(Msg::new(OP_SELECT, 0, SELECT_WORD, 0, 0), &area);
    let bytes = read_fd(fd.unwrap());
    let text = std::str::from_utf8(&bytes[reply.b as usize * 16..][..reply.a as usize]).unwrap();
    assert_eq!(text.trim(), "मिलाप पर्छ");
    let (reply, fd) = helper.ask_with(Msg::new(OP_FIND, 0, 0, 0, 0), "पर्छ".as_bytes());
    assert_eq!((reply.op, reply.b), (OP_FIND_REPLY, 1));
    let [x0, _, x1, _] = rects(&read_fd(fd.unwrap()), 1)[0];
    assert!((79.0..81.0).contains(&x0) && (99.0..101.0).contains(&x1), "x {x0}..{x1}");
}

#[test]
fn hindi_of_an_old_font_is_found_and_copied_as_it_shows() {
    // "भारतीय बैंक", with letters named by their numbers and the font parted in two.
    let page = "BT 20 50 Td /F1 20 Tf (\\001\\002\\002) Tj /F2 20 Tf (\\001) Tj /F1 20 Tf (\\003\\002\\004\\005\\002) Tj /F2 20 Tf (\\002) Tj /F1 20 Tf \
                (\\006\\002) Tj /F2 20 Tf (\\003\\004\\005) Tj ET";
    let font = |names: &str| format!("<</Type/Font/Subtype/Type1/BaseFont/AkrutiOfficePriyaNormal/FirstChar 1/LastChar 6/Widths[500 500 500 500 500 500]/Encoding<</Differences[1{names}]>>>>");
    let file = written(&[
        b"<</Type/Catalog/Pages 2 0 R>>".to_vec(),
        b"<</Type/Pages/Kids[3 0 R]/Count 1>>".to_vec(),
        b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 100]/Contents 4 0 R/Resources<</Font<</F1 5 0 R/F2 6 0 R>>>>>>".to_vec(),
        stream(page.as_bytes()).into_bytes(),
        font("/G158/G184/G247/G250/G161/G164").into_bytes(),
        font("/G163/G32/G255/G136/G197").into_bytes(),
    ]);
    let helper = Helper::start("pdf", file.path());
    let area: Vec<u8> = [0.0_f32, 0.0, 300.0, 100.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    let (reply, fd) = helper.ask_with(Msg::new(OP_SELECT, 0, SELECT_WORD, 0, 0), &area);
    let bytes = read_fd(fd.unwrap());
    let text = std::str::from_utf8(&bytes[reply.b as usize * 16..][..reply.a as usize]).unwrap();
    assert_eq!(text.trim(), "भारतीय बैंक");
    let (reply, _) = helper.ask_with(Msg::new(OP_FIND, 0, 0, 0, 0), "बैंक".as_bytes());
    assert_eq!((reply.op, reply.b), (OP_FIND_REPLY, 1));
}

#[test]
fn lines_of_one_length_stay_apart_in_a_selection() {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(300.0, 200.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.set_font_size(20.0);
    for line in 0..4 {
        cr.move_to(20.0, 50.0 + 21.0 * f64::from(line));
        cr.show_text("Hello Quick Look").unwrap();
    }
    drop(cr);
    surface.finish();
    let helper = Helper::start("pdf", file.path());
    let area: Vec<u8> = [0.0f32, 0.0, 300.0, 200.0].iter().flat_map(|v| v.to_le_bytes()).collect();
    let (reply, fd) = helper.ask_with(Msg::new(OP_SELECT, 0, SELECT_WORD, 0, 0), &area);
    let lines = rects(&read_fd(fd.unwrap()), reply.b as usize);
    assert_eq!(lines.len(), 4, "{lines:?}");
    assert!(lines.is_sorted_by(|a, b| a[3] <= b[1] + 0.01), "no strip is marked twice: {lines:?}");
}


/// Two 200 x 100 pt pages; page 1 links to page 2 at (10, 10, 60, 30), to a URI at (100, 50, 180, 70) and to the
/// named dest on page 2 at (10, 50, 60, 70).
fn linked_pdf() -> tempfile::NamedTempFile {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(200.0, 100.0, file.path()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.tag_begin("Link", "page=2 rect=[10 10 50 20]");
    cr.tag_end("Link");
    cr.tag_begin("Link", "uri='https://example.org/a' rect=[100 50 80 20]");
    cr.tag_end("Link");
    cr.tag_begin("Link", "dest='two' rect=[10 50 50 20]");
    cr.tag_end("Link");
    cr.show_page().unwrap();
    cr.tag_begin("cairo.dest", "name='two' x=0 y=0");
    cr.tag_end("cairo.dest");
    cr.show_page().unwrap();
    drop(cr);
    surface.finish();
    file
}

#[test]
fn pdf_links_give_their_area_and_target() {
    let file = linked_pdf();
    let helper = Helper::start("pdf", file.path());
    let (reply, fd) = helper.ask(Msg::new(proto::OP_LINKS, 0, 0, 0, 0));
    assert_eq!((reply.op, reply.a, reply.b), (proto::OP_LINKS_REPLY, 0, 3));
    let bytes = read_fd(fd.unwrap());
    let f = |i: usize| f32::from_le_bytes(bytes[i * 4..][..4].try_into().unwrap()).round();
    let u = |i: usize| u32::from_le_bytes(bytes[i * 4..][..4].try_into().unwrap());
    let mut links: Vec<_> = (0..3).map(|r| ([f(r * 6), f(r * 6 + 1), f(r * 6 + 2), f(r * 6 + 3)], u(r * 6 + 4), u(r * 6 + 5))).collect();
    links.sort_by(|a, b| (a.1, a.0[1]).partial_cmp(&(b.1, b.0[1])).unwrap());
    assert_eq!(links[0], ([10.0, 10.0, 60.0, 30.0], proto::LINK_PAGE, 1));
    assert_eq!(links[1], ([10.0, 50.0, 60.0, 70.0], proto::LINK_PAGE, 1));
    assert_eq!(links[2], ([100.0, 50.0, 180.0, 70.0], proto::LINK_URI, 21));
    assert_eq!(&bytes[72..], b"https://example.org/a");
    let (none, fd) = helper.ask(Msg::new(proto::OP_LINKS, 1, 0, 0, 0));
    assert_eq!((none.op, none.b), (proto::OP_LINKS_REPLY, 0));
    assert!(fd.is_none());
}

#[test]
fn pdf_outline_is_flat_in_reading_order() {
    let file = tempfile::Builder::new().suffix(".pdf").tempfile().unwrap();
    let surface = cairo::PdfSurface::new(200.0, 100.0, file.path()).unwrap();
    let first = surface.add_outline(cairo::PDF_OUTLINE_ROOT, "One", "page=1", cairo::PdfOutline::OPEN).unwrap();
    surface.add_outline(first, "One a", "page=2", cairo::PdfOutline::empty()).unwrap();
    surface.add_outline(cairo::PDF_OUTLINE_ROOT, "Two", "page=3", cairo::PdfOutline::empty()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for _ in 0..3 {
        cr.show_page().unwrap();
    }
    drop(cr);
    surface.finish();
    let helper = Helper::start("pdf", file.path());
    let (reply, fd) = helper.ask(Msg::new(proto::OP_OUTLINE, 0, 0, 0, 0));
    assert_eq!((reply.op, reply.b), (proto::OP_OUTLINE_REPLY, 3));
    let bytes = read_fd(fd.unwrap());
    assert_eq!(chapters(&bytes, 3).iter().map(|c| (c.1, c.2, c.4.as_str())).collect::<Vec<_>>(), [(0, 0, "One"), (1, 1, "One a"), (0, 2, "Two")]);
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
fn pdf_without_outline_has_none() {
    let file = sample_pdf();
    let helper = Helper::start("pdf", file.path());
    let (reply, fd) = helper.ask(Msg::new(proto::OP_OUTLINE, 0, 0, 0, 0));
    assert_eq!((reply.op, reply.b), (proto::OP_OUTLINE_REPLY, 0));
    assert!(fd.is_none());
}
