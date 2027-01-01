//! Files the daemons keep.

use std::fs::{self, File};
use std::io::{self, Write as _};
use std::path::Path;

/// Replaces `dir/name` in one step, so a crash leaves the old file or the new one.
pub fn replace(dir: &Path, name: &str, bytes: &[u8], mode: u32) -> io::Result<()> {
    use std::os::unix::fs::PermissionsExt as _;
    let mut new = tempfile::NamedTempFile::new_in(dir)?;
    new.as_file().set_permissions(fs::Permissions::from_mode(mode))?;
    new.write_all(bytes)?;
    new.as_file().sync_all()?;
    new.persist(dir.join(name))?;
    File::open(dir)?.sync_all()
}
