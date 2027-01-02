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
/// a = page, b = the kind of mark (`andromeda_pdf::marks::Kind`), c = 0xRRGGBB; fd = sealed memfd with the body
/// (`Pdf::annotate`). Reply `OP_EDIT_REPLY`, as for every change to the document.
pub const OP_ANNOT_ADD: u32 = 8;
/// b = the mark's id. Reply `OP_EDIT_REPLY`.
pub const OP_ANNOT_REMOVE: u32 = 9;
/// fd = a file open for writing: the document with its changes goes there. Reply `OP_SAVED`.
/// a = 1: without the lock it came with, for a helper that makes a copy.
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
/// a = page index, b = the link's id or 0 for a new one, c = `LINK_*`, d = target page index; fd = f32 how far down that
/// page in points (-1: its top), u32 count of the areas a new one covers, 4 f32 each, then the address of a `LINK_URI`.
/// The parts of one link change together. Reply `OP_EDIT_REPLY`, its b the id.
pub const OP_LINK_SET: u32 = 77;
/// b = the link's id: it goes, with its other parts. Reply `OP_EDIT_REPLY`.
pub const OP_LINK_REMOVE: u32 = 78;
/// Reply `OP_OUTLINE_REPLY`.
pub const OP_OUTLINE: u32 = 17;
/// Puts other chapters in place of those the document has. fd = u32 count, then the entries and the titles as in
/// `OP_OUTLINE_REPLY`, id 0 for a new one. One that is left out goes. Reply `OP_EDIT_REPLY`.
pub const OP_OUTLINE_SET: u32 = 59;
/// a = page index: looks for headings from there on, for a moment. Ask with 0 first, and then with what each reply says.
/// Reply `OP_HEADINGS_REPLY`.
pub const OP_HEADINGS: u32 = 76;
/// a = `PAPER_*`: pages and tiles drawn from here on show on that paper. No reply.
pub const OP_PAPER: u32 = 19;
/// a = page index: the marks a person made there, the ones already in the file included. Reply `OP_MARKS_REPLY`.
pub const OP_MARKS: u32 = 20;
/// b = the mark's id; payload = its new box, 4 f32 in points. Reply `OP_EDIT_REPLY`.
pub const OP_ANNOT_PLACE: u32 = 21;
/// b = the mark's id, c = 0xRRGGBB. Reply `OP_EDIT_REPLY`.
pub const OP_ANNOT_COLOR: u32 = 22;
/// b = annotation id. Reply `OP_ANNOT_TEXT_REPLY`.
pub const OP_ANNOT_TEXT: u32 = 23;
/// b = the id of a line, an arrow, a box or a circle; payload = its new ends, 4 f32 in points,
/// and how wide its pen is when that changes. Reply `OP_EDIT_REPLY`.
pub const OP_ANNOT_SHAPE: u32 = 75;
/// What people say to each other on the document; a = 1: only when a look at its first pages finds a mark. Reply
/// `OP_REMARKS_REPLY`.
pub const OP_REMARKS: u32 = 72;
/// b = the mark's id; fd = u32 bytes of a name, the name, the words of the answer, UTF-8. Reply `OP_EDIT_REPLY`, its b
/// the answer's id. The first words on a mark that is nobody else's become its own, and b is that mark.
pub const OP_REMARK_ANSWER: u32 = 73;
/// b = the mark's id, c = 1 when it is done; payload = the name of who says so. Reply `OP_EDIT_REPLY`.
pub const OP_REMARK_DONE: u32 = 74;
/// a = page index: the sizes of that page and the ones after it. Reply `OP_SIZES_REPLY`.
pub const OP_SIZES: u32 = 24;
/// What can be filled in on every page. Reply `OP_FIELDS_REPLY`.
pub const OP_FIELDS: u32 = 25;
/// b = the field's id; fd = sealed memfd with its new value in UTF-8 (none: empty). Reply `OP_EDIT_REPLY`, or
/// `ERR_READ_ONLY` or `ERR_VALUE`.
pub const OP_FIELD_SET: u32 = 26;
/// Empties the form. Reply `OP_EDIT_REPLY`.
pub const OP_FORM_CLEAR: u32 = 27;
/// a = page index: the places there that wait to be filled in, though the file has no fields for them. Reply
/// `OP_FIELDS_REPLY`, its c 1 when the page looks like one of a form + 2 when the document has no form of its own.
pub const OP_PLACES: u32 = 56;
/// Makes fields and changes them, all in one step. c = 1 for places of a page that somebody fills in, whose others still
/// wait; 0 for a form somebody makes. fd = u32 count, then per field: 4 f32 box in points, u32 its id (0 for a new one),
/// page, kind, flags, longest value or 0, group (the buttons of a new question share a number from
/// `andromeda_pdf::making::NEW` up), 1 for a line round it or 2 for one where the page has none, and the byte lengths of its
/// label, its options (one to a line) and its value + 1 (0: as it is); then those texts, field by field. Reply
/// `OP_EDIT_REPLY`, its b the id of the first.
pub const OP_FIELDS_MAKE: u32 = 57;
/// fd = u32 ids of the fields to take away. Reply `OP_EDIT_REPLY`.
pub const OP_FIELDS_DROP: u32 = 58;
/// Takes the last change back, or does it again. Reply `OP_EDIT_REPLY`, or `ERR_RANGE` when there is none.
pub const OP_UNDO: u32 = 28;
pub const OP_REDO: u32 = 29;
/// b = the id of a note or typed words; fd = sealed memfd with what it says from now on, UTF-8;
/// c = 1: after a type (`OP_TYPE_REPLY`) that the words get. Reply `OP_EDIT_REPLY`.
pub const OP_ANNOT_REWRITE: u32 = 35;
/// a = page index; payload = 2 f32 in points: how words typed there are to look, from the text around it. Reply
/// `OP_TYPE_REPLY`.
pub const OP_TYPE_AT: u32 = 36;
/// fd = sealed memfd with the document's pages from now on, u32 indices as they are now, in order: one left out is gone,
/// one listed twice is there twice. Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_ARRANGE: u32 = 37;
/// a = quarters clockwise (1 to 3); fd = the pages, as for the next ones: u32 indices. Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_TURN: u32 = 38;
/// a = the index an empty page gets. Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_BLANK: u32 = 39;
/// fd = the pages that `OP_PAGES_OUT` writes next, in that order. Reply `OP_SAVED`.
pub const OP_PAGES_PICK: u32 = 40;
/// fd = a file open for writing: a document of the picked pages goes there, not locked. Reply `OP_SAVED`.
pub const OP_PAGES_OUT: u32 = 41;
/// a = the index its first page gets; fd = another document, not locked, whose pages go in, or a JPEG photo that gets a
/// page; d = 1: a scan, whose page has a size of its own; d = 3: and more
/// follow, so the pages are not drawn yet. b, c > 0: the fd holds the b x c pixels of a picture, RGBA with straight alpha. Reply `OP_EDIT_REPLY` with b = how
/// many pages.
pub const OP_PAGES_IN: u32 = 42;
/// fd = 4 f32, the part of the page to keep as fractions of its sides, then the pages; a = 1: all of the page again.
/// Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_CROP: u32 = 43;
/// The pictures inside the document of `OP_COPY_OPEN`. b = the first page, c = how many -> `OP_COPY_INSIDE_REPLY`.
pub const OP_COPY_INSIDE: u32 = 91;
/// a = pictures; fd (a > 0) = 2 u32 each: its page, and 1 for a JPEG or 0 for a PNG.
pub const OP_COPY_INSIDE_REPLY: u32 = 0xa9;
/// Writes a picture of the last `OP_COPY_INSIDE`. a = which, fd = the file -> `OP_SAVED`.
pub const OP_COPY_LIFT: u32 = 92;
/// What a page says, in the order it is read. a = page -> `OP_FLOW_REPLY`.
pub const OP_FLOW: u32 = 93;
/// a = the page, b = its texts; fd (b > 0) = for each: u32 what is between it and the one before it (0 a new paragraph,
/// 1 the next cell of a row, 2 its sentence goes on), u32 bytes, u32 words, then the UTF-8 text, then per word 2 u32 (its
/// first byte and the one after its last) and 4 f32, its place in points from the top left of the page as in the file.
pub const OP_FLOW_REPLY: u32 = 0xaa;
/// A page as text that flows to any width. a = page -> `OP_FLOWING_REPLY`.
pub const OP_FLOWING: u32 = 94;
/// a = the page, b = its blocks; fd (b > 0) = for each: u32 what it is (0 text, 1 an item of a list, 2 a note from the
/// foot, 3 a part to show as it is on the page, 5 to 8 a heading, the largest first), u32 how it is set (0 left, 1 in the
/// middle, 2 right, 3 both), 4 f32 its place in points from the top left of the page as in the file, u32 bytes, u32
/// words, u32 spans, then the UTF-8 text, the words as in `OP_FLOW_REPLY`, and per span 3 u32: its first byte, the one
/// after its last, and 1 for bold, 2 for italic, 3 for both.
pub const OP_FLOWING_REPLY: u32 = 0xab;
/// b = bytes: where the document is cut so that no file of `OP_PAGES_OUT` is larger -> `OP_PAGES_PARTS_REPLY`.
pub const OP_PAGES_PARTS: u32 = 90;
/// a = files; fd = 3 u32 each: its first page, how many, and the bytes it gets (more than asked for when that is one page).
pub const OP_PAGES_PARTS_REPLY: u32 = 0xa8;
/// fd = 2 f32, the sides of a sheet in points in any order, then the pages that go on it, wide ones across it; a = 1:
/// smaller ones grow. Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_SIZE: u32 = 79;
/// fd = page numbers as `OP_STAMPS_REPLY` has them, then the pages that get them, in place of any there; a = 1: none.
/// Reply `OP_EDIT_REPLY`.
pub const OP_PAGES_NUMBER: u32 = 44;
/// The same for a watermark.
pub const OP_PAGES_WATERMARK: u32 = 45;
/// What page a becomes when it is a scan: its sheet cut out, straight, upright and evenly lit. Nothing changes yet, and
/// another helper of the same document can do it. Reply `OP_SCAN_MADE`.
pub const OP_SCAN_MAKE: u32 = 67;
/// The pixels of the page last made, for reading its words. Reply `OP_SCAN_PIXELS_REPLY`.
pub const OP_SCAN_PIXELS: u32 = 68;
/// a = page; fd = what `OP_SCAN_MADE` came with, then u32 words and for each 8 f32, its corners in pixels clockwise from
/// the top left, u32 bytes and UTF-8. The page waits for `OP_SCAN_GO`. Reply `OP_SAVED`.
pub const OP_SCAN_KEEP: u32 = 69;
/// The pages that wait become what was made of them, in one step; a = 1: they do not, and wait no longer. Reply
/// `OP_EDIT_REPLY`.
pub const OP_SCAN_GO: u32 = 70;
/// How many of the first pages are scans that `OP_SCAN_MAKE` would take. Reply `OP_SAVED` with a = that.
pub const OP_SCAN_ANY: u32 = 71;
/// The page numbers and the watermark the document has. Reply `OP_STAMPS_REPLY`.
pub const OP_STAMPS: u32 = 46;
/// A helper of the kind "copy" takes these. fd = the document, not locked. Reply `OP_COPY_INFO`.
pub const OP_COPY_OPEN: u32 = 30;
/// Payload: u8 place on the slider (0 smaller to 100 sharper, `copy::KEEP`: pictures as they are), u8 flags
/// (`copy::CLEAN`), then the password for the copy in UTF-8. Reply `OP_COPY_MADE`.
pub const OP_COPY_MAKE: u32 = 31;
/// A part of the largest picture: a = 0 as it is, 1 as the copy has it, b and c = its size in pixels, d = the screen's
/// scale in hundredths. Reply `OP_PAGE`.
pub const OP_COPY_CROP: u32 = 32;
/// fd = a file open for writing: the copy goes there. Reply `OP_SAVED`.
pub const OP_COPY_SAVE: u32 = 33;
/// a = page index, b = width in pixels, c = 1 for JPEG, 0 for PNG; fd = a file open for writing. Reply `OP_SAVED`.
pub const OP_COPY_PICTURE: u32 = 34;
/// Makes a copy with these places gone for good, and reads it back. fd = u32 flags (`copy::CLEAN`), then per place u32
/// page, u32 1 for words or 0 for a part of the page, 4 f32 in points (origin top left). Reply `OP_COPY_HIDDEN`.
pub const OP_COPY_HIDE: u32 = 48;
/// What a page says that people hide: a = page; payload = words to look for, one to a line, or none for phone numbers, mail
/// addresses and the like (`andromeda_pdf::finds::Kind`). Reply `OP_HIDE_FOUND`.
pub const OP_HIDE_FIND: u32 = 47;
/// Who sealed the document and what changed since. fd = the certificates, PEM, of those who vouch for others, or none.
/// Reply `OP_SEALS_REPLY`.
pub const OP_SEALS: u32 = 60;
/// fd = sealed memfd with what the next seal shows: u32 the field it goes in or 0, u32 page or `u32::MAX` and 4 f32 in
/// points (its place without a field), u32 width and height of a picture or 0, u32 1 for the line alone, then u32 bytes and UTF-8 of the name, the
/// line under it and the reason; then the picture, cairo's ARGB32. Reply `OP_SAVED`.
pub const OP_SEAL_LOOK: u32 = 61;
/// fd = a file open for writing: the document with a place for that seal's signature goes there. Reply `OP_SEAL_OPEN`.
pub const OP_SEAL_OUT: u32 = 62;
/// a = a seal of the last `OP_SEALS`; fd = a file open for writing: the document as it was sealed. Reply `OP_SAVED`.
pub const OP_SEAL_BEFORE: u32 = 63;
/// The text and pictures a page came with (`page_edit.rs`). a = page index. Reply `OP_BLOCKS_REPLY`.
pub const OP_BLOCKS: u32 = 49;
/// a = page index, b = a block of text, c = how many changes the document held when it was told. Reply `OP_BLOCK_REPLY`.
pub const OP_BLOCK_OPEN: u32 = 50;
/// fd = the words of the open block from now on (`Pdf::write_block`). Reply `OP_EDIT_REPLY`; behind the page index in its
/// fd comes what `OP_BLOCK_REPLY` begins with.
pub const OP_BLOCK_WRITE: u32 = 51;
/// a = page index, b = a block or picture, c = how many changes the document held when it was told, or `u32::MAX` for
/// the open block. Reply `OP_EDIT_REPLY`,
/// as for the two after it.
pub const OP_BLOCK_REMOVE: u32 = 52;
/// a, b, c as for `OP_BLOCK_REMOVE`; payload = its new box, 4 f32 in points.
pub const OP_PICTURE_PLACE: u32 = 53;
/// a, b, c as for `OP_BLOCK_REMOVE`; fd = u32 width, u32 height, then the pixels, premultiplied BGRA.
pub const OP_PICTURE_SWAP: u32 = 54;
/// a = page index, c as for `OP_BLOCK_REMOVE`; fd = the box it goes into, 4 f32 in points, then as for `OP_PICTURE_SWAP`.
/// Reply `OP_EDIT_REPLY`.
pub const OP_PICTURE_ADD: u32 = 55;
/// A helper of the kind "compare" takes these. fd = a document, not locked: the older version, then the newer. Reply
/// `OP_SAVED`.
pub const OP_COMPARE_OPEN: u32 = 64;
/// Where the words of the two differ. Reply `OP_COMPARED`.
pub const OP_COMPARE: u32 = 65;
/// a = a pair of pages of `OP_COMPARED`: what else looks different on them. Reply `OP_COMPARE_LOOKED`.
pub const OP_COMPARE_LOOK: u32 = 66;
/// The document as an Office file. a = `OFFICE_WORD` or `OFFICE_EXCEL`, b = first page, c = pages; fd = the file to write.
/// Reply `OP_COPY_OFFICED`.
pub const OP_COPY_OFFICE: u32 = 80;
/// fd = 4 bytes where the helper keeps how far such a file is, as u32 from 0 to 1000. Reply `OP_SAVED`.
pub const OP_COPY_FAR: u32 = 81;
/// Whether pages have words. b = first page, c = pages. Reply `OP_COPY_WORDED`.
pub const OP_COPY_WORDS: u32 = 82;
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
/// A Word file: where somebody writes, what is selected, how it looks there. a = `PEN_*`. Reply `OP_PEN_REPLY`; `PEN_TEXT`:
/// `OP_SELECT_REPLY` with the words that are selected.
pub const OP_PEN: u32 = 96;
/// Changes a Word file. a = `PEN_WRITE`..., b = what of it, c = 1: a step of its own, though it goes on with the typing
/// before it; fd = the place as `OP_PEN_REPLY` gave it or nothing for where the last change ended, a line break, how typed
/// text looks (as `pen_looks` reads it), a line break, then the text. Reply `OP_EDIT_REPLY`.
pub const OP_PEN_CHANGE: u32 = 97;
/// Nothing moves.
pub const PEN_WHERE: u32 = 0;
/// b = 0 the caret, 1 up to here, 2 a word, 3 a paragraph; c = page; payload = 2 f32 in points.
pub const PEN_PRESS: u32 = 1;
/// b = the key, in the order of `andromeda_word::pen::Key`, c = 1: the selection goes along.
pub const PEN_KEY: u32 = 2;
pub const PEN_TEXT: u32 = 3;
/// The text in place of what is selected.
pub const PEN_WRITE: u32 = 0;
/// A new paragraph.
pub const PEN_ENTER: u32 = 1;
/// b = 0 back, 1 forward, 2 a word back, 3 a word forward.
pub const PEN_RUB: u32 = 2;
/// What is selected looks as the second line says.
pub const PEN_LOOK: u32 = 3;
/// a = bytes of the place, b = rectangles of the selection, c = 1: it can be written in, 2: it holds something the file
/// doesn't; fd = u32 the caret's page (`u32::MAX`: none), 3 f32 its x, top and height in points, u32 how the text there
/// looks (1 bold, 2 italic, 4 under, 8 struck, then 2 bits for above and below, 2 for how it is set, 1 when it has a
/// colour), f32 its size or 0, u32 that colour, u32 bytes of its font and of its style, then u32 page and 4 f32 for each
/// rectangle, then the place, the font and the style.
pub const OP_PEN_REPLY: u32 = 0xac;
/// An Excel file. fd = JSON, one of the engine's commands or several: `{"do": its name, "with": {…}}`; without one only
/// what is so now. Reply `OP_SHEET_REPLY`.
pub const OP_SHEET: u32 = 104;
/// A part of a sheet: a = sheet, b = x, c = y, d = width << 16 | height, in pixels of the scale, e = the scale in
/// thousandths. Reply `OP_PAGE`.
pub const OP_SHEET_TILE: u32 = 105;
/// a = sheet: where its rows and columns stand. Reply `OP_SHEET_LINES_REPLY`.
pub const OP_SHEET_LINES: u32 = 106;
/// Gets it ready for the first change, when there is nothing else to do. Reply `OP_SHEET_REPLY` without data.
pub const OP_SHEET_READY: u32 = 107;
/// A change, or several that are one step: fd = JSON as for `OP_SHEET`, and in the first `"at": {"sheet", "range", "active"}`,
/// what was chosen then, so that the changes alone make the workbook again. Reply `OP_EDIT_REPLY` with c = the changes it
/// holds, or `ERR_VALUE`: the next `OP_SHEET_REPLY` says why.
pub const OP_SHEET_CHANGE: u32 = 108;
/// a = bytes; fd = JSON: `state` (`andromeda_sheet::book::Book::state`), and `answer`, or `refused` with the reason.
pub const OP_SHEET_REPLY: u32 = 0xc4;
/// a = sheet; fd = `andromeda_sheet::book::Book::lines`.
pub const OP_SHEET_LINES_REPLY: u32 = 0xc5;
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
/// a = how many pages changed, b = the mark or field, c = how many changes the document holds, d = the page count when
/// pages came, went, moved or have another size, else 0; fd (a or d > 0) = the indices of the changed ones, then for
/// each page of the d where it was, `u32::MAX` for a new one. One with another size is among the changed.
pub const OP_EDIT_REPLY: u32 = 0x88;
pub const OP_SAVED: u32 = 0x89;
/// a = rate, b = channels (always 48000 and 2).
pub const OP_AUDIO_REPLY: u32 = 0x8a;
/// a = byte length; fd = the encoded image.
pub const OP_COVER_REPLY: u32 = 0x8b;
/// a = bucket count; fd = one u8 per bucket, the loudest absolute sample in it scaled to 0..=255.
pub const OP_PEAKS_REPLY: u32 = 0x8c;
/// a = page, b = link count; fd (when b > 0) = b records of 4 f32 (x0, y0, x1, y1) in points, origin top left,
/// u32 `LINK_*`, u32 target page index or URI byte length, u32 id (0: it cannot be changed), f32 how far down the target
/// page in points (-1: it does not say); then the URIs of the `LINK_URI` records in order.
pub const OP_LINKS_REPLY: u32 = 0x8d;
/// b = entry count; fd (when b > 0) = per entry in reading order u32 id, u32 depth (0 = top), u32 target page index
/// (`u32::MAX` for none), f32 how far down that page in points (-1: it does not say), u32 title byte length; then the
/// UTF-8 titles in order.
pub const OP_OUTLINE_REPLY: u32 = 0x8e;
/// a = the page to ask for next; past the last one, b and the fd are as in `OP_OUTLINE_REPLY`, for chapters that are not
/// in the document yet.
pub const OP_HEADINGS_REPLY: u32 = 0xa7;
/// a = page, b = marks; the fd (b > 0) holds b records, bottom mark first: 4 f32 in points (origin top left), then
/// u32 id, u32 kind (`andromeda_pdf::marks::Kind`), u32 0xRRGGBB, and 4 f32 from where to where a shape goes and f32 how
/// wide its pen is, zeros for the rest.
pub const OP_MARKS_REPLY: u32 = 0x90;
/// b = marks; the fd (b > 0) holds for each, page by page and from top to bottom: u32 id, u32 page, u32 kind, u32
/// 0xRRGGBB, u32 1 when it is done, 4 f32 its box, i64 seconds since 1970 (the least one: not known), then u32 bytes and
/// UTF-8 of who made it, of what it says and of the words it stands on; then u32 answers, for each u32 id, i64 time, and
/// who and what as before.
pub const OP_REMARKS_REPLY: u32 = 0xa6;
/// a = byte length of what the mark says, b = byte length of who made it, c = the bytes of how typed words
/// look; fd (when any > 0) = the first two, UTF-8, then f32 the baseline of the first line and a type as in `OP_TYPE_REPLY`.
pub const OP_ANNOT_TEXT_REPLY: u32 = 0x91;
/// a = page index, b = page count (at most `MAX_SIZES`; fewer than asked for only at the end); fd = b sizes of 2 f32
/// (width, height) in points, page rotation applied.
pub const OP_SIZES_REPLY: u32 = 0x92;
/// b = fields; fd (b > 0) = per field 4 f32 box in points, f32 letter size, then u32: id, group (the buttons of one
/// question share it), page, kind (`andromeda_pdf::form::Kind`), flags (its constants), 0xRRGGBB, align (0 left,
/// 1 center, 2 right), face (kind | bold << 8 | italic << 9), longest value or 0, and the byte lengths of its value,
/// label, options and the family that shows how its font looks; then those texts, field by field. Options and the picked ones of a list are one to a line.
pub const OP_FIELDS_REPLY: u32 = 0x93;
/// a, b = the document's bytes, low half first; c = pages, d = 1 when it has a picture that can get smaller, e = what it
/// says beside its pages: 1 who made it, 2 with what and when, 4 older versions, 8 where photos were taken, 16 files
/// inside, 32 scripts; fd (e & 1) = the name of who made it.
pub const OP_COPY_INFO: u32 = 0x94;
/// a, b = the copy's bytes, low half first.
pub const OP_COPY_MADE: u32 = 0x95;
/// a = boxes, b = likely other spellings of the words that are still on its pages, c = what is still in the file though it was to go (then no copy was
/// made), d = how many times the same words still show elsewhere on the pages, e = fonts that still have letters only the hidden words were written with.
pub const OP_COPY_HIDDEN: u32 = 0x98;
/// a = page, b = finds, c = 1 for a page that is a picture, whose words are not found; fd (b > 0) = per find u32 kind (from
/// 256 on: the first of the words asked for, the second, ...; + 0x10000: another spelling of them, + 0x20000: one that may
/// be another name), u32 count of its areas (one per line),
/// u32 byte length of what it says; then all areas, 4 f32 each; then what they say, UTF-8.
pub const OP_HIDE_FOUND: u32 = 0x99;
/// fd = f32 baseline of the line there (NaN: none), then a type: f32 size, u32 0xRRGGBB, u32 the file's font or 0,
/// u32 1 for bold and 2 for italic, u32 byte length of the family and the family.
pub const OP_TYPE_REPLY: u32 = 0x96;
/// a = bytes of the page numbers, b = bytes of the watermark, 0 for none; fd (when any > 0) = both. Numbers: f32 letter
/// size, i32 first number, u32 the digit zero, u32 the fewest digits, u32 1 when left and right change places on every
/// second page, u32 count of up to 6 lines; per line u32 place (0 to 2 at the top, 3 to 5 at the bottom, from the left),
/// u32 kind (0 the number, others as the asker wants), u32 way it is written (the asker's), u32 byte length of its text
/// and the text ("{n} / {all}"). Watermark: u32 0xRRGGBB, f32 strength, u32 1 for slanted,
/// u32 byte length of the words and the words.
pub const OP_STAMPS_REPLY: u32 = 0x97;
/// b = seals, the newest last; fd (b > 0) = per seal u32 state and trust (`andromeda_pdf::cms`), u32 flags (1 the
/// certificate was in force, 2 a time service vouches for the time, 4 altered since, 8 only a time service's), u32 page or
/// `u32::MAX`, 4 f32 its box there in points, i64 when it was made and i64 when the certificate ends in seconds, 32 bytes
/// SHA-256 of the certificate, u32 changes; u32 bytes and UTF-8 of the name, the company, who vouches and the reason; then
/// per change u32 kind (1 a page, 2 the pages, 3 taken off a page, 4 something else, 5 a field, 6 a mark, 7 another seal), u32 page or
/// `u32::MAX`, u32 bytes and UTF-8 of the field's name.
pub const OP_SEALS_REPLY: u32 = 0xa0;
/// a, b = where the hex digits of the signature go in the file, low half first; c = how many fit. It is one of every byte
/// of the file but those and the bracket on each side.
pub const OP_SEAL_OPEN: u32 = 0xa1;
/// a = page, b = blocks and pictures, c = how many changes the document holds; fd (b + d > 0) = b records of 4 f32 box in
/// points, u32 kind (0 line, 1 paragraph, 2 item of a list, 3 cell, 4 picture), u32 1 for lines at an angle, 2 for a
/// picture that fills the page, 4 for text that a picture hides some of, 8 for a picture that hides all under it; then d colours of the page, 0xRRGGBB, those most used first.
pub const OP_BLOCKS_REPLY: u32 = 0x9A;
/// a = page, b = the block; fd = 4 f32 box, 4 f32 the part of the page that changed, u32 1 when letters are not the file's own, u32 carets, for each u32 place in
/// the text (in letters of Unicode), 2 f32 its foot and 2 f32 its head; then u32 alignment (0 left, 1 center, 2 right,
/// 3 both), u32 pieces, for each a type as in `OP_TYPE_REPLY`, u32 1 when underlined, u32 byte length and the text; then
/// u32 fonts of the file, for each u32 id, u32 byte length and its name.
pub const OP_BLOCK_REPLY: u32 = 0x9B;
/// a = changes, b = lines that both have, c = pairs of pages; fd (when there is any) = per change u32 kind (0 other words, 1 the same
/// words moved), then for the older and the newer version u32 boxes, u32 byte length of the words, per box u32 page and
/// 4 f32 in points (without a width: the place where nothing stands) and the words in UTF-8. Then per line u32 page and
/// f32 its top in points on the older and on the newer side, both rising; then per pair u32 page of the older and of the
/// newer version, `u32::MAX` where it has none.
pub const OP_COMPARED: u32 = 0xa2;
/// a = the pair, b = places; fd (b > 0) = per place 4 f32 on the older and 4 f32 on the newer page, zeros where it is on
/// one side only.
pub const OP_COMPARE_LOOKED: u32 = 0xa3;
/// a = page, b = what was done (`scans.rs`: 1 cut out, 2 straightened, 4 turned, 8 lit, 16 no scan), c and d = its size in
/// pixels; fd, unless it is no scan = 6 f32 (width, height, left and top in points, two of 0), u32 pixels across and down,
/// u32 kind of its picture (0: the one it has stays), u32 bytes and the picture.
pub const OP_SCAN_MADE: u32 = 0xa4;
/// a, b = width and height, c = bytes in a row, d = bytes of a pixel (1 gray, 3 red, green and blue); fd = the pixels.
pub const OP_SCAN_PIXELS_REPLY: u32 = 0xa5;
/// a = places to look at, b = pages, c = sheets of an Excel file; b = 0 when no table was found and nothing written. fd (a > 0) = per place u32 why (`office.rs`), u32 page, u32 last of the pages in a row
/// that it stands for, and 4 f32 in points on the first (origin top left).
pub const OP_COPY_OFFICED: u32 = 0xc0;
/// a = pages looked at (not every one of a long document), b = those that are a picture without words.
pub const OP_COPY_WORDED: u32 = 0xc1;
pub const MAX_SIZES: u32 = 4096;
/// a = ERR_*.
pub const OP_ERROR: u32 = 0xff;

pub const KIND_TEXT: u32 = 1;
pub const KIND_PDF: u32 = 2;
/// A Word file: the info reply is as for a PDF.
pub const KIND_WORD: u32 = 4;
/// An Excel file: b = its sheets.
pub const KIND_SHEET: u32 = 5;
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
/// The form does not let this field change.
pub const ERR_READ_ONLY: u32 = 13;
/// The form wants another kind of value there.
pub const ERR_VALUE: u32 = 14;
/// The text needs more room than the page has there.
pub const ERR_ROOM: u32 = 15;
/// No font has these letters.
pub const ERR_LETTERS: u32 = 16;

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
