//! What a certificate's signature says, checked by GnuTLS (src/cms.cpp).

use std::ffi::{CStr, c_char};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum State {
    #[default]
    Sound = 0,
    /// It is a signature of other bytes.
    Broken = 1,
    Unreadable = 2,
    /// Made in a way that is not safe any more: it says nothing either way.
    Outdated = 3,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Trust {
    /// Nobody known vouches for the name.
    #[default]
    None = 0,
    Vouched = 1,
    /// The certificate vouches for itself: someone made it on their own.
    Own = 2,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Signer {
    pub state: State,
    pub trust: Trust,
    /// The certificate was in force when it was used.
    pub valid: bool,
    /// The time comes from a time service that someone known vouches for.
    pub stamped: bool,
    /// Seconds since 1970; 0 for unknown.
    pub made: i64,
    pub until: i64,
    /// SHA-256 of the certificate.
    pub print: [u8; 32],
    pub name: String,
    pub company: String,
    pub issuer: String,
}

#[repr(C)]
struct Raw {
    state: u32,
    trust: u32,
    valid: u32,
    stamped: u32,
    made: i64,
    until: i64,
    print: [u8; 32],
    name: [c_char; 256],
    company: [c_char; 256],
    issuer: [c_char; 256],
}

#[allow(unsafe_code)]
unsafe extern "C" {
    fn andromeda_cms_check(
        data: *const u8, length: usize, signature: *const u8, signature_length: usize, roots: *const u8, roots_length: usize,
        claimed: i64, out: *mut Raw,
    );
}

/// Whether `signature` (CMS, DER) is one of `data`, and by whom; `roots`: the certificates, PEM, that vouch for others.
/// `claimed`: when the file says it was made, for a signature that does not say it itself.
#[must_use]
#[allow(unsafe_code)]
pub fn check(data: &[u8], signature: &[u8], roots: &[u8], claimed: i64) -> Signer {
    // SAFETY: every byte of `Raw` may be zero.
    let mut raw: Raw = unsafe { std::mem::zeroed() };
    // SAFETY: the slices outlive the call, which writes only `raw`, catches every C++ exception and ends each text.
    unsafe {
        andromeda_cms_check(data.as_ptr(), data.len(), signature.as_ptr(), signature.len(), roots.as_ptr(), roots.len(), claimed, &raw mut raw);
    }
    // Control letters could make a name look like another line of the window.
    let text = |from: &[c_char; 256]| {
        // SAFETY: the call ended the text inside the array.
        let text = unsafe { CStr::from_ptr(from.as_ptr()) }.to_string_lossy();
        text.chars().filter(|c| !c.is_control() && !matches!(c, '\u{200e}' | '\u{200f}' | '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}')).collect::<String>().trim().to_owned()
    };
    Signer {
        state: match raw.state {
            0 => State::Sound,
            1 => State::Broken,
            3 => State::Outdated,
            _ => State::Unreadable,
        },
        trust: match raw.trust {
            1 => Trust::Vouched,
            2 => Trust::Own,
            _ => Trust::None,
        },
        valid: raw.valid != 0,
        stamped: raw.stamped != 0,
        made: raw.made,
        until: raw.until,
        print: raw.print,
        name: text(&raw.name),
        company: text(&raw.company),
        issuer: text(&raw.issuer),
    }
}
