//! The persisted state of a setup folder, `<n>/state`. Only `transition` writes it.

use crate::Fail;
use crate::disk::Disk;
use anyhow::Result;
use serde::Serialize;
use std::path::Path;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum State {
    Staged,
    Switched,
    Undoing,
    Kept,
    Undone,
}

impl State {
    pub const ALL: [State; 5] = [State::Staged, State::Switched, State::Undoing, State::Kept, State::Undone];

    pub const fn word(self) -> &'static str {
        match self {
            State::Staged => "staged",
            State::Switched => "switched",
            State::Undoing => "undoing",
            State::Kept => "kept",
            State::Undone => "undone",
        }
    }
}

/// Every allowed change; `None` is a folder that has no state yet.
pub const TABLE: [(Option<State>, State); 6] = [
    (None, State::Staged),
    (Some(State::Staged), State::Switched),
    // A switch that failed part way goes back.
    (Some(State::Staged), State::Undoing),
    (Some(State::Switched), State::Kept),
    (Some(State::Switched), State::Undoing),
    (Some(State::Undoing), State::Undone),
];

pub fn read(disk: &Disk, folder: &Path) -> Result<Option<State>> {
    let file = folder.join("state");
    let Some(bytes) = disk.read(&file)? else { return Ok(None) };
    let word = String::from_utf8_lossy(&bytes);
    let found = State::ALL.into_iter().find(|state| state.word() == word.trim());
    found.map(Some).ok_or_else(|| {
        let message = format!("{} holds no known state.", file.display());
        Fail::new("damaged-setup", message, "Update Andromeda.").into()
    })
}

pub fn transition(disk: &Disk, folder: &Path, to: State) -> Result<()> {
    let from = read(disk, folder)?;
    if !TABLE.contains(&(from, to)) {
        let was = from.map_or("new", State::word);
        anyhow::bail!("{} cannot go from {was} to {}", folder.display(), to.word());
    }
    disk.replace(&folder.join("state"), to.word().as_bytes(), 0o600)?;
    Ok(())
}
