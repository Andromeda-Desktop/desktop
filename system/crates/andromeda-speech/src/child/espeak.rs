//! `espeak-ng`, loaded at run time: words to the sounds (IPA) a voice was trained on. Its state is global, so one
//! `Espeak` per process.

#![allow(unsafe_code)]

use anyhow::{Context, Result, ensure};
use std::ffi::{CStr, CString, c_char, c_int, c_void};

const LIBRARY: &CStr = c"libespeak-ng.so.1";
/// `AUDIO_OUTPUT_SYNCHRONOUS`: no sound device is opened.
const NO_AUDIO: c_int = 2;
/// `espeakINITIALIZE_DONT_EXIT`: missing data is an error, not the end of the process.
const DONT_EXIT: c_int = 0x8000;
const UTF8: c_int = 1;
/// `espeakPHONEMES_IPA`.
const IPA: c_int = 0x02;

type Initialize = unsafe extern "C" fn(c_int, c_int, *const c_char, c_int) -> c_int;
type SetVoiceByName = unsafe extern "C" fn(*const c_char) -> c_int;
type TextToPhonemes = unsafe extern "C" fn(*mut *const c_void, c_int, c_int) -> *const c_char;

pub struct Espeak {
    translate: TextToPhonemes,
}

/// The function `name` of `library`.
///
/// # Safety
/// `F` must be the function pointer type of that symbol.
unsafe fn symbol<F: Copy>(library: *mut c_void, name: &CStr) -> Result<F> {
    // SAFETY: `library` is an open handle and `name` a C string.
    let address = unsafe { libc::dlsym(library, name.as_ptr()) };
    ensure!(!address.is_null(), "{LIBRARY:?} has no {name:?}");
    // SAFETY: the caller names the symbol's type, and a function pointer has the size of a data pointer.
    Ok(unsafe { std::mem::transmute_copy::<*mut c_void, F>(&address) })
}

impl Espeak {
    /// Loads the library and its data for `voice`, such as `en-us`.
    pub fn load(voice: &str) -> Result<Self> {
        let named = !voice.is_empty()
            && voice.len() <= 32
            && voice.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_+".contains(&b));
        ensure!(named, "bad espeak voice name");
        let voice = CString::new(voice)?;
        // SAFETY: a C string and valid flags; the library stays loaded for the process.
        let library = unsafe { libc::dlopen(LIBRARY.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
        ensure!(!library.is_null(), "{LIBRARY:?} is not installed");
        // SAFETY: the three types are those of espeak-ng's speak_lib.h.
        let (initialize, set_voice, translate) = unsafe {
            (
                symbol::<Initialize>(library, c"espeak_Initialize")?,
                symbol::<SetVoiceByName>(library, c"espeak_SetVoiceByName")?,
                symbol::<TextToPhonemes>(library, c"espeak_TextToPhonemes")?,
            )
        };
        // SAFETY: a null path means the library's own data folder; called once, before any other call.
        let rate = unsafe { initialize(NO_AUDIO, 0, std::ptr::null(), DONT_EXIT) };
        ensure!(rate > 0, "espeak-ng did not start: no data");
        // SAFETY: a C string, after initialization.
        let set = unsafe { set_voice(voice.as_ptr()) };
        ensure!(set == 0, "espeak-ng has no voice {voice:?}");
        Ok(Self { translate })
    }

    /// The sounds of `text` in IPA, its clauses separated by a space. Punctuation is not in them.
    pub fn phonemes(&mut self, text: &str) -> Result<String> {
        let text = CString::new(text.replace('\0', " ")).context("text")?;
        let mut rest = text.as_ptr().cast::<c_void>();
        let mut out = String::new();
        while !rest.is_null() {
            // SAFETY: `rest` points into `text`, which lives through the loop; the answer is a C string in a buffer
            // of the library that the next call reuses, and is copied before that.
            let clause = unsafe {
                let clause = (self.translate)(&raw mut rest, UTF8, IPA);
                if clause.is_null() {
                    break;
                }
                CStr::from_ptr(clause).to_string_lossy()
            };
            if !clause.trim().is_empty() {
                if !out.is_empty() {
                    out.push(' ');
                }
                out.push_str(clause.trim());
            }
        }
        Ok(out)
    }
}
