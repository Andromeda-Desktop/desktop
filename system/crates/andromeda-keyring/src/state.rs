//! How far the import is, in one file. What the user still has to answer is in the keyring itself.

use std::io;
use std::path::Path;

use serde::{Deserialize, Serialize};

const NAME: &str = "kwallet.json";

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Import {
    Pending,
    /// "Don't ask again".
    Declined,
    Copied,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Event {
    Decline,
    Finish,
}

impl Import {
    /// `None`: not a step this state takes.
    #[must_use]
    pub fn next(self, event: Event) -> Option<Self> {
        match (self, event) {
            (Self::Pending, Event::Decline) => Some(Self::Declined),
            (Self::Pending, Event::Finish) => Some(Self::Copied),
            (Self::Declined | Self::Copied, Event::Decline | Event::Finish) => None,
        }
    }
}

#[derive(Serialize, Deserialize)]
struct Stored {
    import: Import,
}

/// Pending without a file. An unreadable one is an error: a second copy must not start by mistake.
pub fn load(dir: &Path) -> io::Result<Import> {
    match std::fs::read(dir.join(NAME)) {
        Ok(bytes) => Ok(serde_json::from_slice::<Stored>(&bytes)?.import),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(Import::Pending),
        Err(e) => Err(e),
    }
}

/// Takes the step and saves it; false when the state has no such step.
pub fn advance(dir: &Path, event: Event) -> io::Result<bool> {
    let Some(import) = load(dir)?.next(event) else { return Ok(false) };
    andromeda_rt::file::replace(dir, NAME, &serde_json::to_vec_pretty(&Stored { import })?, 0o600)?;
    Ok(true)
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn only_a_pending_import_moves_and_it_stays_there() {
        for event in [Event::Decline, Event::Finish] {
            for import in [Import::Declined, Import::Copied] {
                assert_eq!(import.next(event), None);
            }
            let dir = tempfile::tempdir().unwrap();
            assert_eq!(load(dir.path()).unwrap(), Import::Pending);
            assert!(advance(dir.path(), event).unwrap());
            assert_eq!(Some(load(dir.path()).unwrap()), Import::Pending.next(event));
            assert!(!advance(dir.path(), Event::Finish).unwrap());
        }
    }

    #[test]
    fn a_state_this_version_does_not_know_starts_nothing() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join(NAME), r#"{"import":"later"}"#).unwrap();
        assert!(load(dir.path()).is_err());
        assert!(advance(dir.path(), Event::Finish).is_err());
    }
}
