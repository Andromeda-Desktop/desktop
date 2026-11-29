//! A session's screen state for viewers: libghostty-vt 1.0.1 (the pin of tools/build-libghostty.sh), linked
//! statically. It answers no queries: the window does that on the pty.
#![allow(unsafe_code)]

use std::ffi::c_void;
use std::ptr::{NonNull, null, null_mut};

use crate::frame::{Color, Cursor, Line, Run, RunKind, Screen, Style};
use crate::proto::WinSize;

#[repr(C)]
struct TerminalImpl {
    _p: [u8; 0],
}
#[repr(C)]
struct DecoderImpl {
    _p: [u8; 0],
}
#[repr(C)]
struct RenderImpl {
    _p: [u8; 0],
}
#[repr(C)]
struct RowsImpl {
    _p: [u8; 0],
}
#[repr(C)]
struct CellsImpl {
    _p: [u8; 0],
}
type Terminal = *mut TerminalImpl;
type Decoder = *mut DecoderImpl;
type RenderState = *mut RenderImpl;
type Rows = *mut RowsImpl;
type Cells = *mut CellsImpl;

#[repr(C)]
#[derive(Clone, Copy)]
struct StyleColor {
    tag: u8,
    /// Palette index in [0], or r, g, b.
    value: [u8; 3],
}

#[repr(C)]
#[derive(Clone, Copy)]
struct GStyle {
    fg: StyleColor,
    bg: StyleColor,
    underline: StyleColor,
    flags: u16,
    reserved: u16,
}

#[repr(C)]
struct CodepointBuffer {
    ptr: *mut u32,
    cap: usize,
    len: usize,
}

#[repr(C)]
struct GString {
    ptr: *const u8,
    len: usize,
}

const SUCCESS: i32 = 0;
const OPT_KITTY_IMAGE_STORAGE_LIMIT: i32 = 16;
const OPT_SCROLLBACK_MAX_BYTES: i32 = 28;
const OPT_CONTINUATION_MAX_BYTES: i32 = 32;
const DECODER_OPT_MAX_CONTINUATION_BYTES: i32 = 1;
const DECODER_OPT_RETAIN_CONTINUATION: i32 = 2;
const DATA_ACTIVE_SCREEN: i32 = 6;
const DATA_TITLE: i32 = 12;
const RS_COLS: i32 = 1;
const RS_ROWS: i32 = 2;
const RS_DIRTY: i32 = 3;
const RS_ROW_ITERATOR: i32 = 4;
const RS_CURSOR_STYLE: i32 = 10;
const RS_CURSOR_VISIBLE: i32 = 11;
const RS_CURSOR_IN_VIEWPORT: i32 = 14;
const RS_CURSOR_X: i32 = 15;
const RS_CURSOR_Y: i32 = 16;
const RS_OPT_DIRTY: i32 = 1;
const DIRTY_NONE: i32 = 0;
const DIRTY_FULL: i32 = 2;
const ROW_CELLS: i32 = 3;
const ROW_OPT_DIRTY: i32 = 1;
const CELL_RAW: i32 = 1;
const CELL_STYLE: i32 = 2;
const CELL_GRAPHEMES: i32 = 4;
const CELL_DATA_WIDE: i32 = 3;
const WIDE_WIDE: i32 = 1;
const WIDE_SPACER_TAIL: i32 = 2;
const SCREEN_ALTERNATE: i32 = 1;

unsafe extern "C" {
    fn ghostty_terminal_new(alloc: *const c_void, out: *mut Terminal, cols: u16, rows: u16) -> i32;
    fn ghostty_terminal_free(t: Terminal);
    fn ghostty_terminal_resize(t: Terminal, cols: u16, rows: u16, cw: u32, ch: u32) -> i32;
    fn ghostty_terminal_set(t: Terminal, opt: i32, value: *const c_void) -> i32;
    fn ghostty_terminal_vt_write(t: Terminal, data: *const u8, len: usize);
    fn ghostty_snapshot_decoder_new_buf(alloc: *const c_void, out: *mut Decoder, ptr: *const u8, len: usize) -> i32;
    fn ghostty_snapshot_decoder_set(d: Decoder, opt: i32, value: *const c_void) -> i32;
    fn ghostty_snapshot_decoder_decode(d: Decoder, out: *mut Terminal) -> i32;
    fn ghostty_snapshot_decoder_free(d: Decoder);
    fn ghostty_terminal_get(t: Terminal, data: i32, out: *mut c_void) -> i32;
    fn ghostty_render_state_new(alloc: *const c_void, out: *mut RenderState) -> i32;
    fn ghostty_render_state_free(s: RenderState);
    fn ghostty_render_state_update(s: RenderState, t: Terminal) -> i32;
    fn ghostty_render_state_get(s: RenderState, data: i32, out: *mut c_void) -> i32;
    fn ghostty_render_state_set(s: RenderState, opt: i32, value: *const c_void) -> i32;
    fn ghostty_render_state_row_iterator_new(alloc: *const c_void, out: *mut Rows) -> i32;
    fn ghostty_render_state_row_iterator_free(r: Rows);
    fn ghostty_render_state_row_iterator_next(r: Rows) -> bool;
    fn ghostty_render_state_row_iterator_next_dirty(r: Rows, y: *mut u16) -> bool;
    fn ghostty_render_state_row_get(r: Rows, data: i32, out: *mut c_void) -> i32;
    fn ghostty_render_state_row_set(r: Rows, opt: i32, value: *const c_void) -> i32;
    fn ghostty_render_state_row_cells_new(alloc: *const c_void, out: *mut Cells) -> i32;
    fn ghostty_render_state_row_cells_free(c: Cells);
    fn ghostty_render_state_row_cells_next(c: Cells) -> bool;
    fn ghostty_render_state_row_cells_get(c: Cells, data: i32, out: *mut c_void) -> i32;
    fn ghostty_cell_get(cell: u64, data: i32, out: *mut c_void) -> i32;
}

/// As libdesk-term's PtySession: the phone pages through the same history the window keeps.
const SCROLLBACK_BYTES: usize = 10_000_000;
const CONTINUATION_BYTES: usize = 1 << 20;

/// The render state and its iterators, made once per engine.
struct Render {
    state: NonNull<RenderImpl>,
    rows: NonNull<RowsImpl>,
    cells: NonNull<CellsImpl>,
}

impl Render {
    fn new() -> Option<Self> {
        let (mut state, mut rows, mut cells) = (null_mut(), null_mut(), null_mut());
        // SAFETY: valid out pointers; each handle made here is freed once, here on failure or in Drop.
        unsafe {
            ghostty_render_state_new(null(), &mut state);
            ghostty_render_state_row_iterator_new(null(), &mut rows);
            ghostty_render_state_row_cells_new(null(), &mut cells);
            match (NonNull::new(state), NonNull::new(rows), NonNull::new(cells)) {
                (Some(state), Some(rows), Some(cells)) => Some(Self { state, rows, cells }),
                _ => {
                    ghostty_render_state_row_cells_free(cells);
                    ghostty_render_state_row_iterator_free(rows);
                    ghostty_render_state_free(state);
                    None
                }
            }
        }
    }
}

impl Drop for Render {
    fn drop(&mut self) {
        // SAFETY: each handle is live and freed once.
        unsafe {
            ghostty_render_state_row_cells_free(self.cells.as_ptr());
            ghostty_render_state_row_iterator_free(self.rows.as_ptr());
            ghostty_render_state_free(self.state.as_ptr());
        }
    }
}

/// A dropped viewer engine stops its start within one step of this size.
const START_STEP: usize = 64 << 10;

pub struct Engine {
    term: NonNull<TerminalImpl>,
    size: WinSize,
    render: Render,
    /// The screen as of the last `screen` call; only rows marked dirty since then are read again.
    screen: Screen,
}

impl Engine {
    /// The screen after `snapshot` (taken at `size`), then `tail` with each resize at its offset in the tail. A
    /// snapshot that does not decode (another terminal build) leaves the tail alone on a fresh terminal, as the
    /// window does. The tail goes in steps of `START_STEP`; once `quit` is true the rest is skipped. None only when
    /// libghostty cannot allocate a terminal.
    pub fn start(
        snapshot: &[u8],
        size: WinSize,
        tail: &[u8],
        resizes: impl IntoIterator<Item = (usize, WinSize)>,
        quit: impl Fn() -> bool,
    ) -> Option<Self> {
        let size = WinSize { cols: size.cols.max(1), rows: size.rows.max(1), ..size };
        let render = Render::new()?;
        let term = NonNull::new(decode(snapshot)).or_else(|| {
            let mut t = null_mut();
            // SAFETY: `t` is a valid out pointer; cols and rows are non-zero.
            let ok = unsafe { ghostty_terminal_new(null(), &mut t, size.cols, size.rows) } == SUCCESS;
            if ok { NonNull::new(t) } else { None }
        })?;
        let mut engine = Self { term, size, render, screen: Screen::default() };
        engine.apply_size(size);
        engine.configure();
        let mut at = 0;
        for (to, size) in resizes.into_iter().map(|(to, s)| (to, Some(s))).chain([(tail.len(), None)]) {
            let to = to.clamp(at, tail.len());
            for step in tail[at..to].chunks(START_STEP) {
                if quit() {
                    return Some(engine);
                }
                engine.write(step);
            }
            if let Some(size) = size {
                engine.resize(size);
            }
            at = to;
        }
        Some(engine)
    }

    fn configure(&mut self) {
        let t = self.term.as_ptr();
        let images: u64 = 0;
        // SAFETY: each value points to the type the option documents and lives for the call.
        unsafe {
            ghostty_terminal_set(t, OPT_SCROLLBACK_MAX_BYTES, (&SCROLLBACK_BYTES as *const usize).cast());
            ghostty_terminal_set(t, OPT_CONTINUATION_MAX_BYTES, (&CONTINUATION_BYTES as *const usize).cast());
            // Viewers get no images; zero frees any a snapshot brought.
            ghostty_terminal_set(t, OPT_KITTY_IMAGE_STORAGE_LIMIT, (&images as *const u64).cast());
        }
    }

    pub fn write(&mut self, bytes: &[u8]) {
        if bytes.is_empty() {
            return;
        }
        // SAFETY: the terminal is live; the slice is valid for `len` bytes.
        unsafe { ghostty_terminal_vt_write(self.term.as_ptr(), bytes.as_ptr(), bytes.len()) }
    }

    /// Follows the pty size; a zero size (no pty) keeps the last one.
    pub fn resize(&mut self, size: WinSize) {
        if size.cols == 0 || size.rows == 0 || size == self.size {
            return;
        }
        self.apply_size(size);
    }

    fn apply_size(&mut self, size: WinSize) {
        let cw = u32::from(size.xpixel) / u32::from(size.cols);
        let ch = u32::from(size.ypixel) / u32::from(size.rows);
        // SAFETY: the terminal is live; cols and rows are non-zero.
        unsafe { ghostty_terminal_resize(self.term.as_ptr(), size.cols, size.rows, cw, ch) };
        self.size = size;
    }

    /// The screen now. Reads only the rows that changed since the last call.
    pub fn screen(&mut self) -> &Screen {
        let t = self.term.as_ptr();
        let (state, rows, cells) = (self.render.state.as_ptr(), self.render.rows.as_ptr(), self.render.cells.as_ptr());
        let (mut cols, mut height, mut dirty) = (0u16, 0u16, DIRTY_NONE);
        let (mut style, mut visible, mut in_view, mut x, mut y) = (0i32, false, false, 0u16, 0u16);
        let mut active = 0i32;
        let mut title = GString { ptr: null(), len: 0 };
        // SAFETY: live handles; each out pointer has the type its key documents.
        unsafe {
            ghostty_render_state_update(state, t);
            ghostty_render_state_get(state, RS_COLS, (&raw mut cols).cast());
            ghostty_render_state_get(state, RS_ROWS, (&raw mut height).cast());
            ghostty_render_state_get(state, RS_DIRTY, (&raw mut dirty).cast());
            ghostty_render_state_get(state, RS_CURSOR_STYLE, (&raw mut style).cast());
            ghostty_render_state_get(state, RS_CURSOR_VISIBLE, (&raw mut visible).cast());
            ghostty_render_state_get(state, RS_CURSOR_IN_VIEWPORT, (&raw mut in_view).cast());
            if in_view {
                ghostty_render_state_get(state, RS_CURSOR_X, (&raw mut x).cast());
                ghostty_render_state_get(state, RS_CURSOR_Y, (&raw mut y).cast());
            }
            ghostty_terminal_get(t, DATA_ACTIVE_SCREEN, (&raw mut active).cast());
            ghostty_terminal_get(t, DATA_TITLE, (&raw mut title).cast());
        }
        let s = &mut self.screen;
        s.cursor = Cursor { x, y, visible: visible && in_view, shape: style as u8 };
        s.alt = active == SCREEN_ALTERNATE;
        s.title.clear();
        if !title.ptr.is_null() {
            // SAFETY: libghostty keeps the title bytes valid until the next write; they are copied now.
            s.title.push_str(&String::from_utf8_lossy(unsafe { std::slice::from_raw_parts(title.ptr, title.len) }));
        }
        let full = dirty == DIRTY_FULL || s.cols != cols || s.rows != height;
        if full {
            s.cols = cols;
            s.rows = height;
            s.lines = vec![Line::new(); usize::from(height)];
        }
        if dirty == DIRTY_NONE && !full {
            return &self.screen;
        }
        let mut iter = rows;
        let clean = false;
        let none = DIRTY_NONE;
        // SAFETY: live handles; the iterator and cells write into the handles made by Render.
        unsafe {
            ghostty_render_state_get(state, RS_ROW_ITERATOR, (&raw mut iter).cast());
            let mut row = 0u16;
            loop {
                let more = if full {
                    let more = ghostty_render_state_row_iterator_next(iter);
                    y = row;
                    row += 1;
                    more
                } else {
                    ghostty_render_state_row_iterator_next_dirty(iter, &mut y)
                };
                if !more {
                    break;
                }
                let mut c = cells;
                ghostty_render_state_row_get(iter, ROW_CELLS, (&raw mut c).cast());
                if let Some(line) = s.lines.get_mut(usize::from(y)) {
                    read_line(c, line);
                }
                ghostty_render_state_row_set(iter, ROW_OPT_DIRTY, (&raw const clean).cast());
            }
            ghostty_render_state_set(state, RS_OPT_DIRTY, (&raw const none).cast());
        }
        &self.screen
    }

    #[cfg(test)]
    fn handle(&self) -> Terminal {
        self.term.as_ptr()
    }
}

impl Drop for Engine {
    fn drop(&mut self) {
        // SAFETY: the terminal is live and freed once.
        unsafe { ghostty_terminal_free(self.term.as_ptr()) }
    }
}

fn color(c: StyleColor) -> Color {
    match c.tag {
        1 => Color::Palette(c.value[0]),
        2 => Color::Rgb(c.value[0], c.value[1], c.value[2]),
        _ => Color::Default,
    }
}

/// One row's cells as runs; blank default cells at the end are left out.
///
/// # Safety
/// `cells` is a live row cells handle positioned before the first cell.
unsafe fn read_line(cells: Cells, line: &mut Line) {
    line.clear();
    let mut cps = [0u32; 32];
    while unsafe { ghostty_render_state_row_cells_next(cells) } {
        let (mut raw, mut wide, mut gs) = (0u64, 0i32, GStyle { fg: NONE, bg: NONE, underline: NONE, flags: 0, reserved: 0 });
        let mut buf = CodepointBuffer { ptr: cps.as_mut_ptr(), cap: cps.len(), len: 0 };
        // SAFETY: the out pointers have the types the keys document; `buf` points at `cps`.
        unsafe {
            ghostty_render_state_row_cells_get(cells, CELL_RAW, (&raw mut raw).cast());
            ghostty_cell_get(raw, CELL_DATA_WIDE, (&raw mut wide).cast());
            if wide == WIDE_SPACER_TAIL {
                continue;
            }
            ghostty_render_state_row_cells_get(cells, CELL_STYLE, (&raw mut gs).cast());
            ghostty_render_state_row_cells_get(cells, CELL_GRAPHEMES, (&raw mut buf).cast());
        }
        let style = Style { fg: color(gs.fg), bg: color(gs.bg), underline: color(gs.underline), flags: gs.flags };
        let n = buf.len.min(cps.len());
        let wide = wide == WIDE_WIDE;
        let kind = match (n > 1, wide) {
            (false, false) => RunKind::Narrow,
            (false, true) => RunKind::Wide,
            (true, false) => RunKind::Cluster,
            (true, true) => RunKind::WideCluster,
        };
        let mergeable = matches!(kind, RunKind::Narrow | RunKind::Wide);
        let run = match line.last_mut() {
            Some(r) if mergeable && r.kind == kind && r.style == style => r,
            _ => {
                line.push(Run { style, kind, text: String::new() });
                line.last_mut().expect("pushed")
            }
        };
        if n == 0 {
            run.text.push(' ');
        }
        run.text.extend(cps[..n].iter().map(|&c| char::from_u32(c).unwrap_or(char::REPLACEMENT_CHARACTER)));
    }
    while let Some(last) = line.last_mut() {
        if last.style != Style::default() || last.kind != RunKind::Narrow {
            break;
        }
        let kept = last.text.trim_end_matches(' ').len();
        last.text.truncate(kept);
        if !last.text.is_empty() {
            break;
        }
        line.pop();
    }
}

const NONE: StyleColor = StyleColor { tag: 0, value: [0; 3] };

/// The terminal a snapshot holds, or null.
fn decode(snapshot: &[u8]) -> Terminal {
    if snapshot.is_empty() {
        return null_mut();
    }
    let mut d = null_mut();
    let mut t = null_mut();
    let retain = true;
    // SAFETY: `snapshot` outlives the decoder, freed before return; out pointers are valid.
    unsafe {
        if ghostty_snapshot_decoder_new_buf(null(), &mut d, snapshot.as_ptr(), snapshot.len()) != SUCCESS {
            return null_mut();
        }
        ghostty_snapshot_decoder_set(
            d,
            DECODER_OPT_MAX_CONTINUATION_BYTES,
            (&CONTINUATION_BYTES as *const usize).cast(),
        );
        ghostty_snapshot_decoder_set(d, DECODER_OPT_RETAIN_CONTINUATION, (&retain as *const bool).cast());
        if ghostty_snapshot_decoder_decode(d, &mut t) != SUCCESS {
            t = null_mut();
        }
        ghostty_snapshot_decoder_free(d);
    }
    t
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Instant;

    unsafe extern "C" {
        fn ghostty_snapshot_encode_alloc(t: Terminal, alloc: *const c_void, out: *mut *mut u8, len: *mut usize) -> i32;
        fn ghostty_formatter_terminal_new(alloc: *const c_void, out: *mut *mut c_void, t: Terminal) -> i32;
        fn ghostty_formatter_set(f: *mut c_void, opt: i32, value: *const c_void) -> i32;
        fn ghostty_formatter_format_alloc(
            f: *mut c_void,
            alloc: *const c_void,
            out: *mut *mut u8,
            len: *mut usize,
        ) -> i32;
        fn ghostty_formatter_free(f: *mut c_void);
        fn ghostty_free(alloc: *const c_void, ptr: *mut u8, len: usize);
        fn ghostty_terminal_get(t: Terminal, data: i32, out: *mut c_void) -> i32;
    }

    fn take(ptr: *mut u8, len: usize) -> Vec<u8> {
        // SAFETY: libghostty allocated `len` bytes at `ptr` with the default allocator.
        unsafe {
            let v = std::slice::from_raw_parts(ptr, len).to_vec();
            ghostty_free(null(), ptr, len);
            v
        }
    }

    fn snapshot(e: &Engine) -> Vec<u8> {
        let (mut ptr, mut len) = (null_mut(), 0);
        // SAFETY: valid out pointers on a live terminal.
        assert_eq!(unsafe { ghostty_snapshot_encode_alloc(e.handle(), null(), &mut ptr, &mut len) }, SUCCESS);
        take(ptr, len)
    }

    /// Every row with its styles (VT format, untrimmed), plus the cursor.
    fn screen(e: &Engine) -> (Vec<u8>, u16, u16) {
        let (mut f, mut ptr, mut len) = (null_mut(), null_mut(), 0);
        let (vt, trim) = (1i32, false);
        let (mut x, mut y) = (0u16, 0u16);
        // SAFETY: valid out pointers on a live terminal; option values have the documented types.
        unsafe {
            assert_eq!(ghostty_formatter_terminal_new(null(), &mut f, e.handle()), SUCCESS);
            ghostty_formatter_set(f, 1, (&vt as *const i32).cast());
            ghostty_formatter_set(f, 3, (&trim as *const bool).cast());
            assert_eq!(ghostty_formatter_format_alloc(f, null(), &mut ptr, &mut len), SUCCESS);
            ghostty_formatter_free(f);
            ghostty_terminal_get(e.handle(), 3, (&mut x as *mut u16).cast());
            ghostty_terminal_get(e.handle(), 4, (&mut y as *mut u16).cast());
        }
        (take(ptr, len), x, y)
    }

    fn size(cols: u16, rows: u16) -> WinSize {
        WinSize { cols, rows, xpixel: cols * 8, ypixel: rows * 16 }
    }

    /// Colored lines, a title, an alternate screen visit and wide characters.
    fn output(lines: usize) -> Vec<u8> {
        let mut out = Vec::new();
        for i in 0..lines {
            out.extend(format!("\x1b[3{}mline {i} 漢字\x1b[0m {}\r\n", i % 8, "x".repeat(i % 97)).bytes());
            if i % 500 == 250 {
                out.extend(b"\x1b]2;title\x07\x1b[?1049h\x1b[2Jalt\x1b[?1049l");
            }
        }
        out
    }

    /// A viewer's engine started from the window's snapshot and the tail after it shows what an engine that
    /// parsed every byte shows.
    #[test]
    fn snapshot_and_tail_equal_the_whole_stream() {
        let all = output(3000);
        let cut = all.len() / 2;
        let cut = cut + all[cut..].windows(2).position(|w| w == b"\r\n").unwrap() + 2;
        let whole = Engine::start(&[], size(80, 24), &all, [], || false).unwrap();
        let head = Engine::start(&[], size(80, 24), &all[..cut], [], || false).unwrap();
        let caught_up = Engine::start(&snapshot(&head), size(80, 24), &all[cut..], [], || false).unwrap();
        assert_eq!(screen(&caught_up), screen(&whole));
        assert_ne!(screen(&head), screen(&whole), "the tail must change the screen");
    }

    /// Styles, wide cells and a cluster read as runs; blank default cells at the end are left out.
    #[test]
    fn a_row_reads_as_styled_runs() {
        let mut e = Engine::start(&[], size(20, 3), "hi\x1b[1;31mred\x1b[0m 漢e\u{301}".as_bytes(), [], || false).unwrap();
        let s = e.screen().clone();
        let red = Style { fg: Color::Palette(1), flags: crate::frame::flag::BOLD, ..Style::default() };
        let run = |style, kind, text: &str| Run { style, kind, text: text.into() };
        assert_eq!(
            s.lines[0],
            vec![
                run(Style::default(), RunKind::Narrow, "hi"),
                run(red, RunKind::Narrow, "red"),
                run(Style::default(), RunKind::Narrow, " "),
                run(Style::default(), RunKind::Wide, "漢"),
                run(Style::default(), RunKind::Cluster, "e\u{301}"),
            ]
        );
        assert_eq!((s.cols, s.rows, s.lines.len()), (20, 3, 3));
        assert!(s.lines[1].is_empty());
        assert_eq!((s.cursor.x, s.cursor.y, s.cursor.visible), (9, 0, true));
    }

    /// After every chunk of seeded output (scrolls, erases, the alternate screen, resizes), the screen an engine
    /// keeps up to date row by row equals the screen of a fresh engine started from every byte so far and the
    /// resizes at their offsets.
    #[test]
    fn the_kept_screen_equals_a_fresh_read_after_every_chunk() {
        let pieces: [&[u8]; 10] = [
            b"line\r\n",
            b"\x1b[32mgreen\x1b[0m",
            b"\x1b[2J\x1b[H",
            b"\x1b[?1049h",
            b"\x1b[?1049l",
            b"\x1b[5;3Hx",
            b"\x1b[K",
            "漢字".as_bytes(),
            b"\x1b]2;title\x07",
            b"\x1b[?25l",
        ];
        for seed in 1..=30u64 {
            let mut r = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15);
            let mut next = || {
                r ^= r << 13;
                r ^= r >> 7;
                r ^= r << 17;
                r
            };
            let mut sz = size(12, 6);
            let mut kept = Engine::start(&[], sz, &[], [], || false).unwrap();
            let mut all = Vec::new();
            let mut sizes = Vec::new();
            for step in 0..60 {
                if next() % 8 == 0 {
                    sz = size(8 + (next() % 10) as u16, 3 + (next() % 6) as u16);
                    kept.resize(sz);
                    sizes.push((all.len(), sz));
                } else {
                    let p = pieces[(next() % pieces.len() as u64) as usize];
                    kept.write(p);
                    all.extend_from_slice(p);
                }
                let mut fresh = Engine::start(&[], size(12, 6), &all, sizes.iter().copied(), || false).unwrap();
                assert_eq!(kept.screen(), fresh.screen(), "seed {seed} step {step}");
            }
        }
    }

    /// A snapshot that does not decode leaves the tail alone on a fresh terminal.
    #[test]
    fn a_bad_snapshot_shows_the_tail() {
        let tail = b"after\r\n";
        let bad = Engine::start(b"not a snapshot", size(40, 10), tail, [], || false).unwrap();
        let fresh = Engine::start(&[], size(40, 10), tail, [], || false).unwrap();
        assert_eq!(screen(&bad), screen(&fresh));
    }

    /// A full frame of a busy 80x40 screen (colored runs, wide cells): budget 12 KB.
    #[test]
    #[ignore = "measure: cargo test --release -- --ignored --nocapture full_frame"]
    fn full_frame_size_of_a_busy_80x40_screen() {
        let mut e = Engine::start(&[], size(80, 40), &output(200), [], || false).unwrap();
        let frame = e.screen().diff(None, 1);
        let bytes = crate::proto::HolderMsg::Frame { id: 1, frame }.encode();
        println!("full frame 80x40: {} bytes", bytes.len());
    }

    /// Catch-up of a 4 MiB tail (the default snapshot_at): budget 50 ms in a release build.
    #[test]
    #[ignore = "measure: cargo test --release -- --ignored --nocapture catch_up"]
    fn catch_up_of_a_4_mib_tail() {
        let mut tail = output(40_000);
        while tail.len() < 4 << 20 {
            tail.extend_from_within(..tail.len().min((4 << 20) - tail.len()));
        }
        let mut times: Vec<f64> = (0..20)
            .map(|_| {
                let t = Instant::now();
                drop(Engine::start(&[], size(200, 60), &tail, [], || false).unwrap());
                t.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!("catch-up 4 MiB: median {:.1} ms, max {:.1} ms", times[10], times[19]);
    }
}
