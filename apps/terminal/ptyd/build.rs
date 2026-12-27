//! Links the pinned libghostty-vt archive that tools/build-libghostty.sh builds (GHOSTTY_VT_PREFIX overrides it).
use std::path::PathBuf;

fn main() {
    println!("cargo:rerun-if-env-changed=GHOSTTY_VT_PREFIX");
    let prefix = std::env::var_os("GHOSTTY_VT_PREFIX").map(PathBuf::from).unwrap_or_else(|| {
        PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../../andromeda-term/libghostty-vt/prefix")
    });
    let lib = prefix.join("lib");
    let archive = lib.join("libghostty-vt.a");
    assert!(archive.exists(), "{} is missing: run tools/build-libghostty.sh", archive.display());
    println!("cargo:rerun-if-changed={}", archive.display());
    println!("cargo:rustc-link-search=native={}", lib.display());
    println!("cargo:rustc-link-lib=static=ghostty-vt");
}
