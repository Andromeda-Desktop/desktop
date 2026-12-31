//! The few libqpdf calls the engine needs: it reads objects of a file, damaged and encrypted ones too, and writes a
//! whole new file from it. Everything else works on the engine's own objects ([`crate::object`]).

use crate::object::{Id, Obj, Parser};
use std::ffi::{CStr, CString, c_char, c_int, c_uchar, c_uint, c_ulonglong};
use std::ptr;
use std::sync::Once;

type Data = *mut std::ffi::c_void;
type Handle = c_uint;

#[allow(unsafe_code)]
unsafe extern "C" {
    fn qpdf_init() -> Data;
    fn qpdf_cleanup(q: *mut Data);
    fn qpdf_silence_errors(q: Data);
    fn qpdf_set_suppress_warnings(q: Data, on: c_int);
    fn qpdf_more_warnings(q: Data) -> c_int;
    fn qpdf_next_warning(q: Data) -> Data;
    fn qpdf_has_error(q: Data) -> c_int;
    fn qpdf_get_error(q: Data) -> Data;
    fn qpdf_get_error_code(q: Data, e: Data) -> c_int;
    fn qpdf_get_error_message_detail(q: Data, e: Data) -> *const c_char;
    fn qpdf_read_memory(q: Data, name: *const c_char, data: *const c_char, len: c_ulonglong, password: *const c_char) -> c_int;
    fn qpdf_is_encrypted(q: Data) -> c_int;
    fn qpdf_get_trailer(q: Data) -> Handle;
    fn qpdf_get_object_by_id(q: Data, id: c_int, generation: c_int) -> Handle;
    fn qpdf_oh_release(q: Data, h: Handle);
    fn qpdf_oh_is_stream(q: Data, h: Handle) -> c_int;
    fn qpdf_oh_get_dict(q: Data, h: Handle) -> Handle;
    fn qpdf_oh_unparse_resolved(q: Data, h: Handle) -> *const c_char;
    fn qpdf_get_last_string_length(q: Data) -> usize;
    fn qpdf_oh_get_stream_data(q: Data, h: Handle, level: c_int, filtered: *mut c_int, data: *mut *mut c_uchar, len: *mut usize) -> c_int;
    fn qpdf_oh_free_buffer(data: *mut *mut c_uchar);
    fn andromeda_pdf_limit(bytes: c_ulonglong);
    fn andromeda_pdf_write(
        document: Data, locked: Data, password: *const c_char, pack: c_int, repack: c_int, out: *mut *mut c_uchar,
        length: *mut usize, error: *mut *mut c_char,
    );
}

static LIMIT: Once = Once::new();

const ERRORS: c_int = 1 << 1;
const E_PASSWORD: c_int = 4;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Decode {
    /// The bytes as the file has them.
    None = 0,
    /// Flate, LZW, ASCII85 and ASCIIHex undone; pictures keep their own coding.
    General = 1,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// The password is missing or wrong.
    Password,
    /// What libqpdf says.
    Broken(String),
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Password => f.write_str("a password is needed"),
            Self::Broken(what) => f.write_str(what),
        }
    }
}

impl std::error::Error for Error {}

/// How [`Qpdf::write`] makes the new file.
#[derive(Clone, Debug, Default)]
pub struct Write<'a> {
    /// Small objects packed together, and general codings redone: smaller, and only for readers of PDF 1.5 and later.
    pub pack: bool,
    pub protect: Protect<'a>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Protect<'a> {
    /// The lock the file came with, if any, with the same passwords and limits.
    #[default]
    Keep,
    Open,
    /// AES-256; this password opens the file and allows everything.
    Password(&'a str),
}

/// One file in memory.
pub struct Qpdf {
    raw: Data,
    // libqpdf reads from here until the end.
    _bytes: crate::doc::Snapshot,
}

fn broken(what: &str) -> Error {
    Error::Broken(what.to_owned())
}

impl Qpdf {
    /// Opens the file in `bytes`.
    ///
    /// # Errors
    /// [`Error::Password`], or what is wrong with the file.
    #[allow(unsafe_code)]
    pub fn open(bytes: crate::doc::Snapshot, password: &[u8]) -> Result<Self, Error> {
        let password = CString::new(password).map_err(|_| Error::Password)?;
        // SAFETY: init returns a new handle that Drop cleans up; the buffer lives as long as `Self`. The limit is set
        // once, before this process has a document.
        unsafe {
            LIMIT.call_once(|| andromeda_pdf_limit(crate::doc::MAX_INFLATED));
            let raw = qpdf_init();
            let this = Self { raw, _bytes: bytes };
            qpdf_silence_errors(raw);
            qpdf_set_suppress_warnings(raw, 1);
            let data = this._bytes.as_ref();
            let status = qpdf_read_memory(raw, c"document".as_ptr(), data.as_ptr().cast(), data.len() as c_ulonglong, password.as_ptr());
            if status & ERRORS != 0 { Err(this.error()) } else { Ok(this) }
        }
    }

    #[allow(unsafe_code)]
    fn error(&self) -> Error {
        // SAFETY: the handle is alive; the error and its text belong to it and are copied here.
        unsafe {
            if qpdf_has_error(self.raw) == 0 {
                return broken("unknown");
            }
            let e = qpdf_get_error(self.raw);
            if qpdf_get_error_code(self.raw, e) == E_PASSWORD {
                return Error::Password;
            }
            let text = qpdf_get_error_message_detail(self.raw, e);
            if text.is_null() { broken("unknown") } else { Error::Broken(CStr::from_ptr(text).to_string_lossy().into_owned()) }
        }
    }

    /// True when the file had faults that were worked around since the last call.
    #[allow(unsafe_code)]
    pub fn repaired(&self) -> bool {
        let mut any = false;
        // SAFETY: the handle is alive.
        unsafe {
            while qpdf_more_warnings(self.raw) != 0 {
                qpdf_next_warning(self.raw);
                any = true;
            }
        }
        any
    }

    #[must_use]
    #[allow(unsafe_code)]
    pub fn encrypted(&self) -> bool {
        // SAFETY: the handle is alive.
        unsafe { qpdf_is_encrypted(self.raw) != 0 }
    }

    /// The text of the object behind `h`, which this takes over.
    #[allow(unsafe_code)]
    fn parsed(&self, h: Handle) -> Obj {
        // SAFETY: the handle is alive; the returned string is copied by the parser before the next call.
        unsafe {
            let text = qpdf_oh_unparse_resolved(self.raw, h);
            let obj = if text.is_null() {
                Obj::Null
            } else {
                let len = qpdf_get_last_string_length(self.raw);
                Parser::new(std::slice::from_raw_parts(text.cast(), len)).object().unwrap_or(Obj::Null)
            };
            qpdf_oh_release(self.raw, h);
            obj
        }
    }

    #[must_use]
    #[allow(unsafe_code)]
    pub fn trailer(&self) -> Obj {
        // SAFETY: the handle is alive.
        unsafe { self.parsed(qpdf_get_trailer(self.raw)) }
    }

    /// The object, and whether it is a stream: then it is the stream's dictionary. Null for one the file lacks.
    #[must_use]
    #[allow(unsafe_code)]
    pub fn object(&self, id: Id) -> (Obj, bool) {
        let Ok(number) = c_int::try_from(id.0) else { return (Obj::Null, false) };
        // SAFETY: the handle is alive; every object handle is released.
        unsafe {
            let h = qpdf_get_object_by_id(self.raw, number, c_int::from(id.1));
            if qpdf_oh_is_stream(self.raw, h) == 0 {
                return (self.parsed(h), false);
            }
            let dict = qpdf_oh_get_dict(self.raw, h);
            qpdf_oh_release(self.raw, h);
            (self.parsed(dict), true)
        }
    }

    /// The bytes of a stream; `None` when it is no stream or its coding cannot be undone.
    #[must_use]
    #[allow(unsafe_code)]
    pub fn data(&self, id: Id, decode: Decode) -> Option<Vec<u8>> {
        let number = c_int::try_from(id.0).ok()?;
        // SAFETY: as in `object`; libqpdf's buffer is copied, then freed by its own call.
        unsafe {
            let h = qpdf_get_object_by_id(self.raw, number, c_int::from(id.1));
            let (mut filtered, mut data, mut len) = (0, ptr::null_mut(), 0);
            let status = if qpdf_oh_is_stream(self.raw, h) == 0 {
                ERRORS
            } else {
                qpdf_oh_get_stream_data(self.raw, h, decode as c_int, &raw mut filtered, &raw mut data, &raw mut len)
            };
            qpdf_oh_release(self.raw, h);
            let out = if status & ERRORS != 0 || (decode != Decode::None && filtered == 0) {
                None
            } else if data.is_null() || len == 0 {
                Some(Vec::new())
            } else {
                Some(std::slice::from_raw_parts(data, len).to_vec())
            };
            if !data.is_null() {
                qpdf_oh_free_buffer(&raw mut data);
            }
            out
        }
    }

    /// The whole file again, with only what is in use. `locked`: the file whose lock [`Protect::Keep`] keeps.
    ///
    /// # Errors
    /// What libqpdf says.
    #[allow(unsafe_code)]
    pub fn write(&self, how: &Write<'_>, locked: Option<&Self>) -> Result<Vec<u8>, Error> {
        let password = match how.protect {
            Protect::Password(p) => Some(CString::new(p).map_err(|_| Error::Password)?),
            _ => None,
        };
        let locked = if how.protect == Protect::Keep { locked.map_or(ptr::null_mut(), |q| q.raw) } else { ptr::null_mut() };
        let (mut out, mut length, mut error) = (ptr::null_mut(), 0, ptr::null_mut());
        // SAFETY: both handles are alive; the call catches every C++ exception and returns malloc memory, freed here.
        unsafe {
            andromeda_pdf_write(
                self.raw, locked, password.as_ref().map_or(ptr::null(), |p| p.as_ptr()), c_int::from(how.pack),
                c_int::from(how.pack), &raw mut out, &raw mut length, &raw mut error,
            );
            let result = if out.is_null() {
                let text = if error.is_null() { "unknown".into() } else { CStr::from_ptr(error).to_string_lossy().into_owned() };
                Err(Error::Broken(text))
            } else {
                Ok(std::slice::from_raw_parts(out, length).to_vec())
            };
            libc::free(out.cast());
            libc::free(error.cast());
            result
        }
    }
}

impl Drop for Qpdf {
    #[allow(unsafe_code)]
    fn drop(&mut self) {
        // SAFETY: the handle came from qpdf_init and is cleaned up once.
        unsafe { qpdf_cleanup(&raw mut self.raw) }
    }
}
