//! A session's screen state for viewers: libghostty-vt 1.0.1 (the pin of tools/build-libghostty.sh), linked
//! statically. It answers no queries: the window does that on the pty.
#![allow(unsafe_code)]

use std::ffi::c_void;
use std::ptr::{NonNull, null, null_mut};

use std::collections::{HashMap, VecDeque};

use crate::frame::{Color, Cursor, Line, RowPrompt, Run, RunKind, Screen, Semantic, Style};
use crate::marks::{Mark, MarkParser};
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
const OPT_USERDATA: i32 = 1;
const OPT_WRITE_PTY: i32 = 2;
/// Replies kept between two `take_replies` calls; a program that floods queries loses the rest.
const MAX_REPLIES: usize = 64 << 10;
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
const ROW_RAW: i32 = 2;
const ROW_CELLS: i32 = 3;
const ROW_DATA_WRAP: i32 = 1;
const ROW_DATA_SEMANTIC_PROMPT: i32 = 6;
const ROW_SEMANTIC_PROMPT: i32 = 1;
const ROW_SEMANTIC_CONTINUATION: i32 = 2;
const ROW_OPT_DIRTY: i32 = 1;
const CELL_RAW: i32 = 1;
const CELL_STYLE: i32 = 2;
const CELL_GRAPHEMES: i32 = 4;
const CELL_DATA_WIDE: i32 = 3;
const CELL_DATA_SEMANTIC: i32 = 9;
const CELL_SEMANTIC_INPUT: i32 = 1;
const CELL_SEMANTIC_PROMPT: i32 = 2;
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
    fn ghostty_snapshot_encode_alloc(t: Terminal, alloc: *const c_void, out: *mut *mut u8, len: *mut usize) -> i32;
    fn ghostty_free(alloc: *const c_void, ptr: *mut u8, len: usize);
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
    fn ghostty_row_get(row: u64, data: i32, out: *mut c_void) -> i32;
    fn ghostty_terminal_scroll_viewport(t: Terminal, behavior: ScrollViewport) -> i32;
    fn ghostty_key_encoder_new(alloc: *const c_void, out: *mut Handle) -> i32;
    fn ghostty_key_encoder_free(e: Handle);
    fn ghostty_key_encoder_set_from_terminal(e: Handle, t: Terminal) -> i32;
    fn ghostty_key_encoder_encode(e: Handle, ev: Handle, buf: *mut u8, len: usize, out: *mut usize) -> i32;
    fn ghostty_key_event_new(alloc: *const c_void, out: *mut Handle) -> i32;
    fn ghostty_key_event_free(ev: Handle);
    fn ghostty_key_event_set_action(ev: Handle, action: i32) -> i32;
    fn ghostty_key_event_set_key(ev: Handle, key: i32) -> i32;
    fn ghostty_key_event_set_mods(ev: Handle, mods: u16) -> i32;
    fn ghostty_key_event_set_utf8(ev: Handle, utf8: GString) -> i32;
    fn ghostty_mouse_encoder_new(alloc: *const c_void, out: *mut Handle) -> i32;
    fn ghostty_mouse_encoder_free(e: Handle);
    fn ghostty_mouse_encoder_set(e: Handle, opt: i32, value: *const c_void) -> i32;
    fn ghostty_mouse_encoder_set_from_terminal(e: Handle, t: Terminal) -> i32;
    fn ghostty_mouse_encoder_encode(e: Handle, ev: Handle, buf: *mut u8, len: usize, out: *mut usize) -> i32;
    fn ghostty_mouse_event_new(alloc: *const c_void, out: *mut Handle) -> i32;
    fn ghostty_mouse_event_free(ev: Handle);
    fn ghostty_mouse_event_set_action(ev: Handle, action: i32) -> i32;
    fn ghostty_mouse_event_set_button(ev: Handle, button: i32) -> i32;
    fn ghostty_mouse_event_clear_button(ev: Handle) -> i32;
    fn ghostty_mouse_event_set_mods(ev: Handle, mods: u16) -> i32;
    fn ghostty_mouse_event_set_position(ev: Handle, position: MousePosition) -> i32;
    fn ghostty_paste_is_safe(data: *const u8, len: usize) -> bool;
    fn ghostty_terminal_grid_ref_track(t: Terminal, point: Point, out: *mut *mut TrackedImpl) -> i32;
    fn ghostty_tracked_grid_ref_point(r: *mut TrackedImpl, tag: i32, out: *mut Coord) -> i32;
    fn ghostty_tracked_grid_ref_free(r: *mut TrackedImpl);
    fn ghostty_paste_encode(data: *mut u8, len: usize, bracketed: bool, buf: *mut u8, cap: usize, out: *mut usize)
    -> i32;
}

/// A key or mouse encoder or event.
type Handle = *mut c_void;

/// A tracked grid ref: it follows its cell through scrolling and reflow, and has no value once the row is gone.
#[repr(C)]
struct TrackedImpl {
    _p: [u8; 0],
}

/// GhosttyPoint: `value` is the C union; a coordinate is u16 x at byte 0 and u32 y at byte 4 (little endian).
#[repr(C)]
struct Point {
    tag: i32,
    value: [u64; 2],
}

#[repr(C)]
#[derive(Default)]
struct Coord {
    x: u16,
    y: u32,
}

const POINT_ACTIVE: i32 = 0;
const POINT_VIEWPORT: i32 = 1;
const POINT_SCREEN: i32 = 2;
const DATA_CURSOR_Y: i32 = 4;

/// A prompt's row, by the stream offset of its OSC 133 A.
struct Anchor {
    start: u64,
    at: NonNull<TrackedImpl>,
}

impl Drop for Anchor {
    fn drop(&mut self) {
        // SAFETY: the ref is owned and freed once; freeing after its terminal is allowed.
        unsafe { ghostty_tracked_grid_ref_free(self.at.as_ptr()) }
    }
}

/// Prompt rows the engine follows, oldest dropped first: four per kept command (`MAX_COMMANDS`), as prompts with
/// no command (an empty Enter, Ctrl-C) also take one.
const MAX_ANCHORS: usize = 400;

#[repr(C)]
struct ScrollViewport {
    tag: i32,
    /// The C union: `row` for `SCROLL_ROW`.
    value: [u64; 2],
}

#[repr(C)]
struct MousePosition {
    x: f32,
    y: f32,
}

#[repr(C)]
struct MouseEncoderSize {
    size: usize,
    screen_width: u32,
    screen_height: u32,
    cell_width: u32,
    cell_height: u32,
    padding_top: u32,
    padding_bottom: u32,
    padding_right: u32,
    padding_left: u32,
}

#[repr(C)]
struct ModeConfig {
    mode: u16,
    value: bool,
}

const OUT_OF_SPACE: i32 = -3;
const DATA_SCROLLBACK_ROWS: i32 = 15;
const DATA_MODE: i32 = 37;
const SCROLL_BOTTOM: i32 = 1;
const SCROLL_ROW: i32 = 3;
const MOUSE_OPT_SIZE: i32 = 3;
const MOUSE_OPT_ANY_BUTTON_PRESSED: i32 = 4;
const MOUSE_PRESS: u8 = 0;
const MOUSE_RELEASE: u8 = 1;
const MOUSE_MOTION: u8 = 2;
/// DEC private mode 2004 (`ghostty_mode_new(2004, false)`).
const MODE_BRACKETED_PASTE: u16 = 2004;
/// The highest `GhosttyKey` (`GHOSTTY_KEY_PASTE`).
const KEY_MAX: u16 = 175;
const MOUSE_BUTTON_MAX: u8 = 11;
/// The most scrollback rows one `history` call returns.
pub const MAX_HISTORY_ROWS: u32 = 1000;

/// What a viewer's input sends to the pty.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Encoded {
    /// Empty when the event sends nothing (a release in legacy mode, a mouse event nobody tracks).
    Bytes(Vec<u8>),
    /// A paste the safety check refused and the viewer did not force.
    Unsafe,
    /// An unknown key, action or button, or libghostty failed.
    Failed,
}

/// A viewer's key, as `ClientMsg::Key` documents it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KeyEvent {
    pub key: u16,
    pub mods: u16,
    pub action: u8,
    pub text: String,
}

/// A viewer's mouse event, as `ClientMsg::Mouse` documents it.
#[derive(Debug, Clone, PartialEq)]
pub struct MouseEvent {
    pub action: u8,
    pub button: u8,
    pub mods: u16,
    pub x: f32,
    pub y: f32,
}

/// The key and mouse encoders and their reused events, made on the first input.
struct Encoders {
    key: Handle,
    key_event: Handle,
    mouse: Handle,
    mouse_event: Handle,
}

impl Encoders {
    fn new() -> Option<Self> {
        let mut e = Self { key: null_mut(), key_event: null_mut(), mouse: null_mut(), mouse_event: null_mut() };
        // SAFETY: valid out pointers; Drop frees each handle that was made, also when one fails.
        unsafe {
            ghostty_key_encoder_new(null(), &mut e.key);
            ghostty_key_event_new(null(), &mut e.key_event);
            ghostty_mouse_encoder_new(null(), &mut e.mouse);
            ghostty_mouse_event_new(null(), &mut e.mouse_event);
        }
        let all = !e.key.is_null() && !e.key_event.is_null() && !e.mouse.is_null() && !e.mouse_event.is_null();
        all.then_some(e)
    }
}

impl Drop for Encoders {
    fn drop(&mut self) {
        // SAFETY: each non-null handle is live and freed once.
        unsafe {
            if !self.key.is_null() {
                ghostty_key_encoder_free(self.key);
            }
            if !self.key_event.is_null() {
                ghostty_key_event_free(self.key_event);
            }
            if !self.mouse.is_null() {
                ghostty_mouse_encoder_free(self.mouse);
            }
            if !self.mouse_event.is_null() {
                ghostty_mouse_event_free(self.mouse_event);
            }
        }
    }
}

/// Runs a libghostty encode call into a buffer that grows once to the size the call reports.
fn encoded(mut call: impl FnMut(*mut u8, usize, &mut usize) -> i32) -> Encoded {
    let mut buf = vec![0u8; 128];
    let mut n = 0usize;
    let mut r = call(buf.as_mut_ptr(), buf.len(), &mut n);
    if r == OUT_OF_SPACE {
        buf.resize(n, 0);
        r = call(buf.as_mut_ptr(), buf.len(), &mut n);
    }
    if r != SUCCESS {
        return Encoded::Failed;
    }
    buf.truncate(n);
    Encoded::Bytes(buf)
}

/// As andromeda-term's PtySession: the phone pages through the same history the window keeps.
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
    encoders: Option<Encoders>,
    /// Bit `b` set while viewers hold mouse button `b` down.
    buttons: u16,
    /// The cell of the last reported motion; a motion inside it reports nothing, as in the window. The encoder
    /// cannot track it: `set_from_terminal` before each event clears its last cell.
    motion_cell: Option<(u16, u16)>,
    /// The render state `history` reads the scrolled viewport with, so the screen's own dirty rows stay intact.
    history: Option<Render>,
    /// The stream offset of the next byte `write` gets.
    offset: u64,
    marks: MarkParser,
    /// Oldest first.
    anchors: VecDeque<Anchor>,
    /// Query replies (DA, DSR, mode reports) since the last `take_replies`.
    #[expect(clippy::box_collection, reason = "the terminal's userdata points here, so the address must not move")]
    replies: Box<Vec<u8>>,
}

impl Engine {
    /// The screen after `snapshot` (taken at `size`), then `tail` with each resize at its offset in the tail. A
    /// snapshot that does not decode (another terminal build) leaves the tail alone on a fresh terminal, as the
    /// window does. The tail goes in steps of `START_STEP`; once `quit` is true the rest is skipped. `at` is the
    /// stream offset of the tail. None only when libghostty cannot allocate a terminal.
    pub fn start(
        snapshot: &[u8],
        size: WinSize,
        tail: &[u8],
        resizes: impl IntoIterator<Item = (usize, WinSize)>,
        at: u64,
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
        let mut engine = Self {
            term,
            size,
            render,
            screen: Screen::default(),
            encoders: None,
            buttons: 0,
            motion_cell: None,
            history: None,
            offset: at,
            marks: MarkParser::default(),
            anchors: VecDeque::new(),
            replies: Box::default(),
        };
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
        // The stored output was answered when it was read.
        engine.replies.clear();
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
            ghostty_terminal_set(t, OPT_USERDATA, (&raw mut *self.replies).cast());
            ghostty_terminal_set(t, OPT_WRITE_PTY, on_write_pty as *const c_void);
        }
    }

    /// The query replies of the output parsed since the last call.
    pub fn take_replies(&mut self) -> Vec<u8> {
        std::mem::take(&mut *self.replies)
    }

    /// Parses `bytes`; each prompt mark (OSC 133 A) anchors the cursor's row once the bytes up to it are parsed.
    pub fn write(&mut self, bytes: &[u8]) {
        let mut starts = Vec::new();
        self.marks.feed(bytes, |i, mark| {
            if let Mark::Prompt = mark {
                starts.push(i);
            }
        });
        let mut from = 0;
        for i in starts {
            self.parse(&bytes[from..=i]);
            self.anchor(self.offset + i as u64);
            from = i + 1;
        }
        self.parse(&bytes[from..]);
        self.offset += bytes.len() as u64;
    }

    fn parse(&mut self, bytes: &[u8]) {
        if bytes.is_empty() {
            return;
        }
        // SAFETY: the terminal is live; the slice is valid for `len` bytes.
        unsafe { ghostty_terminal_vt_write(self.term.as_ptr(), bytes.as_ptr(), bytes.len()) }
    }

    // `start` is the offset of the mark's A byte, the offset the holder names the prompt by. Anchors belong to the
    // primary screen; a prompt repainted on its row replaces that row's anchor.
    fn anchor(&mut self, start: u64) {
        let t = self.term.as_ptr();
        let (mut y, mut active, mut at) = (0u16, 0i32, null_mut());
        // SAFETY: the terminal is live; the out pointers have the types the API documents.
        unsafe {
            ghostty_terminal_get(t, DATA_ACTIVE_SCREEN, (&raw mut active).cast());
            ghostty_terminal_get(t, DATA_CURSOR_Y, (&raw mut y).cast());
        }
        if active == SCREEN_ALTERNATE {
            return;
        }
        // SAFETY: as above.
        let ok = unsafe {
            ghostty_terminal_grid_ref_track(t, Point { tag: POINT_ACTIVE, value: [u64::from(y) << 32, 0] }, &mut at)
        } == SUCCESS;
        let Some(at) = NonNull::new(at).filter(|_| ok) else { return };
        let mut last = Coord::default();
        let same_row = self.anchors.back().is_some_and(|a| {
            // SAFETY: the ref is live; `last` has the type the API documents.
            let found = unsafe { ghostty_tracked_grid_ref_point(a.at.as_ptr(), POINT_ACTIVE, &mut last) };
            found == SUCCESS && last.y == u32::from(y)
        });
        if same_row {
            self.anchors.pop_back();
        } else if self.anchors.len() == MAX_ANCHORS {
            self.anchors.pop_front();
        }
        self.anchors.push_back(Anchor { start, at });
    }

    /// Each live anchor's row in coordinate space `tag`, by row.
    fn anchor_rows(&self, tag: i32) -> HashMap<u32, u64> {
        let mut rows = HashMap::new();
        for a in &self.anchors {
            let mut c = Coord::default();
            // SAFETY: the ref is live; `c` has the type the API documents.
            if unsafe { ghostty_tracked_grid_ref_point(a.at.as_ptr(), tag, &mut c) } == SUCCESS {
                rows.insert(c.y, a.start);
            }
        }
        rows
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
            s.lines = vec![Line::default(); usize::from(height)];
        }
        if dirty == DIRTY_NONE && !full {
            self.mark_commands();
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
                if let Some(line) = s.lines.get_mut(usize::from(y)) {
                    read_line(iter, cells, line);
                }
                ghostty_render_state_row_set(iter, ROW_OPT_DIRTY, (&raw const clean).cast());
            }
            ghostty_render_state_set(state, RS_OPT_DIRTY, (&raw const none).cast());
        }
        self.mark_commands();
        &self.screen
    }

    /// Names the command of each viewport row that holds an anchor. Rows move without being dirty (a scroll), so
    /// every row is set again; anchors belong to the primary screen, so the alternate screen shows none.
    fn mark_commands(&mut self) {
        let rows = if self.screen.alt { HashMap::new() } else { self.anchor_rows(POINT_VIEWPORT) };
        for (y, line) in self.screen.lines.iter_mut().enumerate() {
            line.command = rows.get(&(y as u32)).copied();
        }
    }

    fn handle(&self) -> Terminal {
        self.term.as_ptr()
    }
}

impl Engine {
    fn encoders(&mut self) -> Option<&Encoders> {
        if self.encoders.is_none() {
            self.encoders = Encoders::new();
        }
        self.encoders.as_ref()
    }

    /// The bytes a viewer's key sends with the terminal's modes now.
    pub fn key(&mut self, ev: &KeyEvent) -> Encoded {
        if ev.key > KEY_MAX || ev.action > 2 {
            return Encoded::Failed;
        }
        let t = self.term.as_ptr();
        let Some(e) = self.encoders() else { return Encoded::Failed };
        let (enc, event) = (e.key, e.key_event);
        // SAFETY: live handles; `text` outlives the encode call, the last use of the event's text.
        unsafe {
            ghostty_key_encoder_set_from_terminal(enc, t);
            ghostty_key_event_set_action(event, i32::from(ev.action));
            ghostty_key_event_set_key(event, i32::from(ev.key));
            ghostty_key_event_set_mods(event, ev.mods);
            ghostty_key_event_set_utf8(event, GString { ptr: ev.text.as_ptr(), len: ev.text.len() });
        }
        // SAFETY: as above; the buffer pointer and length come from `encoded`.
        let out = encoded(|buf, len, n| unsafe { ghostty_key_encoder_encode(enc, event, buf, len, n) });
        // SAFETY: the event no longer points at `text`.
        unsafe { ghostty_key_event_set_utf8(event, GString { ptr: null(), len: 0 }) };
        out
    }

    /// The bytes a viewer's mouse event sends; empty while the program does not track the mouse.
    pub fn mouse(&mut self, ev: &MouseEvent) -> Encoded {
        if ev.action > 2 || ev.button > MOUSE_BUTTON_MAX || !ev.x.is_finite() || !ev.y.is_finite() {
            return Encoded::Failed;
        }
        match ev.action {
            MOUSE_PRESS if ev.button > 0 => self.buttons |= 1 << ev.button,
            MOUSE_RELEASE if ev.button > 0 => self.buttons &= !(1 << ev.button),
            _ => {}
        }
        let any_pressed = self.buttons != 0;
        let t = self.term.as_ptr();
        let size = self.size;
        let cw = (u32::from(size.xpixel) / u32::from(size.cols)).max(1);
        let ch = (u32::from(size.ypixel) / u32::from(size.rows)).max(1);
        let Some(e) = self.encoders() else { return Encoded::Failed };
        let (enc, event) = (e.mouse, e.mouse_event);
        let geometry = MouseEncoderSize {
            size: size_of::<MouseEncoderSize>(),
            screen_width: cw * u32::from(size.cols),
            screen_height: ch * u32::from(size.rows),
            cell_width: cw,
            cell_height: ch,
            padding_top: 0,
            padding_bottom: 0,
            padding_right: 0,
            padding_left: 0,
        };
        // On the grid: libghostty turns the pixel position into an integer and must not get one out of range.
        let x = ev.x.clamp(0.0, f32::from(size.cols) - 0.5);
        let y = ev.y.clamp(0.0, f32::from(size.rows) - 0.5);
        let cell = (x as u16, y as u16);
        if ev.action == MOUSE_MOTION {
            if self.motion_cell == Some(cell) {
                return Encoded::Bytes(Vec::new());
            }
            self.motion_cell = Some(cell);
        } else {
            self.motion_cell = None;
        }
        let position = MousePosition { x: x * cw as f32, y: y * ch as f32 };
        // SAFETY: live handles; `geometry` and `any_pressed` live for the calls that read them.
        unsafe {
            ghostty_mouse_encoder_set_from_terminal(enc, t);
            ghostty_mouse_encoder_set(enc, MOUSE_OPT_SIZE, (&raw const geometry).cast());
            ghostty_mouse_encoder_set(enc, MOUSE_OPT_ANY_BUTTON_PRESSED, (&raw const any_pressed).cast());
            ghostty_mouse_event_set_action(event, i32::from(ev.action));
            if ev.button == 0 {
                ghostty_mouse_event_clear_button(event);
            } else {
                ghostty_mouse_event_set_button(event, i32::from(ev.button));
            }
            ghostty_mouse_event_set_mods(event, ev.mods);
            ghostty_mouse_event_set_position(event, position);
        }
        // SAFETY: live handles; the buffer pointer and length come from `encoded`.
        encoded(|buf, len, n| unsafe { ghostty_mouse_encoder_encode(enc, event, buf, len, n) })
    }

    /// The bytes a viewer's paste sends, bracketed when the program asks for it.
    pub fn paste(&mut self, text: &[u8], force: bool) -> Encoded {
        // SAFETY: the slice is valid for its length.
        if !force && !unsafe { ghostty_paste_is_safe(text.as_ptr(), text.len()) } {
            return Encoded::Unsafe;
        }
        let mut mode = ModeConfig { mode: MODE_BRACKETED_PASTE, value: false };
        // SAFETY: the terminal is live; `mode` has the type DATA_MODE documents.
        unsafe { ghostty_terminal_get(self.term.as_ptr(), DATA_MODE, (&raw mut mode).cast()) };
        let mut data = text.to_vec();
        // The text, at most as long as given, inside the two 6-byte bracket sequences.
        let mut buf = vec![0u8; data.len() + 12];
        let mut n = 0usize;
        // SAFETY: `data` and `buf` are valid for their lengths; `data` may be changed in place.
        let r = unsafe {
            ghostty_paste_encode(data.as_mut_ptr(), data.len(), mode.value, buf.as_mut_ptr(), buf.len(), &mut n)
        };
        if r != SUCCESS {
            return Encoded::Failed;
        }
        buf.truncate(n);
        Encoded::Bytes(buf)
    }

    /// The stream offset of the next output byte, and the terminal state after every byte before it as the window
    /// encodes it; None when libghostty cannot encode it (no memory).
    pub fn snapshot(&self) -> (u64, Option<Vec<u8>>) {
        let (mut ptr, mut len) = (null_mut(), 0);
        // SAFETY: valid out pointers on a live terminal; libghostty allocated `len` bytes at `ptr` with the default
        // allocator, freed once copied.
        let blob = unsafe {
            if ghostty_snapshot_encode_alloc(self.handle(), null(), &mut ptr, &mut len) != SUCCESS || ptr.is_null() {
                None
            } else {
                let blob = std::slice::from_raw_parts(ptr, len).to_vec();
                ghostty_free(null(), ptr, len);
                Some(blob)
            }
        };
        (self.offset, blob)
    }

    /// Up to `count` (at most `MAX_HISTORY_ROWS`) scrollback rows from row `from` (0: the oldest), and the number of
    /// scrollback rows.
    pub fn history(&mut self, from: u64, count: u32) -> (u64, Vec<Line>) {
        // The screen takes the terminal's changes before the scrolled viewport is read.
        self.screen();
        let t = self.term.as_ptr();
        let mut total = 0usize;
        // SAFETY: the terminal is live; `total` has the type the key documents.
        unsafe { ghostty_terminal_get(t, DATA_SCROLLBACK_ROWS, (&raw mut total).cast()) };
        let total = total as u64;
        let end = total.min(from.saturating_add(u64::from(count.min(MAX_HISTORY_ROWS))));
        let mut lines = Vec::new();
        if from >= end {
            return (total, lines);
        }
        if self.history.is_none() {
            self.history = Render::new();
        }
        let anchors = self.anchor_rows(POINT_SCREEN);
        let Some(h) = &self.history else { return (total, lines) };
        let (state, rows, cells) = (h.state.as_ptr(), h.rows.as_ptr(), h.cells.as_ptr());
        while (lines.len() as u64) < end - from {
            let top = from + lines.len() as u64;
            let mut iter = rows;
            // SAFETY: live handles; a row below the scrollback's end puts that row at the viewport's top.
            unsafe {
                ghostty_terminal_scroll_viewport(t, ScrollViewport { tag: SCROLL_ROW, value: [top, 0] });
                ghostty_render_state_update(state, t);
                ghostty_render_state_get(state, RS_ROW_ITERATOR, (&raw mut iter).cast());
                let before = lines.len();
                while (lines.len() as u64) < end - from && ghostty_render_state_row_iterator_next(iter) {
                    let mut line = Line::default();
                    read_line(iter, cells, &mut line);
                    line.command = anchors.get(&((from + lines.len() as u64) as u32)).copied();
                    lines.push(line);
                }
                if lines.len() == before {
                    break;
                }
            }
        }
        // SAFETY: the terminal is live.
        unsafe { ghostty_terminal_scroll_viewport(t, ScrollViewport { tag: SCROLL_BOTTOM, value: [0; 2] }) };
        (total, lines)
    }
}

unsafe extern "C" fn on_write_pty(_: Terminal, userdata: *mut c_void, data: *const u8, len: usize) {
    // SAFETY: userdata is the engine's boxed reply buffer, which outlives the terminal; libghostty calls this only
    // inside `ghostty_terminal_vt_write` on the engine's thread, with `data` valid for `len` bytes.
    let (replies, data) = unsafe { (&mut *userdata.cast::<Vec<u8>>(), std::slice::from_raw_parts(data, len)) };
    if replies.len() + data.len() <= MAX_REPLIES {
        replies.extend_from_slice(data);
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

/// One row: its flags, and its cells as runs; blank default cells at the end are left out.
///
/// # Safety
/// `iter` is a live row iterator on a row; `cells` a live row cells handle.
unsafe fn read_line(iter: Rows, cells: Cells, line: &mut Line) {
    let (mut c, mut row, mut wrap, mut prompt) = (cells, 0u64, false, 0i32);
    // SAFETY: the out pointers have the types the keys document.
    unsafe {
        ghostty_render_state_row_get(iter, ROW_CELLS, (&raw mut c).cast());
        ghostty_render_state_row_get(iter, ROW_RAW, (&raw mut row).cast());
        ghostty_row_get(row, ROW_DATA_WRAP, (&raw mut wrap).cast());
        ghostty_row_get(row, ROW_DATA_SEMANTIC_PROMPT, (&raw mut prompt).cast());
    }
    let cells = c;
    line.wrap = wrap;
    line.prompt = match prompt {
        ROW_SEMANTIC_PROMPT => RowPrompt::Prompt,
        ROW_SEMANTIC_CONTINUATION => RowPrompt::Continuation,
        _ => RowPrompt::None,
    };
    let line = &mut line.runs;
    line.clear();
    let mut cps = [0u32; 32];
    while unsafe { ghostty_render_state_row_cells_next(cells) } {
        let (mut raw, mut wide, mut sem, mut gs) = (0u64, 0i32, 0i32, GStyle { fg: NONE, bg: NONE, underline: NONE, flags: 0, reserved: 0 });
        let mut buf = CodepointBuffer { ptr: cps.as_mut_ptr(), cap: cps.len(), len: 0 };
        // SAFETY: the out pointers have the types the keys document; `buf` points at `cps`.
        unsafe {
            ghostty_render_state_row_cells_get(cells, CELL_RAW, (&raw mut raw).cast());
            ghostty_cell_get(raw, CELL_DATA_WIDE, (&raw mut wide).cast());
            ghostty_cell_get(raw, CELL_DATA_SEMANTIC, (&raw mut sem).cast());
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
        let semantic = match sem {
            CELL_SEMANTIC_INPUT => Semantic::Input,
            CELL_SEMANTIC_PROMPT => Semantic::Prompt,
            _ => Semantic::Output,
        };
        let mergeable = matches!(kind, RunKind::Narrow | RunKind::Wide);
        let run = match line.last_mut() {
            Some(r) if mergeable && r.kind == kind && r.style == style && r.semantic == semantic => r,
            _ => {
                line.push(Run { style, kind, semantic, text: String::new() });
                line.last_mut().expect("pushed")
            }
        };
        if n == 0 {
            run.text.push(' ');
        }
        run.text.extend(cps[..n].iter().map(|&c| char::from_u32(c).unwrap_or(char::REPLACEMENT_CHARACTER)));
    }
    while let Some(last) = line.last_mut() {
        if last.style != Style::default() || last.kind != RunKind::Narrow || last.semantic != Semantic::Output {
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
        fn ghostty_formatter_terminal_new(alloc: *const c_void, out: *mut *mut c_void, t: Terminal) -> i32;
        fn ghostty_formatter_set(f: *mut c_void, opt: i32, value: *const c_void) -> i32;
        fn ghostty_formatter_format_alloc(
            f: *mut c_void,
            alloc: *const c_void,
            out: *mut *mut u8,
            len: *mut usize,
        ) -> i32;
        fn ghostty_formatter_free(f: *mut c_void);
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
        e.snapshot().1.expect("the terminal encodes")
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
        let whole = Engine::start(&[], size(80, 24), &all, [], 0, || false).unwrap();
        let head = Engine::start(&[], size(80, 24), &all[..cut], [], 0, || false).unwrap();
        let caught_up = Engine::start(&snapshot(&head), size(80, 24), &all[cut..], [], 0, || false).unwrap();
        assert_eq!(screen(&caught_up), screen(&whole));
        assert_ne!(screen(&head), screen(&whole), "the tail must change the screen");
    }

    /// Styles, wide cells and a cluster read as runs; blank default cells at the end are left out.
    #[test]
    fn rows_carry_soft_wraps_and_shell_marks() {
        let out = "\x1b]133;A\x07$ \x1b]133;B\x07ls\x1b]133;C\x07\r\n0123456789abc\r\nend";
        let mut e = Engine::start(&[], size(10, 4), out.as_bytes(), [], 0, || false).unwrap();
        let s = e.screen().clone();
        let parts = |l: &Line| l.runs.iter().map(|r| (r.semantic, r.text.clone())).collect::<Vec<_>>();
        assert_eq!(s.lines[0].prompt, RowPrompt::Prompt);
        assert_eq!(parts(&s.lines[0]), [(Semantic::Prompt, "$ ".into()), (Semantic::Input, "ls".into())]);
        assert_eq!((s.lines[1].wrap, s.lines[1].prompt), (true, RowPrompt::None));
        assert_eq!(parts(&s.lines[1]), [(Semantic::Output, "0123456789".into())]);
        assert_eq!((s.lines[2].wrap, parts(&s.lines[2])), (false, vec![(Semantic::Output, "abc".into())]));
        assert!(!s.lines[3].wrap);
    }

    #[test]
    fn a_row_reads_as_styled_runs() {
        let mut e = Engine::start(&[], size(20, 3), "hi\x1b[1;31mred\x1b[0m 漢e\u{301}".as_bytes(), [], 0, || false).unwrap();
        let s = e.screen().clone();
        let red = Style { fg: Color::Palette(1), flags: crate::frame::flag::BOLD, ..Style::default() };
        let run = |style, kind, text: &str| Run { style, kind, semantic: Semantic::Output, text: text.into() };
        assert_eq!(
            s.lines[0].runs,
            vec![
                run(Style::default(), RunKind::Narrow, "hi"),
                run(red, RunKind::Narrow, "red"),
                run(Style::default(), RunKind::Narrow, " "),
                run(Style::default(), RunKind::Wide, "漢"),
                run(Style::default(), RunKind::Cluster, "e\u{301}"),
            ]
        );
        assert_eq!((s.cols, s.rows, s.lines.len()), (20, 3, 3));
        assert_eq!(s.lines[1], Line::default());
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
            let mut kept = Engine::start(&[], sz, &[], [], 0, || false).unwrap();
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
                let mut fresh = Engine::start(&[], size(12, 6), &all, sizes.iter().copied(), 0, || false).unwrap();
                assert_eq!(kept.screen(), fresh.screen(), "seed {seed} step {step}");
            }
        }
    }

    /// A snapshot that does not decode leaves the tail alone on a fresh terminal.
    #[test]
    fn a_bad_snapshot_shows_the_tail() {
        let tail = b"after\r\n";
        let bad = Engine::start(b"not a snapshot", size(40, 10), tail, [], 0, || false).unwrap();
        let fresh = Engine::start(&[], size(40, 10), tail, [], 0, || false).unwrap();
        assert_eq!(screen(&bad), screen(&fresh));
    }

    /// A full frame of a busy 80x40 screen (colored runs, wide cells): budget 12 KB.
    #[test]
    #[ignore = "measure: cargo test --release -- --ignored --nocapture full_frame"]
    fn full_frame_size_of_a_busy_80x40_screen() {
        let mut e = Engine::start(&[], size(80, 40), &output(200), [], 0, || false).unwrap();
        let frame = e.screen().diff(None, 1);
        let bytes = crate::proto::HolderMsg::Frame { id: 1, frame }.encode();
        println!("full frame 80x40: {} bytes", bytes.len());
    }

    /// Catch-up of a 4 MiB tail (the default snapshot_at): budget 50 ms in a release build. Also times the snapshot
    /// of the caught-up terminal.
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
                drop(Engine::start(&[], size(200, 60), &tail, [], 0, || false).unwrap());
                t.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!("catch-up 4 MiB: median {:.1} ms, max {:.1} ms", times[10], times[19]);
        // A windowless session's snapshot runs on the worker after each snapshot_at of output.
        let e = Engine::start(&[], size(200, 60), &tail, [], 0, || false).unwrap();
        let mut times: Vec<f64> = (0..20)
            .map(|_| {
                let t = Instant::now();
                let blob = e.snapshot().1.unwrap();
                assert!(!blob.is_empty());
                t.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        let len = e.snapshot().1.unwrap().len();
        println!("snapshot after 4 MiB ({len} bytes): median {:.1} ms, max {:.1} ms", times[10], times[19]);
    }
}

#[cfg(test)]
mod input_tests {
    use super::*;

    fn engine(cols: u16, rows: u16, output: &[u8]) -> Engine {
        let size = WinSize { cols, rows, xpixel: cols * 10, ypixel: rows * 20 };
        Engine::start(&[], size, output, [], 0, || false).unwrap()
    }

    fn bytes(b: &[u8]) -> Encoded {
        Encoded::Bytes(b.to_vec())
    }

    fn key(key: u16, text: &str) -> KeyEvent {
        KeyEvent { key, mods: 0, action: 1, text: text.into() }
    }

    const ARROW_UP: u16 = 78;
    const KEY_B: u16 = 21;

    #[test]
    fn keys_follow_the_programs_modes() {
        assert_eq!(engine(80, 24, b"").key(&key(ARROW_UP, "")), bytes(b"\x1b[A"));
        assert_eq!(engine(80, 24, b"\x1b[?1h").key(&key(ARROW_UP, "")), bytes(b"\x1bOA"));
        assert_eq!(engine(80, 24, b"").key(&key(KEY_B, "b")), bytes(b"b"));
        assert_eq!(engine(80, 24, b"").key(&KeyEvent { key: KEY_MAX + 1, ..key(KEY_B, "b") }), Encoded::Failed);
        assert_eq!(engine(80, 24, b"").key(&KeyEvent { action: 3, ..key(KEY_B, "b") }), Encoded::Failed);
    }

    #[test]
    fn paste_brackets_when_asked_and_refuses_unsafe_text() {
        assert_eq!(engine(80, 24, b"").paste(b"hi", false), bytes(b"hi"));
        assert_eq!(engine(80, 24, b"\x1b[?2004h").paste(b"hi", false), bytes(b"\x1b[200~hi\x1b[201~"));
        assert_eq!(engine(80, 24, b"").paste(b"a\nb", false), Encoded::Unsafe);
        assert_eq!(engine(80, 24, b"").paste(b"a\nb", true), bytes(b"a\rb"));
        let end = b"x\x1b[201~rm -rf ~\n";
        let Encoded::Bytes(sent) = engine(80, 24, b"\x1b[?2004h").paste(end, true) else { panic!("not sent") };
        assert_eq!(sent.windows(6).filter(|w| w == b"\x1b[201~").count(), 1, "the text ended the paste early");
    }

    #[test]
    fn mouse_goes_out_only_while_tracked_at_its_cell() {
        let press = MouseEvent { action: 0, button: 1, mods: 0, x: 2.5, y: 3.2 };
        let sgr = b"\x1b[?1000h\x1b[?1006h";
        assert_eq!(engine(80, 24, b"").mouse(&press), bytes(b""));
        assert_eq!(engine(80, 24, sgr).mouse(&press), bytes(b"\x1b[<0;3;4M"));
        assert_eq!(engine(80, 24, sgr).mouse(&MouseEvent { x: f32::NAN, ..press }), Encoded::Failed);
        let far = MouseEvent { action: 1, x: 3e38, y: -3e38, ..press };
        assert_eq!(engine(80, 24, sgr).mouse(&far), bytes(b"\x1b[<0;80;1m"), "a far position lands on the grid's edge");
        let mut any = engine(80, 24, b"\x1b[?1003h\x1b[?1006h");
        let motion = |x| MouseEvent { action: 2, button: 0, mods: 0, x, y: 0.5 };
        assert_ne!(any.mouse(&motion(2.1)), bytes(b""));
        assert_eq!(any.mouse(&motion(2.6)), bytes(b""), "a second motion in the same cell was reported");
    }

    #[test]
    fn history_pages_through_the_scrollback_and_leaves_the_screen_alone() {
        let out: Vec<u8> = (0..100).flat_map(|i| format!("line {i}\r\n").into_bytes()).collect();
        let mut e = engine(20, 10, &out);
        let before = e.screen().clone();
        let text = |l: &Line| l.runs.iter().map(|r| r.text.as_str()).collect::<String>();
        let (total, lines) = e.history(0, 25);
        assert_eq!(total, 91, "100 lines and the empty last row on a 10-row screen");
        assert_eq!(lines.iter().map(text).collect::<Vec<_>>(), (0..25).map(|i| format!("line {i}")).collect::<Vec<_>>());
        let (_, tail) = e.history(85, 50);
        assert_eq!(tail.iter().map(text).collect::<Vec<_>>(), (85..91).map(|i| format!("line {i}")).collect::<Vec<_>>());
        assert_eq!(e.history(91, 5).1, Vec::<Line>::new());
        assert_eq!(e.screen(), &before, "reading history changed the screen");
        e.write(b"after\r\n");
        assert!(e.screen().lines.iter().any(|l| text(l) == "after"), "the screen stopped following output");
    }
}

#[cfg(test)]
mod anchor_tests {
    use super::*;

    fn engine(tail: &str, at: u64) -> Engine {
        Engine::start(&[], WinSize { cols: 20, rows: 4, ..WinSize::default() }, tail.as_bytes(), [], at, || false).unwrap()
    }

    fn commands(e: &mut Engine) -> Vec<Option<u64>> {
        e.screen().lines.iter().map(|l| l.command).collect()
    }

    /// Each prompt names its row by the stream offset of its A byte, also when the shell sends C after the newline
    /// (as bash, zsh and fish do); the name follows the row into the scrollback and is gone from the alternate screen.
    #[test]
    fn prompts_name_their_rows() {
        let out = "\x1b]133;A\x07$ false\r\n\x1b]133;C\x07\x1b]133;D;1\x07\x1b]133;A\x07$ ";
        let a = |n: usize| out.match_indices("133;A").nth(n).unwrap().0 as u64 + 4;
        assert_eq!(&out[a(0) as usize..=a(0) as usize], "A");
        let mut e = engine(out, 1000);
        assert_eq!(commands(&mut e), [Some(1000 + a(0)), Some(1000 + a(1)), None, None]);
        e.write(b"\r\n1\r\n2\r\n3");
        assert_eq!(commands(&mut e), [Some(1000 + a(1)), None, None, None]);
        let (total, lines) = e.history(0, 10);
        assert_eq!(total, 1);
        assert_eq!(lines.iter().map(|l| l.command).collect::<Vec<_>>(), [Some(1000 + a(0))]);
        // A prompt inside the alternate screen anchors nothing there or after.
        e.write(b"\x1b[?1049h\x1b]133;A\x07");
        assert_eq!(commands(&mut e), [None; 4]);
        e.write(b"\x1b[?1049l");
        assert_eq!(commands(&mut e), [Some(1000 + a(1)), None, None, None]);
    }

    /// A prompt repainted on its row replaces the row's name, so the newest prompt offset (the one a command takes)
    /// names it.
    #[test]
    fn a_repainted_prompt_names_its_row_once() {
        let out = "\x1b]133;A\x07$ \r\x1b]133;A\x07$ ";
        let mut e = engine(out, 0);
        assert_eq!(commands(&mut e)[0], Some(out.rfind("133;A").unwrap() as u64 + 4));
        assert_eq!(e.anchors.len(), 1);
    }

    /// A prompt mark cut across two writes anchors the row as one write does.
    #[test]
    fn a_cut_prompt_mark_names_the_same_row() {
        let out = "x\r\n\x1b]133;A\x07$ \r\n";
        let whole = commands(&mut engine(out, 0));
        for cut in 1..out.len() {
            let mut e = engine(&out[..cut], 0);
            e.write(&out.as_bytes()[cut..]);
            assert_eq!(commands(&mut e), whole, "cut at {cut}");
        }
        assert_eq!(whole[1], Some(out.find("133;A").unwrap() as u64 + 4));
    }
}
