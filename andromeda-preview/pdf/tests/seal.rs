//! Seals: who made one, and what changed since, whatever the file says about it.

use andromeda_pdf::cms::{State, Trust};
use andromeda_pdf::doc::Doc;
use andromeda_pdf::form;
use andromeda_pdf::marks::{self, New as Mark, Picture};
use andromeda_pdf::near::Type;
use andromeda_pdf::object::{Dict, Obj, numbers};
use andromeda_pdf::qpdf::{Protect, Write};
use andromeda_pdf::seal::{self, Change, New};
use std::fs;
use std::path::PathBuf;
use std::process::Command;

/// Certificates made for one test, in a folder that goes with it.
struct Keys(PathBuf);

impl Drop for Keys {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

impl Keys {
    fn new(test: &str) -> Self {
        let keys = Self(std::env::temp_dir().join(format!("andromeda-seal-{test}-{}", std::process::id())));
        fs::create_dir_all(&keys.0).unwrap();
        keys
    }

    fn openssl(&self, args: &str) {
        let args: Vec<&str> = args.split('|').collect();
        let out = Command::new("openssl").args(args).current_dir(&self.0).output().expect("these tests make certificates with openssl");
        assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    }

    /// A certificate that vouches for itself.
    fn own(&self, file: &str, name: &str) {
        self.openssl(&format!("req|-x509|-newkey|ec|-pkeyopt|ec_paramgen_curve:prime256v1|-nodes|-keyout|{file}.key|-out|{file}.pem|-days|30|-subj|/CN={name}|-utf8"));
    }

    /// One that `by` vouches for.
    fn vouched(&self, file: &str, name: &str, by: &str, purpose: &str) {
        fs::write(self.0.join("ext"), format!("keyUsage=digitalSignature\nextendedKeyUsage={purpose}\n")).unwrap();
        self.openssl(&format!("req|-newkey|rsa:2048|-nodes|-keyout|{file}.key|-out|{file}.csr|-subj|/CN={name}"));
        self.openssl(&format!("x509|-req|-in|{file}.csr|-CA|{by}.pem|-CAkey|{by}.key|-CAcreateserial|-days|20|-extfile|ext|-out|{file}.pem"));
    }

    fn pem(&self, file: &str) -> Vec<u8> {
        fs::read(self.0.join(format!("{file}.pem"))).unwrap()
    }

    fn seal(&self, doc: &mut Doc, file: &str, new: &New<'_>) -> Vec<u8> {
        self.seal_as(doc, file, new, true)
    }

    /// `cades`: the signature says which certificate made it.
    fn seal_as(&self, doc: &mut Doc, file: &str, new: &New<'_>, cades: bool) -> Vec<u8> {
        let open = doc.sealed(new).unwrap();
        let mut bytes = open.bytes;
        let mut told = bytes[..open.at - 1].to_vec();
        told.extend_from_slice(&bytes[open.at + open.room + 1..]);
        fs::write(self.0.join("told"), told).unwrap();
        self.openssl(&format!("cms|-sign|-binary|{}-in|told|-signer|{file}.pem|-inkey|{file}.key|-outform|DER|-out|made", if cades { "-cades|" } else { "" }));
        let hex: String = fs::read(self.0.join("made")).unwrap().iter().map(|b| format!("{b:02X}")).collect();
        bytes[open.at..open.at + hex.len()].copy_from_slice(hex.as_bytes());
        bytes
    }
}

/// Two pages, a field for a name and a box for a signature.
fn paper() -> Vec<u8> {
    let surface = cairo::PdfSurface::for_stream(400.0, 300.0, Vec::<u8>::new()).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    for text in ["The rent is 25,000 a month", "Second page"] {
        cr.move_to(20.0, 50.0);
        cr.show_text(text).unwrap();
        cr.show_page().unwrap();
    }
    drop(cr);
    let mut doc = open(&surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap());
    let page = doc.pages()[0].id;
    let field = |kind: &str, name: &str, y: f64| {
        Dict::new().with("Type", "Annot").with("Subtype", "Widget").with("FT", kind).with("T", Obj::text(name)).with("F", 4)
            .with("Rect", numbers(&[20.0, y, 220.0, y + 40.0])).with("P", page).with("DA", Obj::Str(b"/Helv 10 Tf 0 g".to_vec()))
    };
    let name = doc.add(field("Tx", "Tenant", 150.0));
    let sign = doc.add(field("Sig", "Signature", 60.0));
    let both = vec![Obj::Ref(name), Obj::Ref(sign)];
    doc.change(page, |d| d.set("Annots", both.clone()));
    let root = doc.root_id();
    doc.change(root, |d| d.set("AcroForm", Dict::new().with("Fields", both)));
    doc.commit(vec![0]);
    doc.save_whole(&Write::default()).unwrap()
}

fn open(bytes: &[u8]) -> Doc {
    Doc::open(bytes.to_vec(), b"").unwrap()
}

fn field(doc: &Doc, name: &str) -> u32 {
    form::fields(doc).into_iter().find(|f| f.label == name).unwrap().id
}

fn keep(doc: &Doc) -> Vec<u8> {
    doc.save(&Write::default()).unwrap()
}

/// How many pixels are dark in a part of a page, in points from its top left.
fn ink(bytes: &[u8], page: i32, [x0, y0, x1, y1]: [usize; 4]) -> usize {
    let doc = poppler::Document::from_bytes(&glib::Bytes::from(bytes), None).unwrap();
    let mut surface = cairo::ImageSurface::create(cairo::Format::ARgb32, 800, 600).unwrap();
    let cr = cairo::Context::new(&surface).unwrap();
    cr.scale(2.0, 2.0);
    cr.set_source_rgb(1.0, 1.0, 1.0);
    cr.paint().unwrap();
    doc.page(page).unwrap().render(&cr);
    drop(cr);
    let stride = usize::try_from(surface.stride()).unwrap();
    let data = surface.data().unwrap();
    (y0 * 2..y1 * 2).flat_map(|y| (x0 * 2..x1 * 2).map(move |x| y * stride + x * 4)).filter(|&i| data[i] < 128).count()
}

#[test]
fn a_seal_holds_and_tells_what_came_after_it() {
    let keys = Keys::new("holds");
    keys.own("own", "आशा राई");
    let mut doc = open(&paper());
    let box_ = field(&doc, "Signature");
    let picture = Picture { width: 4, height: 2, rgb: vec![0; 24], alpha: vec![255; 8] };
    let new = New { field: Some(box_), picture: Some(&picture), name: "आशा राई", line: "Sealed by आशा राई", reason: "I agree", ..New::default() };
    let sealed = keys.seal(&mut doc, "own", &new);
    assert_eq!(doc.edits(), 0, "making it changes nothing in the open document");

    let read = seal::read(&open(&sealed), b"");
    let [one] = read.as_slice() else { panic!("{read:?}") };
    assert_eq!((one.signer.state, one.signer.trust, one.signer.valid), (State::Sound, Trust::Own, true));
    assert_eq!((one.signer.name.as_str(), one.reason.as_str(), one.page), ("आशा राई", "I agree", Some(0)));
    assert!((one.area[0] - 20.0).abs() < 0.1 && (one.area[1] - 200.0).abs() < 0.1, "{:?}", one.area);
    assert!(one.changes.is_empty() && !one.altered && one.signer.made > 1_700_000_000);
    let (picture, line) = (ink(&sealed, 0, [20, 200, 80, 225]), ink(&sealed, 0, [20, 226, 220, 240]));
    assert!(picture > 1000 && line > 100, "{picture} {line}");

    // What people do to a sealed file goes on a list.
    let mut later = open(&sealed);
    let tenant = field(&later, "Tenant");
    form::fill(&mut later, tenant, "Mohan").unwrap();
    marks::add(&mut later, 1, &Mark::Note((30.0, 30.0), "Seen"), 0x00ff_ff00).unwrap();
    let one = seal::read(&open(&keep(&later)), b"").remove(0);
    assert_eq!(one.signer.state, State::Sound);
    assert_eq!(one.changes, [Change::Filled("Tenant".into()), Change::Marked(1)]);
    assert!(!one.altered);

    // Another page text does not, however it got in.
    let mut later = open(&sealed);
    let page = later.pages()[0].id;
    let content = later.get(page).dict().and_then(|d| d.get("Contents").and_then(Obj::id)).unwrap();
    let data = later.data(content, andromeda_pdf::qpdf::Decode::General).unwrap();
    later.set(content, andromeda_pdf::doc::packed(Dict::new(), [b"0 0 50 50 re f\n", data.as_slice()].concat()));
    later.commit(vec![0]);
    let one = seal::read(&open(&keep(&later)), b"").remove(0);
    assert_eq!((one.changes.as_slice(), one.altered), (&[Change::Page(0)][..], true));

    // One other byte under it, and it is no seal of this file.
    let at = sealed.windows(9).position(|w| w == b"/MediaBox").unwrap();
    let mut other = sealed.clone();
    other[at + 11] ^= 1;
    assert_eq!(seal::read(&open(&other), b"").remove(0).signer.state, State::Broken);
}

#[test]
fn a_seal_inside_the_font_of_a_page_is_no_way_around() {
    let keys = Keys::new("around");
    keys.own("own", "Asha Rai");
    let sealed = keys.seal(&mut open(&paper()), "own", &New::default());
    // A layer switched off, a font that draws other letters, a page taken out, a mark taken off.
    let mut font = open(&sealed);
    let id = font.ids().find(|&id| font.get(id).dict().is_some_and(|d| d.has("FontFile2") || d.has("FontFile3") || d.has("FontFile"))).unwrap();
    font.change(id, |d| d.set("Flags", 33));
    font.commit(vec![]);
    let one = seal::read(&open(&keep(&font)), b"").remove(0);
    assert!(one.altered && one.changes.contains(&Change::Page(0)), "{:?}", one.changes);

    // What only points to a page is no change when a note comes onto that page.
    let mut opens = open(&paper());
    let (root, page) = (opens.root_id(), opens.pages()[0].id);
    opens.change(root, |d| d.set("OpenAction", vec![Obj::Ref(page), Obj::from("Fit")]));
    opens.commit(vec![]);
    let mut noted = open(&keys.seal(&mut opens, "own", &New::default()));
    marks::add(&mut noted, 0, &Mark::Note((30.0, 30.0), "Seen"), 0x00ff_ff00).unwrap();
    assert_eq!(seal::read(&noted, b"").remove(0).changes, [Change::Marked(0)]);

    // The page's words taken away: what it names is gone.
    let mut gone = open(&sealed);
    let content = gone.get(gone.pages()[0].id).dict().and_then(|d| d.get("Contents").and_then(Obj::id)).unwrap();
    gone.free(content);
    gone.commit(vec![0]);
    let one = seal::read(&open(&keep(&gone)), b"").remove(0);
    assert_eq!((one.altered, one.changes), (true, vec![Change::Page(0)]));

    let mut layers = open(&sealed);
    let root = layers.root_id();
    layers.change(root, |d| d.set("OCProperties", Dict::new().with("D", Dict::new())));
    layers.commit(vec![]);
    let one = seal::read(&open(&keep(&layers)), b"").remove(0);
    assert_eq!((one.altered, one.changes), (true, vec![Change::Other]));

    let mut pages = open(&sealed);
    assert!(andromeda_pdf::pages::arrange(&mut pages, &[1, 0]));
    let one = seal::read(&open(&keep(&pages)), b"").remove(0);
    assert!(one.altered && one.changes.contains(&Change::Pages), "{:?}", one.changes);

    // A range that leaves out more than the signature itself.
    let at = sealed.windows(11).position(|w| w == b"/ByteRange ").unwrap();
    let text = String::from_utf8_lossy(&sealed[at..at + 60]).into_owned();
    let last = text.split_whitespace().nth(4).unwrap();
    let mut short = sealed.clone();
    let digit = at + text.find(last).unwrap() + last.len() - 1;
    short[digit] = if short[digit] == b'1' { b'0' } else { b'1' };
    assert_eq!(seal::read(&open(&short), b"").remove(0).signer.state, State::Broken);
}

#[test]
fn a_second_seal_keeps_the_first() {
    let keys = Keys::new("second");
    keys.own("one", "Asha Rai");
    keys.own("two", "Mohan Thapa");
    let first = keys.seal(&mut open(&paper()), "one", &New::default());
    let place = Some((1, [20.0, 200.0, 180.0, 212.0]));
    let both = keys.seal(&mut open(&first), "two", &New { place, line: "Sealed by Mohan Thapa", ..New::default() });
    assert!(both.starts_with(&first), "the first one's bytes stay");
    let read = seal::read(&open(&both), b"");
    let [one, two] = read.as_slice() else { panic!("{read:?}") };
    assert_eq!((one.signer.name.as_str(), two.signer.name.as_str()), ("Asha Rai", "Mohan Thapa"));
    assert!([one, two].iter().all(|s| s.signer.state == State::Sound && !s.altered));
    assert_eq!((one.changes.as_slice(), two.changes.as_slice()), (&[Change::Sealed(1)][..], &[][..]));
    assert_eq!((one.page, two.page), (None, Some(1)));

    // A copy written anew holds neither, and does not say that it was changed.
    let mut copy = open(&both);
    marks::add(&mut copy, 0, &Mark::Text((40.0, 100.0), "Copy", &Type::default()), 0).unwrap();
    let copy = copy.save(&Write { pack: true, protect: Protect::Open }).unwrap();
    assert!(seal::read(&open(&copy), b"").is_empty());
    assert!(ink(&copy, 1, [20, 200, 180, 212]) > 100, "what the seal showed stays");
}

#[test]
fn a_name_counts_when_someone_known_vouches_for_it() {
    let keys = Keys::new("vouched");
    keys.own("root", "Office of Certificates");
    keys.vouched("person", "Asha Rai", "root", "emailProtection");
    keys.vouched("site", "asha.example", "root", "serverAuth");
    let roots = keys.pem("root");
    let person = open(&keys.seal(&mut open(&paper()), "person", &New::default()));
    let one = seal::read(&person, &roots).remove(0);
    assert_eq!((one.signer.state, one.signer.trust, one.signer.issuer.as_str()), (State::Sound, Trust::Vouched, "Office of Certificates"));
    assert_eq!(seal::read(&person, b"").remove(0).signer.trust, Trust::None);
    let site = open(&keys.seal(&mut open(&paper()), "site", &New::default()));
    assert_eq!(seal::read(&site, &roots).remove(0).signer.trust, Trust::None, "it speaks for a web address only");
}

#[test]
fn a_name_cannot_be_written_into_the_certificate_later() {
    let keys = Keys::new("renamed");
    keys.own("own", "Asha Rai");
    keys.vouched("other", "Asha Rai", "own", "emailProtection");
    let hex = |text: &str| -> Vec<u8> { text.bytes().flat_map(|b| format!("{b:02X}").into_bytes()).collect() };
    let (from, to) = (hex("Asha Rai"), hex("Asha Roy"));
    for (file, cades) in [("own", true), ("own", false), ("other", true)] {
        let mut sealed = keys.seal_as(&mut open(&paper()), file, &New::default(), cades);
        assert_eq!(seal::read(&open(&sealed), b"").remove(0).signer.state, State::Sound);
        let places: Vec<usize> = (0..sealed.len() - from.len()).filter(|&i| sealed[i..].starts_with(&from)).collect();
        assert!(!places.is_empty());
        for at in places {
            sealed[at..at + to.len()].copy_from_slice(&to);
        }
        let one = seal::read(&open(&sealed), b"").remove(0);
        assert_ne!(one.signer.state, State::Sound, "{file} {cades}: {}", one.signer.name);
    }
}

#[test]
fn a_locked_file_stays_locked() {
    let keys = Keys::new("locked");
    keys.own("own", "Asha Rai");
    let locked = open(&paper()).save(&Write { pack: false, protect: Protect::Password("secret") }).unwrap();
    let mut doc = Doc::open(locked, b"secret").unwrap();
    let sealed = keys.seal(&mut doc, "own", &New::default());
    assert!(Doc::open(sealed.clone(), b"").is_err());
    let mut doc = Doc::open(sealed, b"secret").unwrap();
    let one = seal::read(&doc, b"").remove(0);
    assert_eq!((one.signer.state, one.altered), (State::Sound, false));
    assert!(doc.sealed(&New::default()).is_err(), "a second one would end the first");
    marks::add(&mut doc, 0, &Mark::Note((30.0, 30.0), "Seen"), 0x00ff_ff00).unwrap();
    assert!(seal::read(&doc, b"").remove(0).altered, "and so would saving a change");
}
