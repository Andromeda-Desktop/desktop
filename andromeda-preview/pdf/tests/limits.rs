//! What a crafted file may claim.

use andromeda_pdf::doc::Doc;
use andromeda_pdf::object::{Dict, Stream};
use andromeda_pdf::qpdf::{Decode, Write};
use std::io::Write as _;
use std::sync::Arc;

const MIB: usize = 1 << 20;

/// A Flate stream of `mib` MiB of zeros: one packed MiB, repeated.
fn zeros(mib: usize) -> Stream {
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::new(6));
    z.write_all(&vec![0; MIB]).unwrap();
    z.flush().unwrap();
    let first = z.get_ref().len();
    z.write_all(&vec![0; MIB]).unwrap();
    z.flush().unwrap();
    let packed = z.get_ref();
    let mut data = packed[..first].to_vec();
    for _ in 1..mib {
        data.extend_from_slice(&packed[first..]);
    }
    Stream { dict: Dict::default().with("Filter", "FlateDecode"), data: Some(Arc::new(data)) }
}

#[test]
fn a_stream_that_unpacks_past_the_limit_is_not_read() {
    let surface = cairo::PdfSurface::for_stream(300.0, 400.0, Vec::<u8>::new()).unwrap();
    cairo::Context::new(&surface).unwrap().show_page().unwrap();
    let bytes = *surface.finish_output_stream().unwrap().downcast::<Vec<u8>>().unwrap();
    let mut doc = Doc::open(bytes, b"").unwrap();
    let page = doc.pages()[0].id;
    let small = doc.add(zeros(4));
    let large = doc.add(zeros(513));
    doc.change(page, |d| {
        d.set("Small", small);
        d.set("Large", large);
    });
    doc.commit(vec![0]);
    let again = Doc::open(doc.save(&Write::default()).unwrap(), b"").unwrap();
    let page = again.get(again.pages()[0].id);
    let read = |key| again.data(page.dict().unwrap().get(key).unwrap().id().unwrap(), Decode::General);
    assert_eq!(read("Small").unwrap().len(), 4 * MIB);
    assert!(read("Large").is_none());
}
