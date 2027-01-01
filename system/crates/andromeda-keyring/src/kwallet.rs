//! KWallet's store, under the name it has beside the shared one.

use std::io;
use std::path::Path;

use tokio::io::AsyncWriteExt as _;
use tokio::net::UnixStream;

pub const NAME: &str = "org.kde.secretservicecompat";
/// ksecretd reads its environment in lines of this size (ksecretd/main.cpp, `BSIZE`).
const LINE: usize = 1000;

/// Whether a wallet file is there; without one KWallet is not started.
pub fn has_wallet(folder: &Path) -> io::Result<bool> {
    let entries = match std::fs::read_dir(folder) {
        Ok(entries) => entries,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e),
    };
    for entry in entries {
        if Path::new(&entry?.file_name()).extension().is_some_and(|e| e == "kwl") {
            return Ok(true);
        }
    }
    Ok(false)
}

/// The variables ksecretd takes over, one a line.
pub fn lines(environment: impl Iterator<Item = (String, String)>) -> String {
    let mut lines = String::new();
    for (k, v) in environment.filter(|(k, v)| !v.contains('\n') && k.len() + v.len() + 2 < LINE) {
        lines.extend([k.as_str(), "=", v.as_str(), "\n"]);
    }
    lines
}

/// A login through KDE's PAM module left a ksecretd that holds the wallet's key and waits for the session's environment.
/// With it the wallet opens without a question. False when there is none.
pub async fn release(socket: &Path, environment: &str) -> io::Result<bool> {
    let mut stream = match UnixStream::connect(socket).await {
        Ok(stream) => stream,
        // Taken already: ksecretd closes the socket after the first environment.
        Err(e) if matches!(e.kind(), io::ErrorKind::NotFound | io::ErrorKind::ConnectionRefused) => return Ok(false),
        Err(e) => return Err(e),
    };
    stream.write_all(environment.as_bytes()).await?;
    stream.shutdown().await?;
    Ok(true)
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn only_a_wallet_file_counts() {
        let dir = tempfile::tempdir().unwrap();
        assert!(!has_wallet(&dir.path().join("none")).unwrap());
        std::fs::write(dir.path().join("kdewallet.salt"), "").unwrap();
        assert!(!has_wallet(dir.path()).unwrap());
        std::fs::write(dir.path().join("kdewallet.kwl"), "").unwrap();
        assert!(has_wallet(dir.path()).unwrap());
    }

    #[test]
    fn a_variable_that_would_break_the_lines_stays_out() {
        let all = [("A", "1".into()), ("B", "x\nPATH=/evil".into()), ("C", "y".repeat(2000)), ("D", "2".into())];
        assert_eq!(lines(all.into_iter().map(|(k, v)| (k.to_owned(), v))), "A=1\nD=2\n");
    }
}
