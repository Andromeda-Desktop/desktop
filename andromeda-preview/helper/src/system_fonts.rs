//! The fonts of this computer, for the PDFs that name a font and do not hold it.

#[allow(unsafe_code)]
#[link(name = "fontconfig")]
unsafe extern "C" {
    fn FcInit() -> std::ffi::c_int;
}

/// Reads the list of installed fonts. Before the sandbox: fontconfig asks for its files by path (access, stat), which
/// the sandbox denies, and without the list a page with such a font shows no text at all.
pub fn load() {
    // SAFETY: takes no arguments; called once, before any other thread or fontconfig call.
    #[allow(unsafe_code)]
    let loaded = unsafe { FcInit() } != 0;
    if !loaded {
        eprintln!("andromeda-preview-helper: no list of fonts");
    }
}
