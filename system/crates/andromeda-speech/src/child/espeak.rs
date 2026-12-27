//! `espeak-ng`, loaded at run time: words to the sounds (IPA) a voice was trained on, or to its own plain speech. Its
//! state is global, so one `Espeak` per process.

#![allow(unsafe_code)]

use anyhow::{Context, Result, ensure};
use std::cell::RefCell;
use std::ffi::{CStr, CString, c_char, c_int, c_uint, c_void};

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
/// `espeakRATE`, in words a minute.
const RATE: c_int = 1;
/// `POS_CHARACTER`: where in the text to begin.
const FROM_CHARACTER: c_int = 1;
const EVENT_END: c_int = 0;
const EVENT_WORD: c_int = 1;

/// `espeak_EVENT`.
#[repr(C)]
struct Event {
    kind: c_int,
    _id: c_uint,
    /// The character a word begins with, counted from 1.
    character: c_int,
    _length: c_int,
    _milliseconds: c_int,
    sample: c_int,
    _user: *mut c_void,
    _what: [u64; 1],
}

type Callback = unsafe extern "C" fn(*const i16, c_int, *const Event) -> c_int;
type SetSynthCallback = unsafe extern "C" fn(Callback);
type SetParameter = unsafe extern "C" fn(c_int, c_int, c_int) -> c_int;
type Synth =
    unsafe extern "C" fn(*const c_void, usize, c_uint, c_int, c_uint, c_uint, *mut c_uint, *mut c_void) -> c_int;

/// The sound of a text, and the characters its words begin with, each with its sample.
#[derive(Default)]
pub struct Sound {
    pub samples: Vec<i16>,
    pub words: Vec<(usize, usize)>,
}

thread_local! {
    /// What the call that runs has said so far. The library calls back on the thread that called it.
    static SAID: RefCell<Sound> = RefCell::default();
}

unsafe extern "C" fn collect(samples: *const i16, count: c_int, events: *const Event) -> c_int {
    SAID.with_borrow_mut(|said| {
        if let Ok(count) = usize::try_from(count)
            && !samples.is_null()
        {
            // SAFETY: the library says how many samples it hands over; they are copied before the call returns.
            said.samples.extend_from_slice(unsafe { std::slice::from_raw_parts(samples, count) });
        }
        let mut event = events;
        // SAFETY: the list ends with an event of the kind `EVENT_END`.
        while let Some(now) = unsafe { event.as_ref() }.filter(|e| e.kind != EVENT_END) {
            if let (EVENT_WORD, Ok(character), Ok(sample)) =
                (now.kind, usize::try_from(now.character - 1), usize::try_from(now.sample))
            {
                said.words.push((character, sample));
            }
            event = unsafe { event.add(1) };
        }
    });
    0
}

type TextToPhonemes = unsafe extern "C" fn(*mut *const c_void, c_int, c_int) -> *const c_char;

pub struct Espeak {
    translate: TextToPhonemes,
    set: SetParameter,
    synth: Synth,
    /// The sample rate of its own speech.
    pub rate: u32,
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
        // SAFETY: the types are those of espeak-ng's speak_lib.h.
        let (initialize, set_voice, translate, set, synth, set_callback) = unsafe {
            (
                symbol::<Initialize>(library, c"espeak_Initialize")?,
                symbol::<SetVoiceByName>(library, c"espeak_SetVoiceByName")?,
                symbol::<TextToPhonemes>(library, c"espeak_TextToPhonemes")?,
                symbol::<SetParameter>(library, c"espeak_SetParameter")?,
                symbol::<Synth>(library, c"espeak_Synth")?,
                symbol::<SetSynthCallback>(library, c"espeak_SetSynthCallback")?,
            )
        };
        // SAFETY: a null path means the library's own data folder; called once, before any other call.
        let rate = unsafe { initialize(NO_AUDIO, 0, std::ptr::null(), DONT_EXIT) };
        let rate = u32::try_from(rate).ok().filter(|&rate| rate > 0).context("espeak-ng did not start: no data")?;
        // SAFETY: a function of the type it asks for, after initialization.
        unsafe { set_callback(collect) };
        // SAFETY: a C string, after initialization.
        let found = unsafe { set_voice(voice.as_ptr()) };
        ensure!(found == 0, "espeak-ng has no voice {voice:?}");
        Ok(Self { translate, set, synth, rate })
    }

    /// `text` as it says it itself, at `pace` words a minute.
    pub fn say(&mut self, text: &str, pace: u32) -> Result<Sound> {
        let text = CString::new(text.replace('\0', " ")).context("text")?;
        SAID.set(Sound::default());
        // SAFETY: a known parameter; the text ends with the zero that its size counts and lives through the call, which
        // without a sound device returns once all of it was called back.
        let said = unsafe {
            (self.set)(RATE, c_int::try_from(pace)?, 0);
            let size = text.as_bytes_with_nul().len();
            let flags = UTF8.cast_unsigned();
            (self.synth)(
                text.as_ptr().cast(),
                size,
                0,
                FROM_CHARACTER,
                0,
                flags,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
            )
        };
        ensure!(said == 0, "espeak-ng says nothing");
        Ok(SAID.take())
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
