//! What the password question calls a downloaded package. The file is anybody's and no password was given yet, so
//! andromeda-app-file reads it, in its sandbox and without root. What it says is a claim: the install checks its own copy
//! against it (transaction/file).

use std::fs::File;
#[cfg(any(feature = "arch", feature = "apt"))]
use std::path::PathBuf;
use std::process::Stdio;
use std::time::Duration;

#[cfg(any(feature = "arch", feature = "apt"))]
use andromeda_packages::files::package_name;
use anyhow::{Context, Result};
use serde::Deserialize;
use tokio::io::{AsyncBufReadExt, AsyncReadExt, BufReader};
use tokio::process::Command;

use crate::apps::Stop;

const NOBODY: u32 = 65534;
/// The start of the file tells it, at once.
const PATIENCE: Duration = Duration::from_secs(20);
const MAX_LINE: u64 = 8 * 1024 * 1024;

#[derive(Clone, Debug, PartialEq, Eq, Deserialize)]
pub struct Named {
    pub package: String,
    pub version: String,
}

#[cfg(any(feature = "arch", feature = "apt"))]
fn version(text: &str) -> bool {
    (1..=128).contains(&text.len()) && text.bytes().all(|b| b.is_ascii_alphanumeric() || b"+-.:~".contains(&b))
}

pub async fn of(file: &File) -> Result<Named> {
    // The variable is only for tests.
    #[cfg(any(feature = "arch", feature = "apt"))]
    let mut command = {
        let program = std::env::var_os("ANDROMEDA_APP_FILE")
            .map_or_else(|| "/usr/lib/andromeda/andromeda-app-file".into(), PathBuf::from);
        let mut command = Command::new(program);
        command.arg("look");
        command
    };
    #[cfg(any(feature = "dnf", feature = "zypper"))]
    let mut command = {
        if !file.metadata()?.is_file() {
            return Err(Stop::error("broken", "not an RPM file"));
        }
        let mut command = Command::new("/usr/bin/rpm");
        command.args(["-qp", "--nomanifest", "--queryformat", andromeda_update::rpm::QUERY, "--", "/proc/self/fd/0"]);
        command
    };
    command.env_clear().stdin(file.try_clone()?).stdout(Stdio::piped()).stderr(Stdio::null());
    if rustix::process::geteuid().is_root() {
        command.uid(NOBODY).gid(NOBODY);
    }
    // Nobody waits for the rest of its answer. A file on a slow or hostile file system holds up only this program.
    let mut child = command.kill_on_drop(true).spawn().context("read package metadata")?;
    let mut out = BufReader::new(child.stdout.take().context("no output")?.take(MAX_LINE));
    let mut line = Vec::new();
    let read = tokio::time::timeout(PATIENCE, out.read_until(b'\n', &mut line)).await;
    read.map_err(|_| Stop::error("timeout", "the file does not answer"))??;
    #[cfg(any(feature = "arch", feature = "apt"))]
    return read_line(&line);
    #[cfg(any(feature = "dnf", feature = "zypper"))]
    {
        let ended = tokio::time::timeout(PATIENCE, child.wait())
            .await
            .map_err(|_| Stop::error("timeout", "the file does not answer"))??;
        if !ended.success() {
            return Err(Stop::error("broken", "not an RPM package"));
        }
        let package = crate::transaction::file::one(&line)?;
        Ok(Named { package: package.name, version: package.evr })
    }
}

#[cfg(any(feature = "arch", feature = "apt"))]
fn read_line(line: &[u8]) -> Result<Named> {
    let named: Named = serde_json::from_slice(line).map_err(|_| Stop::error("broken", "not a Debian package"))?;
    if !package_name(&named.package) || !version(&named.version) {
        return Err(Stop::error("broken", "a package without a proper name and version"));
    }
    Ok(named)
}

#[cfg(all(test, any(feature = "arch", feature = "apt")))]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn only_a_proper_name_and_version_get_into_the_question() {
        let line = |package: &str, version: &str| {
            read_line(
                serde_json::json!({ "kind": "deb", "package": package, "version": version }).to_string().as_bytes(),
            )
        };
        let named = line("fine-notes", "1:2.0~rc1-3+b1").unwrap();
        assert_eq!((named.package.as_str(), named.version.as_str()), ("fine-notes", "1:2.0~rc1-3+b1"));
        for (package, version) in [
            ("", "1"),
            ("notes to update the system", "1"),
            ("Notes", "1"),
            ("notes", ""),
            ("notes", "1 of the system"),
            ("notes", "1\n2"),
            ("notes", &"1".repeat(129)),
        ] {
            assert_eq!(crate::apps::reason_of(&line(package, version).unwrap_err()), "broken", "{package} {version}");
        }
        assert!(read_line(b"").is_err());
    }
}
