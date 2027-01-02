#![deny(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::unimplemented, clippy::todo, clippy::unreachable)]
#![forbid(unsafe_code)]

//! The parts of a MIME message, read: what a web page saved as one file (MHT) is made of.
//!
//! [`parse()`] turns the bytes into a [`Message`]: a tree of [`Part`]s, each with its header fields, its content type and
//! parameters, and its body with the transfer encoding undone. [`Resources`] finds the part a page names.
//!
//! Input is hostile. Nothing here fails or panics on any bytes: what can't be read is skipped, sizes, counts and nesting are
//! capped ([`Limits`]), and the work is linear in the input. The library this came from also writes messages and reads
//! addresses, dates and mail boxes; none of that is here.

pub mod base64;
pub mod charset;
pub mod transfer;

mod header;
mod part;
mod related;
mod words;

pub use header::{Field, Headers, MAX_PARAMS, Params, clean, is_field_name, parse_params, split_headers, write_field};
pub use part::{Body, Message, Part, parse, parse_entity, split_multipart};
pub use related::{Resources, resolve_location, start_part};
pub use words::{WORD_BYTES, decode_words, encode_b, encode_words, is_plain};

/// How much of a message is read. Whatever a limit leaves out is skipped, never an error, and
/// [`Message::truncated`] says that something was.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Limits {
    /// Most bytes of input looked at; what lies past them is not read.
    pub max_input: usize,
    /// Most header fields kept from one header block; the rest are read past.
    pub max_header_fields: usize,
    /// Longest header value kept, in bytes; continuation lines past it are dropped.
    pub max_header_value: usize,
    /// Most header bytes kept from one header block in all (names and values together).
    pub max_header_block: usize,
    /// Deepest nesting of multiparts that is opened; a multipart deeper than this has no parts.
    /// Never more than [`Limits::HARD_MAX_DEPTH`], whatever is asked for.
    pub max_depth: usize,
    /// Most MIME parts read from one message, multiparts themselves included.
    pub max_parts: usize,
    /// Most bytes of decoded part bodies kept from one message in all; a part that would pass
    /// it has an empty body.
    pub max_decoded: usize,
    /// Header fields (names, any letter case) that are kept past `max_header_fields` and
    /// `max_header_block`, so that a sender's padding can't push them out: at most
    /// `max_reserved_each` of each, each value cut at `max_reserved_value` bytes with a `…`
    /// after it when it was longer.
    pub reserved_fields: &'static [&'static str],
    /// See `reserved_fields`.
    pub max_reserved_each: usize,
    /// See `reserved_fields`.
    pub max_reserved_value: usize,
}

impl Limits {
    /// The deepest nesting any [`Limits`] can ask for: the reader recurses once per level.
    pub const HARD_MAX_DEPTH: usize = 100;

    /// What [`Limits::default`] gives.
    pub const DEFAULT: Limits = Limits {
        max_input: 1 << 30,
        max_header_fields: 2000,
        max_header_value: 256 * 1024,
        max_header_block: 4 * 1024 * 1024,
        max_depth: 20,
        max_parts: 1000,
        max_decoded: 1 << 30,
        reserved_fields: &[],
        max_reserved_each: 4,
        max_reserved_value: 64,
    };
}

impl Default for Limits {
    fn default() -> Self {
        Self::DEFAULT
    }
}
