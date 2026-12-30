use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;

use anyhow::{Context, Result, ensure};
use sha2::{Digest, Sha256};

use crate::apps::Stop;

const SPARE: u64 = 200 * 1024 * 1024;

pub fn take(file: &mut File, sha256: &str, target: &Path) -> Result<()> {
    let meta = file.metadata()?;
    ensure!(meta.is_file(), "not a file");
    let free = rustix::fs::statvfs(target.parent().context("no folder")?)?;
    if meta.len().saturating_add(SPARE) > free.f_bavail.saturating_mul(free.f_frsize) {
        return Err(Stop::error("space", format!("{} bytes are needed", meta.len())));
    }
    let mut copy = OpenOptions::new().write(true).create_new(true).mode(0o644).open(target)?;
    let (mut hash, mut part) = (Sha256::new(), vec![0; 1024 * 1024]);
    file.rewind()?;
    let mut from = file.take(meta.len());
    loop {
        let got = from.read(&mut part)?;
        if got == 0 {
            break;
        }
        hash.update(&part[..got]);
        copy.write_all(&part[..got])?;
    }
    let found = format!("{:x}", hash.finalize());
    if found != sha256 {
        return Err(Stop::error("changed", "the file changed since it was looked at"));
    }
    Ok(())
}
