//! Marks in a session's output stream: OSC 133 shell marks, OSC 7501 status reports and full resets. The holder
//! reads them for the session table; the screen engine reads them to anchor command rows.

use crate::proto::LastCommand;
use crate::status::{self, Terminator};

/// A mark in the output stream.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Mark {
    /// OSC 133: C starts a command, D[;code] ends it.
    Command(LastCommand),
    /// OSC 133 A: a new shell prompt.
    Prompt,
    /// RIS (ESC c): a full reset.
    Reset,
    /// OSC 7501, with the terminator a query reply must repeat.
    Status(status::Report, Terminator),
}

/// Finds the shell's OSC 133 marks, OSC 7501 status reports and full resets in the output stream. An OSC body
/// follows the VT rules: BEL or ESC ends it, CAN or SUB drops it, other C0 bytes are left out.
#[derive(Default)]
pub struct MarkParser {
    state: MarkState,
}

#[derive(Default)]
enum MarkState {
    #[default]
    Idle,
    /// `n` bytes of `seq` matched.
    Prefix { seq: &'static [u8], n: usize },
    Kind,
    Code {
        sep: bool,
        value: Option<i32>,
    },
    /// An OSC 7501 body up to its end.
    Status(Vec<u8>),
    /// An OSC 7501 body over `status::MAX_BODY`, discarded up to its end.
    StatusSkip,
}

const MARK: &[u8] = b"\x1b]133;";
const STATUS: &[u8] = b"\x1b]7501;";
const RESET: &[u8] = b"\x1bc";
const PREFIXES: [&[u8]; 3] = [MARK, STATUS, RESET];

impl MarkParser {
    /// Calls `on_mark` for each mark in `bytes`, in order, with the index of the byte that completes it.
    pub fn feed(&mut self, bytes: &[u8], mut on_mark: impl FnMut(usize, Mark)) {
        let mut i = 0;
        while i < bytes.len() {
            match &mut self.state {
                MarkState::Idle => match bytes[i..].iter().position(|&b| b == 0x1b) {
                    Some(p) => i += p,
                    None => break,
                },
                MarkState::Status(body) => {
                    let end = bytes[i..].iter().position(|&b| b < 0x20);
                    let take = &bytes[i..i + end.unwrap_or(bytes.len() - i)];
                    if body.len() + take.len() > status::MAX_BODY {
                        self.state = MarkState::StatusSkip;
                        continue;
                    }
                    body.extend_from_slice(take);
                    let Some(end) = end else { break };
                    i += end + 1;
                    let term = match bytes[i - 1] {
                        0x07 => Terminator::Bel,
                        0x1b => Terminator::St,
                        0x18 | 0x1a => {
                            self.state = MarkState::Idle;
                            continue;
                        }
                        _ => continue,
                    };
                    if let Some(report) = status::parse(body) {
                        on_mark(i - 1, Mark::Status(report, term));
                    }
                    self.state = Self::after_osc(term);
                    continue;
                }
                MarkState::StatusSkip => {
                    let Some(end) = bytes[i..].iter().position(|&b| matches!(b, 0x07 | 0x1b | 0x18 | 0x1a)) else {
                        break;
                    };
                    i += end + 1;
                    self.state = match bytes[i - 1] {
                        0x07 => Self::after_osc(Terminator::Bel),
                        0x1b => Self::after_osc(Terminator::St),
                        _ => MarkState::Idle,
                    };
                    continue;
                }
                _ => {}
            }
            let b = bytes[i];
            self.state = match std::mem::take(&mut self.state) {
                MarkState::Idle => MarkState::Prefix { seq: MARK, n: 1 },
                MarkState::Prefix { seq, n } => match PREFIXES.iter().find(|p| p.len() > n && p[..n] == seq[..n] && p[n] == b) {
                    Some(&p) if n + 1 == p.len() && p == MARK => MarkState::Kind,
                    Some(&p) if n + 1 == p.len() && p == STATUS => MarkState::Status(Vec::new()),
                    Some(&p) if n + 1 == p.len() => {
                        on_mark(i, Mark::Reset);
                        MarkState::Idle
                    }
                    Some(&p) => MarkState::Prefix { seq: p, n: n + 1 },
                    // An ESC that breaks one mark can start the next.
                    None if b == 0x1b => MarkState::Prefix { seq: MARK, n: 1 },
                    None => MarkState::Idle,
                },
                MarkState::Kind => match b {
                    b'A' => {
                        on_mark(i, Mark::Prompt);
                        MarkState::Idle
                    }
                    b'C' => {
                        on_mark(i, Mark::Command(LastCommand::Running));
                        MarkState::Idle
                    }
                    b'D' => MarkState::Code {
                        sep: false,
                        value: None,
                    },
                    _ => MarkState::Idle,
                },
                MarkState::Code { sep: false, value } if b == b';' => {
                    MarkState::Code { sep: true, value }
                }
                MarkState::Code { sep: true, value } if b.is_ascii_digit() => MarkState::Code {
                    sep: true,
                    value: Some(
                        value
                            .unwrap_or(0)
                            .saturating_mul(10)
                            .saturating_add(i32::from(b - b'0')),
                    ),
                },
                MarkState::Code { value, .. } => {
                    on_mark(i, Mark::Command(LastCommand::Done(value.unwrap_or(0))));
                    if b == 0x1b {
                        MarkState::Prefix { seq: MARK, n: 1 }
                    } else {
                        MarkState::Idle
                    }
                }
                MarkState::Status(_) | MarkState::StatusSkip => unreachable!("handled above"),
            };
            i += 1;
        }
    }

    /// The ESC that ends an OSC body may start the next sequence; it is the first byte of ST.
    fn after_osc(term: Terminator) -> MarkState {
        match term {
            Terminator::Bel => MarkState::Idle,
            Terminator::St => MarkState::Prefix { seq: MARK, n: 1 },
        }
    }
}
