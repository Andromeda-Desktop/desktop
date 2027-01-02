//! The places apps come from that the user turned off. Such a place offers nothing; the apps that came from it stay and
//! keep their updates, so its lists are still fetched.

use std::collections::BTreeSet;
use std::fs;
use std::io::ErrorKind;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use anyhow::{Context, Result};

use crate::catalogue::Catalogue;
use crate::fdroid::{Apps, REPO};
use crate::flatpak::Failure;
use crate::queue::Source;

/// Those with a switch. Catalogues the user added are taken away instead.
pub const ALL: [Source; 3] = [Source::Flathub, Source::System, Source::FDroid];

pub struct Places {
    file: PathBuf,
    off: BTreeSet<String>,
}

impl Places {
    pub fn file() -> Result<PathBuf> {
        Ok(crate::updates::Notes::file()?.with_file_name("places-off.json"))
    }

    /// All are on where `file` is missing or damaged. Blocking.
    pub fn open(file: PathBuf) -> Self {
        let off = read(&file).unwrap_or_else(|e| {
            log::warn!("{e:#}");
            BTreeSet::new()
        });
        Self { file, off }
    }

    pub fn on(&self, place: Source) -> bool {
        !self.off.contains(place.name())
    }

    /// Nothing changes when the file cannot be written. Blocking.
    pub fn set(&mut self, name: &str, on: bool) -> Result<()> {
        let place = ALL.into_iter().find(|place| place.name() == name);
        let place = place.ok_or_else(|| Failure::error("gone", format!("no place {name}")))?;
        let mut off = self.off.clone();
        if on {
            off.remove(place.name())
        } else {
            off.insert(place.name().to_owned())
        };
        let dir = self.file.parent().context("no folder")?;
        fs::create_dir_all(dir)?;
        let mut part = tempfile::NamedTempFile::new_in(dir)?;
        serde_json::to_writer(&mut part, &off)?;
        part.persist(&self.file)?;
        self.off = off;
        Ok(())
    }

    /// The Linux apps that a place which is on has. `packaged`: the distribution has the app.
    pub fn linux(&self, all: &Arc<Catalogue>, packaged: impl Fn(&str) -> bool) -> Arc<Catalogue> {
        if self.on(Source::Flathub) {
            return all.clone();
        }
        let system = self.on(Source::System);
        Arc::new(all.only(|app| system && packaged(&app.id)))
    }

    pub fn android(&self, all: &Arc<Apps>) -> Result<Arc<Apps>> {
        if self.on(Source::FDroid) { Ok(all.clone()) } else { Ok(Arc::new(all.without(REPO)?)) }
    }
}

fn read(file: &Path) -> Result<BTreeSet<String>> {
    match fs::read(file) {
        Ok(bytes) => serde_json::from_slice(&bytes).with_context(|| file.display().to_string()),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(BTreeSet::new()),
        Err(e) => Err(e).with_context(|| file.display().to_string()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::catalogue::App;

    fn ids(catalogue: &Catalogue) -> Vec<&str> {
        catalogue.apps.iter().map(|app| app.id.as_str()).collect()
    }

    #[test]
    fn a_linux_app_stays_while_a_place_that_is_on_has_it() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let app = |id: &str| App { id: id.to_owned(), ..App::default() };
        let all = Arc::new(Catalogue::of(vec![app("a.a"), app("b.b")]));
        let mut places = Places::open(tmp.path().join("off.json"));
        let offered = |places: &Places| ids(&places.linux(&all, |id| id == "b.b")).join(" ");
        assert_eq!(offered(&places), "a.a b.b");
        places.set("system", false)?;
        assert_eq!(offered(&places), "a.a b.b");
        places.set("flathub", false)?;
        assert_eq!(offered(&places), "");
        places.set("system", true)?;
        assert_eq!(offered(&places), "b.b");
        Ok(())
    }

    #[test]
    fn what_is_off_stays_off_at_the_next_start() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let file = tmp.path().join("store/off.json");
        let mut places = Places::open(file.clone());
        places.set("f-droid", false)?;
        assert!(places.set("snap", false).is_err());
        let again = Places::open(file.clone());
        assert!(!again.on(Source::FDroid) && again.on(Source::Flathub) && again.on(Source::System));
        fs::write(&file, "{")?;
        let mut damaged = Places::open(file.clone());
        assert!(ALL.into_iter().all(|place| damaged.on(place)));
        damaged.set("system", false)?;
        assert!(!Places::open(file).on(Source::System));
        Ok(())
    }
}
