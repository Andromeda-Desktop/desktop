#pragma once

#include "core/poll_source.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <sys/types.h>

namespace preview {

  // Wire format of andromeda-preview-helper (andromeda-preview/helper/src/proto.rs).
  struct HelperMsg {
    std::uint32_t op = 0;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t c = 0;
    std::uint32_t d = 0;
    std::uint32_t e = 0;
  };

  namespace op {
    inline constexpr std::uint32_t Info = 1;
    // a = page, its two top bits the quarter turns clockwise (kTurnShift), b = width px, c = max height px.
    inline constexpr std::uint32_t Render = 2;
    // a = page and turn as for Render, b = whole page width px, c = x, d = y, e = w << 16 | h. Reply Page with the tile.
    inline constexpr std::uint32_t RenderTile = 15;
    inline constexpr std::uint32_t Text = 3;
    inline constexpr std::uint32_t Card = 18;
    inline constexpr std::uint32_t CardReply = 0x8f;
    inline constexpr std::uint32_t Frame = 4;
    // a = frame id. No reply.
    inline constexpr std::uint32_t Release = 5;
    // a = page; payload = UTF-8 query (<= 256 bytes).
    inline constexpr std::uint32_t Find = 6;
    // a = page, b = kSelect*; payload = 4 f32 area in points, origin top left.
    inline constexpr std::uint32_t Select = 7;
    // a = page, b = kAnnot*, c = 0xRRGGBB; fd = body memfd (Pdf::annotate in helper/src/edit.rs) -> EditReply, as for
    // every change to the document.
    inline constexpr std::uint32_t AnnotAdd = 8;
    // b = the mark's id -> EditReply.
    inline constexpr std::uint32_t AnnotRemove = 9;
    // fd = a file open for writing; a = 1: without the lock the document came with.
    inline constexpr std::uint32_t Save = 10;
    // fd = the write end of a pipe; the helper writes F32LE 48 kHz stereo PCM until the pipe closes.
    inline constexpr std::uint32_t Audio = 11;
    // -> TextReply, data = "title\nartist\nalbum" (a = bytes).
    inline constexpr std::uint32_t Tags = 12;
    // -> CoverReply, data = the embedded image as stored (a = bytes).
    inline constexpr std::uint32_t Cover = 13;
    // a = bucket count (<= 1024): a full decode with no clock -> PeaksReply, data = one u8 per bucket.
    inline constexpr std::uint32_t Peaks = 14;
    // a = page -> LinksReply.
    inline constexpr std::uint32_t Links = 16;
    // a = page, b = a link's id or 0 for a new one, c = kLink*, d = target page; fd = links::bytes()
    // (apps/viewer/src/links.h) -> EditReply, b the id.
    inline constexpr std::uint32_t LinkSet = 77;
    // b = a link's id -> EditReply.
    inline constexpr std::uint32_t LinkRemove = 78;
    // -> OutlineReply.
    inline constexpr std::uint32_t Outline = 17;
    // fd = chapters::bytes() (apps/viewer/src/chapters.h): the document has these from then on -> EditReply.
    inline constexpr std::uint32_t OutlineSet = 59;
    // a = page, 0 first and then what each reply says: looks for headings there for a moment -> HeadingsReply.
    inline constexpr std::uint32_t Headings = 76;
    // a = kPaper*: pages and tiles asked for after it show on that paper. No reply.
    inline constexpr std::uint32_t Paper = 19;
    // a = page -> MarksReply: the marks a person made there, the ones already in the file included.
    inline constexpr std::uint32_t Marks = 20;
    // b = the mark's id; payload = its new box, 4 f32 in points -> EditReply.
    inline constexpr std::uint32_t AnnotPlace = 21;
    // b = the mark's id, c = 0xRRGGBB -> EditReply.
    inline constexpr std::uint32_t AnnotColor = 22;
    // b = a line, an arrow, a box or a circle, payload = 4 f32, from where to where it goes, and a fifth
    // for another pen -> EditReply.
    inline constexpr std::uint32_t AnnotShape = 75;
    // -> RemarksReply. a = 1: only when a look at the pages finds a mark, for a document nobody has marked yet.
    inline constexpr std::uint32_t Remarks = 72;
    // b = a mark or an answer; fd = u32 bytes of a name, the name, the words -> EditReply, its b the new answer. The
    // first words on a mark that is nobody else's become its own, and b is that mark.
    inline constexpr std::uint32_t RemarkAnswer = 73;
    // b = a mark, c = 1 when it is done, payload = the name of who says so -> EditReply.
    inline constexpr std::uint32_t RemarkDone = 74;
    // b = annotation id -> AnnotTextReply.
    inline constexpr std::uint32_t AnnotText = 23;
    // a = page -> SizesReply: the sizes of that page and the ones after it.
    inline constexpr std::uint32_t Sizes = 24;
    // -> FieldsReply: what can be filled in, on every page.
    inline constexpr std::uint32_t Fields = 25;
    // b = the field's id; fd = memfd with its new value in UTF-8, none for empty -> EditReply, or kReadOnly or kValue.
    inline constexpr std::uint32_t FieldSet = 26;
    // Empties the form -> EditReply.
    inline constexpr std::uint32_t FormClear = 27;
    // a = page -> FieldsReply: what waits there to be filled in without a field; c = 1 when it looks like a form
    // + 2 when the document has no form of its own.
    inline constexpr std::uint32_t Places = 56;
    // fd = makingBytes() (apps/viewer/src/form_fields.h); c = 1: to fill in a page that has no form -> EditReply, b the id
    // of the first field.
    inline constexpr std::uint32_t FieldsMake = 57;
    // fd = u32 ids -> EditReply.
    inline constexpr std::uint32_t FieldsDrop = 58;
    // The last change back, or again -> EditReply.
    inline constexpr std::uint32_t Undo = 28;
    inline constexpr std::uint32_t Redo = 29;
    // A Copy helper takes these. fd = the document, not locked -> CopyInfo.
    inline constexpr std::uint32_t CopyOpen = 30;
    // payload = u8 place on the slider (0 smaller to 100 sharper, kCopyKeep: pictures as they are), u8 flags
    // (kCopyClean), then the password in UTF-8 -> CopyMade.
    inline constexpr std::uint32_t CopyMake = 31;
    // A part of the largest picture: a = 0 now, 1 in the copy, b and c = its size in px, d = the scale in hundredths
    // -> Page.
    inline constexpr std::uint32_t CopyCrop = 32;
    // fd = a file open for writing -> Saved.
    inline constexpr std::uint32_t CopySave = 33;
    // a = page, b = width in px, c = 1 for JPEG, 0 for PNG; fd = a file open for writing -> Saved.
    inline constexpr std::uint32_t CopyPicture = 34;
    // The pictures inside the document of CopyOpen. b = the first page, c = how many -> CopyInsideReply.
    inline constexpr std::uint32_t CopyInside = 91;
    // a = which picture of the last CopyInside, fd = the file it is written to -> Saved.
    inline constexpr std::uint32_t CopyLift = 92;
    // b = the id of a note or typed words; fd = memfd with what it says from now on -> EditReply.
    // c = 1: after how the words look from now on, as TypeReply has it.
    inline constexpr std::uint32_t AnnotRewrite = 35;
    // a = page; payload = 2 f32 in points -> TypeReply: how words typed there are to look, from the text around it.
    inline constexpr std::uint32_t TypeAt = 36;
    // Whole pages (andromeda-preview/helper/src/pages.rs). fd = memfd of u32 page indices: the document's pages from now
    // on, in order; one left out is gone, one listed twice is there twice -> EditReply.
    inline constexpr std::uint32_t PagesArrange = 37;
    // a = quarters clockwise; fd = the pages -> EditReply.
    inline constexpr std::uint32_t PagesTurn = 38;
    // a = the index an empty page gets -> EditReply.
    inline constexpr std::uint32_t PagesBlank = 39;
    // fd = the pages PagesOut writes next -> Saved.
    inline constexpr std::uint32_t PagesPick = 40;
    // fd = a file open for writing: a document of the picked pages, not locked -> Saved.
    inline constexpr std::uint32_t PagesOut = 41;
    // a = the index its first page gets; fd = another document, not locked, or a JPEG photo; b, c > 0: the b x c pixels of
    // a picture, RGBA with straight alpha; d = 1: a scan, whose page is as large as itself, 3: and more follow, which spares
    // the pages being drawn -> EditReply, b = how many pages came.
    inline constexpr std::uint32_t PagesIn = 42;
    // fd = 4 f32, the part to keep as fractions of a page's sides, then the pages; a = 1: all of them again -> EditReply.
    inline constexpr std::uint32_t PagesCrop = 43;
    // fd = 2 f32, the sides of a sheet in points, then the pages; a = 1: smaller ones grow -> EditReply.
    inline constexpr std::uint32_t PagesSize = 79;
    // a = page: what it says, in the order it is read -> FlowReply.
    inline constexpr std::uint32_t Flow = 93;
    // a = page: its text as blocks that flow to any width -> FlowingReply.
    inline constexpr std::uint32_t Flowing = 94;
    // b = bytes: where to cut the document so that no file of PagesOut is larger -> PagesPartsReply.
    inline constexpr std::uint32_t PagesParts = 90;
    // fd = page numbers or a watermark as StampsReply has them, then the pages; a = 1: none -> EditReply.
    inline constexpr std::uint32_t PagesNumber = 44;
    inline constexpr std::uint32_t PagesWatermark = 45;
    // Scans (andromeda-preview/helper/src/scans.rs). a = page: what it becomes, sheet cut out, straight, upright, evenly
    // lit; nothing changes yet, and another helper of the same document can do it -> ScanMade.
    inline constexpr std::uint32_t ScanMake = 67;
    // The pixels of the page last made, once -> ScanPixelsReply.
    inline constexpr std::uint32_t ScanPixels = 68;
    // a = page; fd = the data of ScanMade, then u32 words, for each 8 f32 (its corners in pixels, clockwise from the top
    // left), u32 bytes and UTF-8 -> Saved. The page waits for ScanGo.
    inline constexpr std::uint32_t ScanKeep = 69;
    // All that wait go in as one change; a = 1: none of them -> EditReply.
    inline constexpr std::uint32_t ScanGo = 70;
    // -> Saved, a = how many of the first pages are scans.
    inline constexpr std::uint32_t ScanAny = 71;
    // -> StampsReply: the page numbers and the watermark the document has.
    inline constexpr std::uint32_t Stamps = 46;
    // fd = u32 flags (kCopyClean), then per place u32 page, u32 1 for words or 0 for a part of the page, 4 f32 in points
    // -> CopyHidden.
    inline constexpr std::uint32_t CopyHide = 48;
    // What a page says that people hide: a = page, payload = words to look for, one to a line, or none for the kinds it
    // knows (the Viewer's hide_list.h) -> HideFound.
    inline constexpr std::uint32_t HideFind = 47;
    // Who sealed the document and what changed since: fd = the PEM certificates of those who vouch for others -> SealsReply.
    inline constexpr std::uint32_t Seals = 60;
    // fd = memfd with what the next seal shows (the Viewer's seals.h) -> Saved.
    inline constexpr std::uint32_t SealLook = 61;
    // fd = a file open for reading and writing: the document with a place for that seal's signature -> SealOpen.
    inline constexpr std::uint32_t SealOut = 62;
    // a = a seal of the last Seals; fd = a file open for writing: the document as it was sealed -> Saved.
    inline constexpr std::uint32_t SealBefore = 63;
    // The text and pictures a page came with (andromeda-preview/helper/src/page_edit.rs). a = page -> BlocksReply.
    inline constexpr std::uint32_t Blocks = 49;
    // a = page, b = a block of text, c = the changes the document held in the BlocksReply -> BlockReply.
    inline constexpr std::uint32_t BlockOpen = 50;
    // fd = PageWords::body() (apps/viewer/src/page_words.h): what the open block says from now on -> EditReply, with what
    // readPlaces() there reads behind the page; or kRoom or kLetters, and the page is as before.
    inline constexpr std::uint32_t BlockWrite = 51;
    // a, b, c as for BlockOpen, b may be a picture; c = UINT32_MAX for the open block -> EditReply.
    inline constexpr std::uint32_t BlockRemove = 52;
    // a, b, c as for BlockOpen, b a picture; payload = its new box, 4 f32 in points -> EditReply.
    inline constexpr std::uint32_t PicturePlace = 53;
    // a, b, c as for PicturePlace; fd = u32 width and height, then the pixels, premultiplied BGRA -> EditReply.
    inline constexpr std::uint32_t PictureSwap = 54;
    // a, c as for BlockOpen; fd = the box it goes into, 4 f32 in points, then as for PictureSwap -> EditReply.
    inline constexpr std::uint32_t PictureAdd = 55;
    // The document as an Office file: a = kOffice*, b = first page, c = pages; fd = a file open for writing -> CopyOfficed.
    inline constexpr std::uint32_t CopyOffice = 80;
    // fd = 4 bytes where the helper keeps how far such a file is, u32 from 0 to 1000 -> Saved.
    inline constexpr std::uint32_t CopyFar = 81;
    // Whether pages have words: b = first page, c = pages -> CopyWorded.
    inline constexpr std::uint32_t CopyWords = 82;
    // A Compare helper takes these. fd = a document, not locked, the older version first -> Saved.
    inline constexpr std::uint32_t CompareOpen = 64;
    // Where the words of the two differ -> Compared (the Viewer's compare_list.h).
    inline constexpr std::uint32_t Compare = 65;
    // a = a pair of pages of Compared: what else looks different on them -> CompareLooked.
    inline constexpr std::uint32_t CompareLook = 66;
    // A Word file: a = kPen*, b and c as for that kind -> PenReply, or SelectReply with the words for kPenText.
    inline constexpr std::uint32_t Pen = 96;
    // Changes a Word file: a = kPen*, b = what of it, c = 1: no one step with the typing before; fd = the place of the
    // last PenReply or nothing for where the last change ended, a line break, looks with a tab after each, a line break,
    // the text -> EditReply.
    inline constexpr std::uint32_t PenChange = 97;
    // An Excel file: fd = JSON, one of the engine's commands or several ({"do": its name, "with": {...}}); none asks only
    // what is so now -> SheetReply.
    inline constexpr std::uint32_t Sheet = 104;
    // A part of a sheet: a = sheet, b = x, c = y, d = width << 16 | height in pixels of the scale, e = the scale in
    // thousandths -> Page.
    inline constexpr std::uint32_t SheetTile = 105;
    // a = sheet: where its rows and columns stand -> SheetLinesReply.
    inline constexpr std::uint32_t SheetLines = 106;
    // Works out what the first change needs, when there is nothing else to do -> SheetReply without data.
    inline constexpr std::uint32_t SheetReady = 107;
    // A change, or several that are one step: fd = JSON as for Sheet, and in the first "at", what was chosen then
    // -> EditReply with c = the changes the workbook holds, or Error: the next SheetReply says why.
    inline constexpr std::uint32_t SheetChange = 108;
    inline constexpr std::uint32_t InfoReply = 0x81;
    inline constexpr std::uint32_t Page = 0x82;
    inline constexpr std::uint32_t TextReply = 0x83;
    // a = width, b = height, c = DRM fourcc, d = planes, e = frame id; payload: u64 modifier, u64 pts ns, then per
    // plane u32 fd index, offset, stride; fds = the plane buffers.
    inline constexpr std::uint32_t FrameReply = 0x84;
    inline constexpr std::uint32_t End = 0x85;
    // a = page, b = hits; data (b > 0) = b rects of 4 f32 in points.
    inline constexpr std::uint32_t FindReply = 0x86;
    // a = text bytes, b = rects; data (a or b > 0) = b rects of 4 f32, then the text.
    inline constexpr std::uint32_t SelectReply = 0x87;
    // a = pages changed, b = the mark or field, c = changes the document holds, d = the page count when pages came, went,
    // moved or have another size, else 0; data (a or d > 0) = the indices of the changed ones, then for each page where it
    // was, UINT32_MAX for a new one. One with another size is among the changed.
    inline constexpr std::uint32_t EditReply = 0x88;
    inline constexpr std::uint32_t Saved = 0x89;
    // a = sample rate, b = channels.
    inline constexpr std::uint32_t AudioReply = 0x8a;
    inline constexpr std::uint32_t CoverReply = 0x8b;
    inline constexpr std::uint32_t PeaksReply = 0x8c;
    // a = page, b = links; data (b > 0) = what links::read() in apps/viewer/src/links.h reads.
    inline constexpr std::uint32_t LinksReply = 0x8d;
    // a = pictures; data (a > 0) = 2 u32 each: its page, and 1 for a JPEG or 0 for a PNG.
    inline constexpr std::uint32_t CopyInsideReply = 0xa9;
    // a = bytes of the place, b = boxes, c = 1: it can be written in; data = what WordEdit::take() in
    // apps/viewer/src/word_edit.cpp reads.
    inline constexpr std::uint32_t PenReply = 0xac;
    // a = page, b = texts; data (b > 0) = what readFlow() in apps/viewer/src/spoken_text.h reads.
    inline constexpr std::uint32_t FlowReply = 0xaa;
    // a = page, b = blocks; data (b > 0) = what flowing::read() in apps/viewer/src/flowing_text.h reads.
    inline constexpr std::uint32_t FlowingReply = 0xab;
    // a = files; data = 3 u32 each: its first page, how many, and its bytes.
    inline constexpr std::uint32_t PagesPartsReply = 0xa8;
    // b = entries; data (b > 0) = what chapters::read() in apps/viewer/src/chapters.h reads.
    inline constexpr std::uint32_t OutlineReply = 0x8e;
    // a = the page to ask for next; when that is past the last one, the rest is as in OutlineReply.
    inline constexpr std::uint32_t HeadingsReply = 0xa7;
    // a = page, b = marks; data (b > 0) = b records of 4 f32 in points, u32 annotation id, u32 kAnnot*, u32 0xRRGGBB and 4
    // f32 from where to where a shape goes, f32 how wide its pen is, zeros for the rest; the bottom mark first.
    inline constexpr std::uint32_t MarksReply = 0x90;
    // b = marks; data (b > 0) = what readRemarks in apps/viewer/src/remarks.h reads.
    inline constexpr std::uint32_t RemarksReply = 0xa6;
    // a = bytes of what the mark says, b = bytes of who made it, c = bytes of how typed words look; data (any > 0)
    // = the first two, then that as in TypeReply.
    inline constexpr std::uint32_t AnnotTextReply = 0x91;
    // a = page, b = pages (at most 4096, the next ask goes on from there); data = b records of 2 f32 in points.
    inline constexpr std::uint32_t SizesReply = 0x92;
    // b = fields; data (b > 0) = the records readFields in apps/viewer/src/form_fields.h reads.
    inline constexpr std::uint32_t FieldsReply = 0x93;
    // data = what annot::readLook in apps/viewer/src/annotations.h reads.
    inline constexpr std::uint32_t TypeReply = 0x96;
    // a = bytes of the page numbers, b = of the watermark, 0 for none; data (any > 0) = both. Numbers: f32 letter
    // size, i32 first number, u32 the digit zero, u32 fewest digits, u32 1 when left and right change places on every second
    // page, u32 count of up to 6 lines; per line u32 place (0..2 at the top, 3..5 at the bottom), u32 kind (0 the number),
    // u32 way it is written, both given back as they came, u32 bytes of the text, the text ("{n} / {all}"). Watermark: u32 0xRRGGBB, f32 strength, u32 1 for slanted, u32 bytes of the words, the words.
    inline constexpr std::uint32_t StampsReply = 0x97;
    // a = page, b = blocks and pictures, c = the changes the document holds; data (b + d > 0) = b records of 4 f32 in
    // points, u32 kBlock*, u32 1 for text that runs another way than the page, 2 for a picture that fills the page,
    // 4 for text that a picture hides some of, 8 for a picture that hides all under it; then d colours of the page,
    // 0xRRGGBB, those most used first.
    inline constexpr std::uint32_t BlocksReply = 0x9A;
    // a = page, b = the block; data = what readPlaces() reads, u32 alignment, u32 pieces, then for each how it looks as
    // in TypeReply, u32 1 when underlined, u32 bytes, the text; then u32 fonts, for each its id, u32 bytes, its name.
    inline constexpr std::uint32_t BlockReply = 0x9B;
    // a, b = the document's bytes, low half first; c = pages, d = 1 with a picture that can get smaller, e = kHidden*;
    // data (e & kHiddenAuthor) = who made it.
    inline constexpr std::uint32_t CopyInfo = 0x94;
    // a, b = the copy's bytes, low half first.
    inline constexpr std::uint32_t CopyMade = 0x95;
    // a = boxes, b = likely other spellings of the words that are still on its pages, c = what is still in the file
    // (then no copy was made), d = how often the same words still show elsewhere, e = fonts that still have letters only
    // the hidden words were written with.
    inline constexpr std::uint32_t CopyHidden = 0x98;
    // a = places to look at, b = pages (0: no table was found, and nothing written), c = sheets; data (a > 0) = what readOfficePlaces in apps/viewer/src/office_places.h reads.
    inline constexpr std::uint32_t CopyOfficed = 0xc0;
    // a = pages looked at, b = those that are a picture without words.
    inline constexpr std::uint32_t CopyWorded = 0xc1;
    // a = bytes; fd = JSON: "state", and "answer", or "refused" with the reason.
    inline constexpr std::uint32_t SheetReply = 0xc4;
    // a = sheet; fd = its lines (apps/viewer/src/sheet_lines.h).
    inline constexpr std::uint32_t SheetLinesReply = 0xc5;
    // a = changes, b = lines both have, c = pairs of pages; fd = what CompareList::read() takes.
    inline constexpr std::uint32_t Compared = 0xa2;
    // a = the pair, b = places; fd = per place its box on the older and on the newer page.
    inline constexpr std::uint32_t CompareLooked = 0xa3;
    // a = page, b = kScan*, c, d = its size in pixels; data unless kScanNone.
    inline constexpr std::uint32_t ScanMade = 0xa4;
    // a, b = width and height, c = bytes in a row, d = bytes of a pixel: 1 gray, 3 red, green, blue; data = the pixels.
    inline constexpr std::uint32_t ScanPixelsReply = 0xa5;
    // a = page, b = finds, c = 1 for a page that is a picture, whose words are not found; data = per find u32 kind, u32 areas, u32 bytes of its text; then the areas, 4 f32 each; then
    // the texts, UTF-8.
    inline constexpr std::uint32_t HideFound = 0x99;
    // b = seals; data (b > 0) = what readSeals in apps/viewer/src/seals.h reads.
    inline constexpr std::uint32_t SealsReply = 0xa0;
    // a, b = where the hex digits of the signature go in the file, low half first; c = how many fit. It is one of every
    // byte of the file but those and the bracket on each side.
    inline constexpr std::uint32_t SealOpen = 0xa1;
    inline constexpr std::uint32_t Error = 0xff;
  } // namespace op

  // What ScanMade did.
  inline constexpr std::uint32_t kScanCut = 1;
  inline constexpr std::uint32_t kScanStraight = 2;
  inline constexpr std::uint32_t kScanTurned = 4;
  inline constexpr std::uint32_t kScanLit = 8;
  inline constexpr std::uint32_t kScanNone = 16;  // no scan
  inline constexpr std::uint32_t kScanWords = 32; // its data ends with the words the page had, as ScanKeep takes them
  // op::Pen: nothing moves; a press (b = 0 the caret, 1 up to here, 2 a word, 3 a paragraph, c = page, payload = 2 f32 in
  // points); a key (c = 1: the selection goes along); the words that are selected.
  inline constexpr std::uint32_t kPenWhere = 0;
  inline constexpr std::uint32_t kPenPress = 1;
  inline constexpr std::uint32_t kPenKey = 2;
  inline constexpr std::uint32_t kPenText = 3;
  // op::PenChange: text in place of what is selected; a new paragraph; takes something out (b = 0 back, 1 forward, 2 a word
  // back, 3 a word forward); another look.
  inline constexpr std::uint32_t kPenWrite = 0;
  inline constexpr std::uint32_t kPenEnter = 1;
  inline constexpr std::uint32_t kPenRub = 2;
  inline constexpr std::uint32_t kPenLook = 3;
  inline constexpr std::uint32_t kPasswordRequired = 7;
  inline constexpr std::uint32_t kNotPdf = 8;
  inline constexpr std::uint32_t kDamaged = 9;
  inline constexpr std::uint32_t kEncryption = 10;
  inline constexpr std::uint32_t kPermission = 11;
  inline constexpr std::uint32_t kMissing = 12;
  inline constexpr std::uint32_t kReadOnly = 13;
  inline constexpr std::uint32_t kValue = 14;
  inline constexpr std::uint32_t kRoom = 15;    // the page has no room for the words
  inline constexpr std::uint32_t kLetters = 16; // no font has the letters
  inline constexpr std::uint32_t kBlockPicture = 4; // the kinds before it are text: a line, a paragraph, a list item, a cell
  inline constexpr std::size_t kMaxPayload = 256;
  inline constexpr std::uint32_t kSelectGlyph = 0;
  inline constexpr std::uint32_t kSelectWord = 1;
  inline constexpr std::uint32_t kSelectLine = 2;
  inline constexpr std::uint32_t kTurnShift = 30;
  inline constexpr std::uint32_t kPaperWhite = 0;
  inline constexpr std::uint32_t kPaperCream = 1;
  inline constexpr std::uint32_t kPaperDark = 2;
  inline constexpr std::uint32_t kLinkPage = 0;
  inline constexpr std::uint32_t kLinkUri = 1;
  inline constexpr std::uint32_t kAnnotHighlight = 1;
  inline constexpr std::uint32_t kAnnotNote = 2;
  inline constexpr std::uint32_t kAnnotInk = 3;
  inline constexpr std::uint32_t kAnnotStamp = 4;
  inline constexpr std::uint32_t kAnnotOther = 5; // made in another app: a shape of many corners, a sign for missing words
  inline constexpr std::uint32_t kAnnotText = 6;  // words typed on the page
  inline constexpr std::uint32_t kAnnotUnderline = 7;
  inline constexpr std::uint32_t kAnnotStrike = 8;
  inline constexpr std::uint32_t kAnnotArrow = 9;
  inline constexpr std::uint32_t kAnnotLine = 10;
  inline constexpr std::uint32_t kAnnotSquare = 11;
  inline constexpr std::uint32_t kAnnotCircle = 12;
  inline constexpr std::uint8_t kCopyKeep = 255;
  inline constexpr std::uint8_t kCopyClean = 1;
  inline constexpr std::uint32_t kOfficeWord = 1;
  inline constexpr std::uint32_t kOfficeExcel = 2;
  // What a document says beside its pages.
  inline constexpr std::uint32_t kHiddenAuthor = 1;
  inline constexpr std::uint32_t kHiddenDetails = 2; // with what it was made and when
  inline constexpr std::uint32_t kHiddenVersions = 4;
  inline constexpr std::uint32_t kHiddenPlaces = 8; // where photos were taken
  inline constexpr std::uint32_t kHiddenFiles = 16;
  inline constexpr std::uint32_t kHiddenScripts = 32;

  enum class HelperKind : std::uint8_t { Text, Pdf, Word, Sheet, Media, MediaSoftware, Font, Copy, Compare };

  // Closes the fd when the last copy goes away.
  class SharedFd {
  public:
    explicit SharedFd(int fd);
    ~SharedFd();
    SharedFd(const SharedFd&) = delete;
    SharedFd& operator=(const SharedFd&) = delete;
    [[nodiscard]] int get() const noexcept { return m_fd; }

  private:
    int m_fd;
  };

  // A read-only mapping of a memfd the helper sent.
  class MappedFd {
  public:
    static std::shared_ptr<MappedFd> map(int fd);
    ~MappedFd();
    MappedFd(const MappedFd&) = delete;
    MappedFd& operator=(const MappedFd&) = delete;

    [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept { return {m_data, m_size}; }

  private:
    MappedFd(const std::uint8_t* data, std::size_t size) : m_data(data), m_size(size) {}
    const std::uint8_t* m_data;
    std::size_t m_size;
  };

  struct HelperReply {
    HelperMsg msg;
    // The one fd of a page or text reply, mapped.
    std::shared_ptr<MappedFd> data;
    // Frame replies: the payload after the header and the plane buffers, not mapped.
    std::vector<std::uint8_t> payload;
    std::vector<std::shared_ptr<SharedFd>> fds;
    [[nodiscard]] bool ok() const noexcept { return msg.op != 0 && msg.op != op::Error; }
  };

  // One sandboxed decoder process for one file. Requests are answered in order; a reply with op 0 means the
  // helper died or broke the protocol.
  class HelperClient final : public PollSource {
  public:
    using ReplyCallback = std::function<void(const HelperReply&)>;

    ~HelperClient() override;
    HelperClient(const HelperClient&) = delete;
    HelperClient& operator=(const HelperClient&) = delete;

    // A request that takes longer kills the helper (a decoder loop on a hostile file).
    static constexpr std::chrono::seconds kRequestTimeout{10};
    // A large document on a slow drive takes minutes to write.
    static constexpr std::chrono::minutes kSaveTimeout{10};
    // A workbook of a million rows is read whole before it shows.
    static constexpr std::chrono::minutes kSheetTimeout{2};

    // Starts the helper on `path` (Copy and Compare: "-"); nullptr when it cannot start.
    static std::unique_ptr<HelperClient> start(HelperKind kind, const std::string& path,
                                               std::chrono::seconds timeout = kRequestTimeout);

    void request(const HelperMsg& msg, ReplyCallback callback);
    // With a payload after the header (at most 256 bytes; longer ends the helper).
    void request(const HelperMsg& msg, const std::vector<std::uint8_t>& payload, ReplyCallback callback);
    // With one fd for the helper (a body memfd, or a file to write); the caller keeps its own copy.
    void request(const HelperMsg& msg, int fd, ReplyCallback callback);
    // A message the helper answers with nothing (Release).
    void notify(const HelperMsg& msg);
    [[nodiscard]] bool alive() const noexcept { return m_fd >= 0; }

    // A request that changed the document, or has to come before one that does: sent again in this order to another
    // helper of the same file, they bring the document to where it was, its history and its ids included.
    struct Sent {
      HelperMsg msg;
      std::vector<std::uint8_t> payload;
      std::shared_ptr<SharedFd> fd;
    };
    [[nodiscard]] static bool isChange(const HelperMsg& msg);
    // Keeps them from here on.
    void keepChanges() { m_keeps = true; }
    // The ones the helper has answered.
    [[nodiscard]] const std::vector<Sent>& changes() const noexcept { return m_changes; }
    // The kept ones, then those a helper that ended had not answered.
    [[nodiscard]] std::vector<Sent> takeChanges();
    void request(const Sent& sent, ReplyCallback callback);

    // What a request is about: its op, and the page for one that has a page.
    using About = std::pair<std::uint32_t, std::uint32_t>;
    static About about(const HelperMsg& msg);
    // These get an error at once: they ended the helpers before this one.
    void refuse(std::set<About> refused) { m_refused = std::move(refused); }

    // `lost` runs once when the helper dies, breaks the protocol or is ended for taking too long, before the requests
    // still out get their op 0. `during`: the request it was at, op 0 when it had none. It must not destroy the client.
    void setLost(std::function<void(const HelperMsg& during)> lost) { m_lost = std::move(lost); }

    // Blocks until every queued request is answered. For tests and the first frame of a cold start.
    void drain();

    [[nodiscard]] int pollTimeoutMs() const override;
    void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

  protected:
    void doAddPollFds(std::vector<pollfd>& fds) override;

  private:
    HelperClient(int fd, pid_t pid, std::chrono::seconds timeout) : m_fd(fd), m_pid(pid), m_timeout(timeout) {}
    struct Pending {
      Sent sent; // only its message, unless it is kept
      bool kept = false;
      ReplyCallback callback;
    };
    void queue(Pending pending, bool sent);
    // The helper is at the oldest request now.
    void startDeadline();
    void readOne();
    void fail(bool answering = true);

    int m_fd;
    pid_t m_pid;
    std::chrono::seconds m_timeout;
    std::deque<Pending> m_pending;
    std::chrono::steady_clock::time_point m_deadline{};
    bool m_keeps = false;
    std::vector<Sent> m_changes;
    std::function<void(const HelperMsg&)> m_lost;
    std::set<About> m_refused;
  };

  // The helper binary: $ANDROMEDA_PREVIEW_HELPER, else the installed libexec path.
  [[nodiscard]] std::string helperPath();

} // namespace preview
