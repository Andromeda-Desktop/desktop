//! What the user set for all agents, kept across restarts.

use std::collections::BTreeMap;
use std::io::{Error, ErrorKind, Result};
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Rules {
    /// Programs that get a desktop of their own without a question, with the name each one gave.
    pub programs: BTreeMap<PathBuf, String>,
    pub may_ask: bool,
    /// Every agent pauses when the screen locks, also one with a desktop of its own.
    pub stop_when_locked: bool,
}

impl Default for Rules {
    fn default() -> Self {
        Self { programs: BTreeMap::new(), may_ask: true, stop_when_locked: false }
    }
}

/// The folder of the broker's own files.
pub fn state_dir() -> Result<PathBuf> {
    std::env::var_os("XDG_STATE_HOME")
        .map(PathBuf::from)
        .filter(|p| p.is_absolute())
        .or_else(|| std::env::home_dir().map(|home| home.join(".local/state")))
        .map(|base| base.join("andromeda/agents"))
        .ok_or_else(|| Error::other("no state directory"))
}

impl Rules {
    /// Rules that cannot be read let no agent in, as they may have said so.
    pub fn load(dir: &Path) -> Self {
        match std::fs::read(dir.join("rules.json")).and_then(|data| Ok(serde_json::from_slice(&data)?)) {
            Ok(rules) => rules,
            Err(e) if e.kind() == ErrorKind::NotFound => Self::default(),
            Err(e) => {
                log::warn!("reading the rules for agents: {e}");
                Self { may_ask: false, ..Self::default() }
            }
        }
    }

    pub fn save(&self, dir: &Path) -> Result<()> {
        std::fs::create_dir_all(dir)?;
        let file = tempfile::NamedTempFile::new_in(dir)?;
        serde_json::to_writer(&file, self)?;
        file.persist(dir.join("rules.json"))?;
        Ok(())
    }

    pub fn trusts(&self, program: &Path) -> bool {
        self.may_ask && self.programs.contains_key(program)
    }

    pub fn view(&self) -> Value {
        let programs: Vec<_> = self.programs.iter().map(|(path, name)| json!({"program":path,"name":name})).collect();
        json!({"may_ask":self.may_ask,"stop_when_locked":self.stop_when_locked,"programs":programs})
    }
}
