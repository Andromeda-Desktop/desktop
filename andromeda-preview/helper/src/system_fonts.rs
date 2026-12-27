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

/// cairo asks `access` about a font's file before it opens it. The sandbox denies that call, since it tells of any path,
/// and cairo then draws empty boxes for the letters. This one, which the libraries find before libc's, opens the file
/// to answer: the sandbox allows that for what it may read and nothing else.
///
/// # Safety
/// As libc's: `path` is a C string.
#[allow(unsafe_code)]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn access(path: *const std::ffi::c_char, mode: std::ffi::c_int) -> std::ffi::c_int {
    // SAFETY: the caller's string goes on to the kernel, which checks it; the descriptor is ours.
    unsafe {
        if mode != libc::R_OK {
            return libc::faccessat(libc::AT_FDCWD, path, mode, 0);
        }
        let fd = libc::open(path, libc::O_RDONLY | libc::O_CLOEXEC | libc::O_NONBLOCK);
        if fd < 0 {
            return -1;
        }
        libc::close(fd);
        0
    }
}
