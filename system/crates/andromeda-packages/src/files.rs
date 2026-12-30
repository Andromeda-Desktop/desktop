//! What andromeda-update-helper writes down about a package that came from a file, so it can go again with everything it
//! brought. Only root writes there; everybody can read it.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

use anyhow::{Result, ensure};
use serde::{Deserialize, Serialize};

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Record {
    pub package: String,
    pub version: String,
    /// Packages that came with it and were not here before.
    pub brought: Vec<String>,
    /// Files its scripts made for apt: a source of the maker's own and the key to it.
    pub sources: Vec<PathBuf>,
    /// Unix seconds.
    pub since: i64,
}

/// A Debian package's name, so never an option, a path or a version.
pub fn package_name(name: &str) -> bool {
    (2..=128).contains(&name.len())
        && name.starts_with(|c: char| c.is_ascii_lowercase() || c.is_ascii_digit())
        && name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b"+-.".contains(&b))
}

fn record_name(name: &str) -> bool {
    (1..=128).contains(&name.len())
        && name.starts_with(|c: char| c.is_ascii_alphanumeric())
        && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"+-._".contains(&b))
}

impl Record {
    pub fn folder() -> PathBuf {
        // The variable is only for tests of the store; the helper passes its own state folder.
        std::env::var_os("ANDROMEDA_STORE_FILES")
            .map_or_else(|| "/var/lib/andromeda-update/files".into(), PathBuf::from)
    }

    pub fn all(folder: &Path) -> Vec<Self> {
        let entries = fs::read_dir(folder).into_iter().flatten().flatten();
        let mut found: Vec<Self> =
            entries.filter_map(|entry| Self::get(folder, &entry.file_name().to_string_lossy())).collect();
        found.sort_by(|a, b| a.package.cmp(&b.package));
        found
    }

    pub fn get(folder: &Path, package: &str) -> Option<Self> {
        if !record_name(package) {
            return None;
        }
        let record: Self = serde_json::from_slice(&fs::read(folder.join(package)).ok()?).ok()?;
        (record.package == package).then_some(record)
    }

    pub fn save(&self, folder: &Path) -> Result<()> {
        ensure!(record_name(&self.package), "not a package name: {:?}", self.package);
        fs::create_dir_all(folder)?;
        let new = folder.join(format!(".{}.new", self.package));
        let mut file = fs::File::create(&new)?;
        file.write_all(&serde_json::to_vec_pretty(self)?)?;
        file.sync_all()?;
        Ok(fs::rename(new, folder.join(&self.package))?)
    }

    pub fn forget(folder: &Path, package: &str) {
        if record_name(package) {
            let _ = fs::remove_file(folder.join(package));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_record_comes_back_as_it_was() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let folder = dir.path().join("files");
        let record = Record { package: "notes".into(), version: "1:2".into(), since: 5, ..Record::default() };
        record.save(&folder)?;
        assert_eq!(Record::all(&folder), std::slice::from_ref(&record));
        assert!(Record { package: "../x".into(), ..record }.save(&folder).is_err());
        Record::forget(&folder, "notes");
        assert!(Record::all(&folder).is_empty());
        Ok(())
    }

    #[test]
    fn a_package_name_is_never_something_else() {
        assert!(package_name("libstdc++6") && package_name("0ad"));
        for bad in ["-y", "a", "a/b", "a=1", "A", "a b", "", "../x", ".x"] {
            assert!(!package_name(bad), "{bad}");
        }
    }
}
