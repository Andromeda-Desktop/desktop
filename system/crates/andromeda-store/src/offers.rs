//! The permissions that a window was last told of each app. They outlast a run of the service, which ends when it is
//! idle while a window still shows them, but not the login.

use std::collections::HashMap;
use std::path::PathBuf;
use std::{env, fs};

use anyhow::{Context, Result};

#[derive(Default)]
pub struct Offers {
    file: Option<PathBuf>,
    shown: HashMap<String, Vec<String>>,
}

impl Offers {
    pub fn of_login() -> Self {
        let run = env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from).filter(|p| p.is_absolute());
        run.map_or_else(Self::default, |run| Self::open(run.join("andromeda-store-offers.json")))
    }

    fn open(file: PathBuf) -> Self {
        let shown = match fs::read(&file) {
            Ok(text) => serde_json::from_slice(&text).unwrap_or_else(|e| {
                log::warn!("{}: {e}", file.display());
                HashMap::new()
            }),
            Err(e) => {
                if e.kind() != std::io::ErrorKind::NotFound {
                    log::warn!("{}: {e}", file.display());
                }
                HashMap::new()
            }
        };
        Self { file: Some(file), shown }
    }

    pub fn show(&mut self, app: String, permissions: Vec<String>) {
        if self.shown.get(&app) == Some(&permissions) {
            return;
        }
        self.shown.insert(app, permissions);
        if let Err(e) = self.save() {
            log::warn!("the offers are not kept: {e:#}");
        }
    }

    /// None: nobody was told what the app may do.
    pub fn shown(&self, app: &str) -> Option<Vec<String>> {
        self.shown.get(app).cloned()
    }

    fn save(&self) -> Result<()> {
        let Some(file) = &self.file else { return Ok(()) };
        let mut new = tempfile::NamedTempFile::new_in(file.parent().context("no folder")?)?;
        serde_json::to_writer(&mut new, &self.shown)?;
        new.persist(file)?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_next_run_knows_what_was_shown() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let file = dir.path().join("andromeda-store-offers.json");
        let mut offers = Offers::open(file.clone());
        assert_eq!(offers.shown("org.a.Paint"), None);
        offers.show("org.a.Paint".into(), vec![]);
        offers.show("org.a.Notes".into(), vec!["network".into()]);
        let next = Offers::open(file);
        assert_eq!(next.shown("org.a.Paint"), Some(vec![]));
        assert_eq!(next.shown("org.a.Notes"), Some(vec!["network".into()]));
        Ok(())
    }
}
