//! A viewer's screen and the frames that move it (Mosh-style state sync): a frame holds the rows that differ from
//! the screen the viewer last acknowledged, so a slow viewer gets fewer, newer frames and never a backlog.

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Color {
    #[default]
    Default,
    Palette(u8),
    Rgb(u8, u8, u8),
}

/// Bits of `Style::flags`.
pub mod flag {
    pub const BOLD: u16 = 1;
    pub const ITALIC: u16 = 1 << 1;
    pub const FAINT: u16 = 1 << 2;
    pub const BLINK: u16 = 1 << 3;
    pub const INVERSE: u16 = 1 << 4;
    pub const INVISIBLE: u16 = 1 << 5;
    pub const STRIKETHROUGH: u16 = 1 << 6;
    pub const OVERLINE: u16 = 1 << 7;
    /// Underline style 0 (none) to 5 (dashed) in bits 8-10.
    pub const UNDERLINE_SHIFT: u16 = 8;
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Style {
    pub fg: Color,
    pub bg: Color,
    pub underline: Color,
    pub flags: u16,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RunKind {
    /// One cell per codepoint.
    Narrow,
    /// Two cells per codepoint.
    Wide,
    /// The whole text is one grapheme in one cell.
    Cluster,
    /// The whole text is one grapheme in two cells.
    WideCluster,
}

/// Cells in a row that share a style. A row's runs cover its cells from column 0; cells after the last run are blank
/// in the default style.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Run {
    pub style: Style,
    pub kind: RunKind,
    pub semantic: Semantic,
    pub text: String,
}

/// What OSC 133 marks a cell as.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Semantic {
    #[default]
    Output,
    /// Typed by the user at a prompt.
    Input,
    Prompt,
}

/// What OSC 133 marks a row as.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum RowPrompt {
    #[default]
    None,
    /// The first row of a prompt.
    Prompt,
    /// A later row of a multi-row prompt.
    Continuation,
}

/// One row: its runs from column 0, and whether its text goes on in the next row (a soft wrap, so a reader at
/// another width joins the two).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Line {
    pub wrap: bool,
    pub prompt: RowPrompt,
    pub runs: Vec<Run>,
    /// The stream offset of the OSC 133 A of the prompt on this row (`CommandEntry::prompt`); the newest on a row.
    pub command: Option<u64>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Cursor {
    pub x: u16,
    pub y: u16,
    pub visible: bool,
    /// 0 bar, 1 block, 2 underline, 3 hollow block.
    pub shape: u8,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Screen {
    pub cols: u16,
    pub rows: u16,
    pub cursor: Cursor,
    pub title: String,
    pub alt: bool,
    /// Exactly `rows` lines.
    pub lines: Vec<Line>,
}

/// `base` 0: the frame holds every row and applies to any screen.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    pub seq: u64,
    pub base: u64,
    pub cols: u16,
    pub rows: u16,
    pub cursor: Cursor,
    pub title: String,
    pub alt: bool,
    pub lines: Vec<(u16, Line)>,
}

impl Screen {
    /// The frame `seq` that turns `base` (the screen of frame `base_seq`) into this screen; a missing base or another
    /// size gives a full frame.
    pub fn diff(&self, base: Option<(u64, &Screen)>, seq: u64) -> Frame {
        let base = base.filter(|(_, b)| b.cols == self.cols && b.rows == self.rows);
        let lines = self
            .lines
            .iter()
            .enumerate()
            .filter(|(y, line)| base.is_none_or(|(_, b)| b.lines[*y] != **line))
            .map(|(y, line)| (y as u16, line.clone()))
            .collect();
        Frame {
            seq,
            base: base.map_or(0, |(s, _)| s),
            cols: self.cols,
            rows: self.rows,
            cursor: self.cursor,
            title: self.title.clone(),
            alt: self.alt,
            lines,
        }
    }

    /// The viewer side: false (and no change) when the frame needs a base this screen is not.
    pub fn apply(&mut self, frame: &Frame, applied: u64) -> bool {
        if frame.base != 0 && frame.base != applied {
            return false;
        }
        if frame.base == 0 || frame.cols != self.cols || frame.rows != self.rows {
            self.lines = vec![Line::default(); usize::from(frame.rows)];
        }
        self.cols = frame.cols;
        self.rows = frame.rows;
        self.cursor = frame.cursor;
        self.title.clone_from(&frame.title);
        self.alt = frame.alt;
        for (y, line) in &frame.lines {
            if let Some(l) = self.lines.get_mut(usize::from(*y)) {
                l.clone_from(line);
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Rng(u64);
    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0
        }
        fn below(&mut self, n: u64) -> u64 {
            self.next() % n
        }
    }

    fn line(r: &mut Rng) -> Line {
        let runs = (0..r.below(3))
            .map(|_| Run {
                style: Style { fg: Color::Palette(r.below(3) as u8), ..Style::default() },
                kind: RunKind::Narrow,
                semantic: [Semantic::Output, Semantic::Input, Semantic::Prompt][r.below(3) as usize],
                text: ["a", "bc", "def"][r.below(3) as usize].to_string(),
            })
            .collect();
        let prompt = [RowPrompt::None, RowPrompt::Prompt, RowPrompt::Continuation][r.below(3) as usize];
        Line { wrap: r.below(2) == 0, prompt, runs, command: (r.below(3) == 0).then(|| r.below(4)) }
    }

    fn screen(r: &mut Rng, prev: &Screen) -> Screen {
        let resize = prev.rows == 0 || r.below(10) == 0;
        let rows = if resize { 1 + r.below(4) as u16 } else { prev.rows };
        let mut lines: Vec<Line> = if resize { (0..rows).map(|_| line(r)).collect() } else { prev.lines.clone() };
        for _ in 0..r.below(3) {
            let y = r.below(u64::from(rows)) as usize;
            lines[y] = line(r);
        }
        Screen {
            cols: 10,
            rows,
            cursor: Cursor { x: r.below(10) as u16, y: r.below(u64::from(rows)) as u16, visible: true, shape: 0 },
            title: ["", "t"][r.below(2) as usize].to_string(),
            alt: r.below(2) == 0,
            lines,
        }
    }

    /// Seeded screens, frames, acks and drops between one sender and one viewer. The sender diffs against the screen
    /// the viewer last acknowledged, one frame in flight. After each event the viewer shows the screen of the frame it
    /// last applied; a frame that was not dropped turns it into the sender's newest screen.
    #[test]
    fn a_viewer_always_shows_the_screen_of_its_last_applied_frame() {
        for seed in 1..=200u64 {
            let mut r = Rng(seed.wrapping_mul(0x9e37_79b9_7f4a_7c15));
            let mut current = Screen::default();
            let mut sent: Vec<(u64, Screen)> = Vec::new();
            let mut acked: Option<(u64, Screen)> = None;
            let mut in_flight: Option<Frame> = None;
            let mut viewer = Screen::default();
            let mut applied = 0u64;
            let mut seq = 0u64;
            for step in 0..200 {
                let ctx = format!("seed {seed} step {step}");
                match r.below(4) {
                    0 => current = screen(&mut r, &current),
                    1 if in_flight.is_none() => {
                        seq += 1;
                        let f = current.diff(acked.as_ref().map(|(s, b)| (*s, b)), seq);
                        sent.push((seq, current.clone()));
                        in_flight = Some(f);
                    }
                    2 => {
                        if let Some(f) = in_flight.take() {
                            assert!(viewer.apply(&f, applied), "{ctx}: frame on the wrong base");
                            applied = f.seq;
                            acked = sent.iter().find(|(s, _)| *s == f.seq).cloned();
                            assert_eq!(&viewer, &acked.as_ref().unwrap().1, "{ctx}");
                        }
                    }
                    // A lost frame or a reconnect: the next frame goes out full.
                    3 if in_flight.take().is_some() || r.below(4) == 0 => acked = None,
                    _ => {}
                }
                if applied != 0 {
                    let want = &sent.iter().find(|(s, _)| *s == applied).unwrap().1;
                    assert_eq!(&viewer, want, "{ctx}: viewer left its applied screen");
                }
            }
        }
    }
}
