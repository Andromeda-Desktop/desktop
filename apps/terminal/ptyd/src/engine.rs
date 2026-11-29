//! A session's screen state for viewers: libghostty-vt 1.0.1 (the pin of tools/build-libghostty.sh), linked
//! statically. It answers no queries: the window does that on the pty.
#![allow(unsafe_code)]

use std::ffi::c_void;
use std::ptr::{NonNull, null, null_mut};

use crate::proto::WinSize;

#[repr(C)]
struct TerminalImpl {
    _p: [u8; 0],
}
#[repr(C)]
struct DecoderImpl {
    _p: [u8; 0],
}
type Terminal = *mut TerminalImpl;
type Decoder = *mut DecoderImpl;

const SUCCESS: i32 = 0;
const OPT_KITTY_IMAGE_STORAGE_LIMIT: i32 = 16;
const OPT_SCROLLBACK_MAX_BYTES: i32 = 28;
const OPT_CONTINUATION_MAX_BYTES: i32 = 32;
const DECODER_OPT_MAX_CONTINUATION_BYTES: i32 = 1;
const DECODER_OPT_RETAIN_CONTINUATION: i32 = 2;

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
}

/// As libdesk-term's PtySession: the phone pages through the same history the window keeps.
const SCROLLBACK_BYTES: usize = 10_000_000;
const CONTINUATION_BYTES: usize = 1 << 20;

pub struct Engine {
    term: NonNull<TerminalImpl>,
    size: WinSize,
}

impl Engine {
    /// The screen after `snapshot` then `tail`, at `size`. A snapshot that does not decode (another terminal
    /// build) leaves the tail alone on a fresh terminal, as the window does. None only when libghostty cannot
    /// allocate a terminal.
    pub fn start(snapshot: &[u8], tail: &[u8], size: WinSize) -> Option<Self> {
        let size = WinSize { cols: size.cols.max(1), rows: size.rows.max(1), ..size };
        let term = NonNull::new(decode(snapshot)).or_else(|| {
            let mut t = null_mut();
            // SAFETY: `t` is a valid out pointer; cols and rows are non-zero.
            let ok = unsafe { ghostty_terminal_new(null(), &mut t, size.cols, size.rows) } == SUCCESS;
            if ok { NonNull::new(t) } else { None }
        })?;
        let mut engine = Self { term, size };
        engine.apply_size(size);
        engine.configure();
        engine.write(tail);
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
        let whole = Engine::start(&[], &all, size(80, 24)).unwrap();
        let head = Engine::start(&[], &all[..cut], size(80, 24)).unwrap();
        let caught_up = Engine::start(&snapshot(&head), &all[cut..], size(80, 24)).unwrap();
        assert_eq!(screen(&caught_up), screen(&whole));
        assert_ne!(screen(&head), screen(&whole), "the tail must change the screen");
    }

    /// A snapshot that does not decode leaves the tail alone on a fresh terminal.
    #[test]
    fn a_bad_snapshot_shows_the_tail() {
        let tail = b"after\r\n";
        let bad = Engine::start(b"not a snapshot", tail, size(40, 10)).unwrap();
        let fresh = Engine::start(&[], tail, size(40, 10)).unwrap();
        assert_eq!(screen(&bad), screen(&fresh));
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
                drop(Engine::start(&[], &tail, size(200, 60)).unwrap());
                t.elapsed().as_secs_f64() * 1e3
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!("catch-up 4 MiB: median {:.1} ms, max {:.1} ms", times[10], times[19]);
    }
}
