//! andromeda-ptyd: holds terminal ptys so their programs outlive the terminal window process.
//!
//! Usage: andromeda-ptyd [--socket PATH] [--snapshot-at BYTES] [--scope UNIT_PREFIX] [--relaunch PROGRAM ARGS...]
//! Without --socket it takes the listening socket from systemd (LISTEN_FDS=1, fd 3).

use std::os::fd::{FromRawFd, OwnedFd};
use std::os::unix::net::UnixListener;

use andromeda_ptyd::holder::{Config, Holder};

fn systemd_listener() -> Option<UnixListener> {
    let ours = std::env::var("LISTEN_PID").ok()?.parse::<u32>().ok()? == std::process::id();
    if !ours || std::env::var("LISTEN_FDS").ok()? != "1" {
        return None;
    }
    // SAFETY: systemd passes exactly one listening socket as fd 3 (LISTEN_FDS=1, LISTEN_PID is us); nothing else owns it.
    #[allow(unsafe_code)]
    let fd = unsafe { OwnedFd::from_raw_fd(3) };
    Some(UnixListener::from(fd))
}

/// None when another ptyd holds the lock for this socket.
fn lock_socket(path: &str) -> std::io::Result<Option<std::fs::File>> {
    use std::os::unix::fs::OpenOptionsExt;
    let file = std::fs::OpenOptions::new()
        .create(true)
        .truncate(false)
        .write(true)
        .mode(0o600)
        .open(format!("{path}.lock"))?;
    match rustix::fs::flock(&file, rustix::fs::FlockOperation::NonBlockingLockExclusive) {
        Ok(()) => Ok(Some(file)),
        Err(rustix::io::Errno::WOULDBLOCK) => Ok(None),
        Err(e) => Err(e.into()),
    }
}

/// Freed blocks of 1 MiB and more (output, snapshots) go back to the system at once. glibc otherwise raises that limit
/// to the largest block freed so far, and its heap keeps them.
#[cfg(target_env = "gnu")]
fn unmap_large_blocks() {
    // SAFETY: no other thread runs yet.
    #[allow(unsafe_code)]
    unsafe {
        libc::mallopt(libc::M_MMAP_THRESHOLD, 1 << 20);
    }
}

fn main() {
    #[cfg(target_env = "gnu")]
    unmap_large_blocks();
    let mut args = std::env::args().skip(1);
    let mut socket = None;
    let mut config = Config::default();
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--socket" => socket = args.next(),
            "--snapshot-at" => match args.next().and_then(|v| v.parse().ok()) {
                Some(bytes) => config.snapshot_at = bytes,
                None => {
                    eprintln!("andromeda-ptyd: --snapshot-at needs a byte count");
                    std::process::exit(2);
                }
            },
            "--scope" => config.scope = args.next(),
            "--launch" => config.launch = args.next(),
            "--relaunch" => {
                let argv: Vec<String> = args.by_ref().collect();
                if argv.is_empty() {
                    eprintln!("andromeda-ptyd: --relaunch needs a command");
                    std::process::exit(2);
                }
                config.relaunch = Some(argv);
            }
            other => {
                eprintln!("andromeda-ptyd: unknown argument {other}");
                std::process::exit(2);
            }
        }
    }
    let mut _lock = None;
    let listener = match socket {
        Some(path) => {
            // As the systemd socket unit: a private folder (DirectoryMode=0700).
            if let Some(dir) = std::path::Path::new(&path).parent() {
                use std::os::unix::fs::DirBuilderExt;
                let _ = std::fs::DirBuilder::new().recursive(true).mode(0o700).create(dir);
            }
            // Two clients can start a ptyd at once; the second must not unlink the first one's socket.
            match lock_socket(&path) {
                Ok(Some(lock)) => _lock = Some(lock),
                Ok(None) => return,
                Err(e) => {
                    eprintln!("andromeda-ptyd: lock {path}.lock: {e}");
                    std::process::exit(1);
                }
            }
            let _ = std::fs::remove_file(&path);
            UnixListener::bind(&path)
        }
        None => systemd_listener()
            .ok_or_else(|| std::io::Error::other("no --socket and no systemd socket")),
    };
    let result = listener
        .and_then(|l| Holder::new(l, config))
        .and_then(|mut h| h.run());
    if let Err(e) = result {
        eprintln!("andromeda-ptyd: {e}");
        std::process::exit(1);
    }
}
