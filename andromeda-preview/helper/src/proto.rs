//! Wire format between `andromeda-preview` and this helper: one `SOCK_SEQPACKET` message per request or reply,
//! six little-endian u32 words, and at most one fd (a sealed memfd with pixels or text).

use rustix::fd::{AsFd, BorrowedFd, OwnedFd};
use rustix::net::{
    RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags, SendAncillaryBuffer, SendAncillaryMessage, SendFlags,
};
use std::io::{IoSlice, IoSliceMut};
use std::mem::MaybeUninit;

pub const OP_INFO: u32 = 1;
/// a = page index, its two top bits the quarter turns clockwise the page shows at, b = target width in pixels, c = max
/// height in pixels.
pub const OP_RENDER: u32 = 2;
/// A part of a page: a = page index and turn as for `OP_RENDER`, b = whole page width in pixels (the scale), c = x, d = y,
/// e = tile width << 16 | tile height, all in pixels of that scale. Reply `OP_PAGE` with the tile.
pub const OP_RENDER_TILE: u32 = 15;
pub const OP_TEXT: u32 = 3;
pub const OP_CARD: u32 = 18;
pub const OP_CARD_REPLY: u32 = 0x8f;
/// Next video frame. Reply `OP_FRAME` or `OP_END`.
pub const OP_FRAME: u32 = 4;
/// a = frame id: the window no longer shows that frame, so its buffer can be reused.
pub const OP_RELEASE: u32 = 5;
/// a = page index; payload = the UTF-8 query (case and diacritics ignored, may span lines). Reply `OP_FIND_REPLY`.
pub const OP_FIND: u32 = 6;
/// a = page index, b = `SELECT_*` unit; payload = 4 f32 (x0, y0, x1, y1) in points, origin top left.
/// Reply `OP_SELECT_REPLY`.
pub const OP_SELECT: u32 = 7;
/// a = page, b = `annotate::ANNOT_*`, c = 0xRRGGBB; fd = sealed memfd with the body. Reply `OP_ANNOT_REPLY`.
pub const OP_ANNOT_ADD: u32 = 8;
/// b = annotation id. Reply `OP_ANNOT_REPLY`.
pub const OP_ANNOT_REMOVE: u32 = 9;
/// fd = a file open for writing: the document with its annotations goes there. Reply `OP_SAVED`.
/// a = 1: annotations hidden with `OP_ANNOT_SHOW` leave the document for good first.
pub const OP_SAVE: u32 = 10;
/// fd = the write end of a pipe: interleaved F32LE PCM goes there until the end of the stream. Reply `OP_AUDIO_REPLY`.
pub const OP_AUDIO: u32 = 11;
/// Reply `OP_TEXT_REPLY` with "title\nartist\nalbum".
pub const OP_TAGS: u32 = 12;
/// Reply `OP_COVER_REPLY`, or `ERR_RANGE` without a cover.
pub const OP_COVER: u32 = 13;
/// a = bucket count (1..=`MAX_PEAKS`): decodes the whole audio stream as fast as it can. Reply `OP_PEAKS_REPLY`.
/// The window asks a helper of its own for it, so playback in the other helper never waits on it.
pub const OP_PEAKS: u32 = 14;
/// a = page index. Reply `OP_LINKS_REPLY`.
pub const OP_LINKS: u32 = 16;
/// Reply `OP_OUTLINE_REPLY`.
pub const OP_OUTLINE: u32 = 17;
/// a = `PAPER_*`: pages and tiles drawn from here on show on that paper. No reply.
pub const OP_PAPER: u32 = 19;
/// a = page index: the marks a person made there, the ones already in the file included. Reply `OP_MARKS_REPLY`.
pub const OP_MARKS: u32 = 20;
/// b = annotation id, c = 1 to show it or 0 to hide it. Reply `OP_ANNOT_REPLY`.
pub const OP_ANNOT_SHOW: u32 = 21;
/// b = annotation id, c = 0xRRGGBB. Reply `OP_ANNOT_REPLY`.
pub const OP_ANNOT_COLOR: u32 = 22;
/// b = annotation id. Reply `OP_ANNOT_TEXT_REPLY`.
pub const OP_ANNOT_TEXT: u32 = 23;
/// a = page index: the sizes of that page and the ones after it. Reply `OP_SIZES_REPLY`.
pub const OP_SIZES: u32 = 24;
pub const PAPER_WHITE: u32 = 0;
pub const PAPER_CREAM: u32 = 1;
pub const PAPER_DARK: u32 = 2;
pub const LINK_PAGE: u32 = 0;
pub const LINK_URI: u32 = 1;
pub const MAX_PEAKS: u32 = 1024;
pub const SELECT_GLYPH: u32 = 0;
pub const SELECT_WORD: u32 = 1;
pub const SELECT_LINE: u32 = 2;

/// a = kind (KIND_*), b = page count, c/d = first page size in 1/100 pt.
pub const OP_INFO_REPLY: u32 = 0x81;
/// a = page, b = width, c = height, d = stride; fd = ARGB32 premultiplied pixels (cairo layout).
pub const OP_PAGE: u32 = 0x82;
/// a = byte length, b = 1 when cut at the size limit; fd = UTF-8 text.
pub const OP_TEXT_REPLY: u32 = 0x83;
/// a = width, b = height, c = DRM fourcc, d = plane count, e = frame id. Payload: u64 modifier, u64 pts in ns,
/// then per plane u32 fd index, u32 offset, u32 stride. One fd per distinct buffer (dmabuf or sealed memfd).
pub const OP_FRAME_REPLY: u32 = 0x84;
/// End of stream.
pub const OP_END: u32 = 0x85;
/// a = page, b = hit count; fd (when b > 0) = b rects of 4 f32 (x0, y0, x1, y1) in points, origin top left.
pub const OP_FIND_REPLY: u32 = 0x86;
/// a = text length in bytes, b = rect count; fd (when a or b > 0) = b rects of 4 f32 in points (origin top left), then the UTF-8 text.
pub const OP_SELECT_REPLY: u32 = 0x87;
/// a = page, b = annotation id.
pub const OP_ANNOT_REPLY: u32 = 0x88;
pub const OP_SAVED: u32 = 0x89;
/// a = rate, b = channels (always 48000 and 2).
pub const OP_AUDIO_REPLY: u32 = 0x8a;
/// a = byte length; fd = the encoded image.
pub const OP_COVER_REPLY: u32 = 0x8b;
/// a = bucket count; fd = one u8 per bucket, the loudest absolute sample in it scaled to 0..=255.
pub const OP_PEAKS_REPLY: u32 = 0x8c;
/// a = page, b = link count; fd (when b > 0) = b records of 4 f32 (x0, y0, x1, y1) in points, origin top left,
/// u32 `LINK_*`, u32 target page index or URI byte length; then the URIs of the `LINK_URI` records in order.
pub const OP_LINKS_REPLY: u32 = 0x8d;
/// b = entry count; fd (when b > 0) = per entry in reading order u32 depth (0 = top), u32 target page index
/// (`u32::MAX` for none), u32 title byte length; then the UTF-8 titles in order.
pub const OP_OUTLINE_REPLY: u32 = 0x8e;
/// a = page, b = marks; the fd (b > 0) holds b records, bottom mark first: 4 f32 in points (origin top left), then
/// u32 annotation id, u32 `ANNOT_*` kind and u32 0xRRGGBB.
pub const OP_MARKS_REPLY: u32 = 0x90;
/// a = byte length of what the mark says, b = byte length of who made it; fd (when a or b > 0) = both, UTF-8.
pub const OP_ANNOT_TEXT_REPLY: u32 = 0x91;
/// a = page index, b = page count (at most `MAX_SIZES`; fewer than asked for only at the end); fd = b sizes of 2 f32
/// (width, height) in points, page rotation applied.
pub const OP_SIZES_REPLY: u32 = 0x92;
pub const MAX_SIZES: u32 = 4096;
/// a = ERR_*.
pub const OP_ERROR: u32 = 0xff;

pub const KIND_TEXT: u32 = 1;
pub const KIND_PDF: u32 = 2;
/// Info reply for media: b = width, c = height, d = duration in ms, e = FLAG_* bits.
pub const KIND_MEDIA: u32 = 3;
pub const FLAG_VIDEO: u32 = 1;
pub const FLAG_AUDIO: u32 = 2;
/// Set when frames come as dmabufs from a hardware decoder.
pub const FLAG_HW_DECODE: u32 = 4;

pub const ERR_BAD_REQUEST: u32 = 1;
pub const ERR_DECODE: u32 = 2;
pub const ERR_RANGE: u32 = 3;
pub const ERR_TOO_LARGE: u32 = 4;
pub const ERR_BINARY: u32 = 5;
/// The window holds too many frames: release some first.
pub const ERR_BUSY: u32 = 6;
/// A fresh PDF helper accepts a UTF-8 password in the first OP_INFO payload.
pub const ERR_PASSWORD: u32 = 7;
pub const ERR_NOT_PDF: u32 = 8;
pub const ERR_DAMAGED: u32 = 9;
pub const ERR_ENCRYPTION: u32 = 10;
pub const ERR_PERMISSION: u32 = 11;
pub const ERR_MISSING: u32 = 12;

pub const WORDS: usize = 6;
pub const SIZE: usize = WORDS * 4;
pub const MAX_PAYLOAD: usize = 256;
pub const MAX_FDS: usize = 4;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Msg {
    pub op: u32,
    pub a: u32,
    pub b: u32,
    pub c: u32,
    pub d: u32,
    pub e: u32,
}

impl Msg {
    #[must_use]
    pub const fn new(op: u32, a: u32, b: u32, c: u32, d: u32) -> Self {
        Self { op, a, b, c, d, e: 0 }
    }

    #[must_use]
    pub const fn error(code: u32) -> Self {
        Self::new(OP_ERROR, code, 0, 0, 0)
    }

    #[must_use]
    pub fn encode(&self) -> [u8; SIZE] {
        let mut out = [0u8; SIZE];
        for (i, w) in [self.op, self.a, self.b, self.c, self.d, self.e].iter().enumerate() {
            out[i * 4..i * 4 + 4].copy_from_slice(&w.to_le_bytes());
        }
        out
    }

    #[must_use]
    pub fn decode(bytes: &[u8; SIZE]) -> Self {
        let w = |i: usize| u32::from_le_bytes([bytes[i * 4], bytes[i * 4 + 1], bytes[i * 4 + 2], bytes[i * 4 + 3]]);
        Self { op: w(0), a: w(1), b: w(2), c: w(3), d: w(4), e: w(5) }
    }
}

/// Sends one message with an optional fd.
///
/// # Errors
/// The socket error.
pub fn send(sock: BorrowedFd<'_>, msg: &Msg, fd: Option<BorrowedFd<'_>>) -> std::io::Result<()> {
    send_with(sock, msg, &[], fd.as_slice())
}

/// Sends one message with a payload after the header and up to `MAX_FDS` fds.
///
/// # Errors
/// The socket error.
pub fn send_with(sock: BorrowedFd<'_>, msg: &Msg, payload: &[u8], fds: &[BorrowedFd<'_>]) -> std::io::Result<()> {
    debug_assert!(payload.len() <= MAX_PAYLOAD && fds.len() <= MAX_FDS);
    let bytes = msg.encode();
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(MAX_FDS))];
    let mut control = SendAncillaryBuffer::new(&mut space);
    if !fds.is_empty() {
        control.push(SendAncillaryMessage::ScmRights(fds));
    }
    rustix::net::sendmsg(sock, &[IoSlice::new(&bytes), IoSlice::new(payload)], &mut control, SendFlags::NOSIGNAL)?;
    Ok(())
}

/// Receives one message without a payload; `None` when the peer closed the socket.
///
/// # Errors
/// The socket error, or `InvalidData` for a message of the wrong size.
pub fn recv(sock: BorrowedFd<'_>) -> std::io::Result<Option<(Msg, Option<OwnedFd>)>> {
    match recv_with(sock)? {
        Some((msg, payload, fd)) if payload.is_empty() => Ok(Some((msg, fd))),
        Some(_) => Err(std::io::Error::from(std::io::ErrorKind::InvalidData)),
        None => Ok(None),
    }
}

/// A message, its payload and its fd.
pub type Received = (Msg, Vec<u8>, Option<OwnedFd>);

/// Receives one message with up to `MAX_PAYLOAD` bytes after the header; `None` when the peer closed the socket.
///
/// # Errors
/// The socket error, or `InvalidData` for a short or truncated message.
pub fn recv_with(sock: BorrowedFd<'_>) -> std::io::Result<Option<Received>> {
    let mut bytes = [0u8; SIZE + MAX_PAYLOAD];
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
    let mut control = RecvAncillaryBuffer::new(&mut space);
    let got = rustix::net::recvmsg(
        sock.as_fd(),
        &mut [IoSliceMut::new(&mut bytes)],
        &mut control,
        RecvFlags::CMSG_CLOEXEC,
    )?;
    let mut fd = None;
    for message in control.drain() {
        if let RecvAncillaryMessage::ScmRights(fds) = message {
            for received in fds {
                fd.get_or_insert(received);
            }
        }
    }
    if got.bytes == 0 {
        return Ok(None);
    }
    if got.bytes < SIZE || got.flags.intersects(rustix::net::ReturnFlags::TRUNC | rustix::net::ReturnFlags::CTRUNC) {
        return Err(std::io::Error::from(std::io::ErrorKind::InvalidData));
    }
    let header: &[u8; SIZE] = bytes[..SIZE].try_into().map_err(|_| std::io::ErrorKind::InvalidData)?;
    let msg = Msg::decode(header);
    let payload = bytes[SIZE..got.bytes].to_vec();
    if msg.op == OP_INFO && !payload.is_empty() {
        bytes[SIZE..got.bytes].fill(0);
        std::hint::black_box(&bytes);
    }
    Ok(Some((msg, payload, fd)))
}
