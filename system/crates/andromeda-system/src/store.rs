//! Small state files.

use std::path::Path;

/// Replaces `path` with `text` in one step: a crash or a full disk leaves the old file whole.
pub fn replace(path: &Path, text: &str) -> std::io::Result<()> {
    let tmp = path.with_extension("tmp");
    std::fs::write(&tmp, text)?;
    std::fs::rename(tmp, path)
}
