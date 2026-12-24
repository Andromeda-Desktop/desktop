//! The language and time zone of a computer, and those a setup asks for.

use crate::{Fail, LeftOut, Reason};
use anyhow::{Context, Result};
use serde::Serialize;
use std::fs::File;
use std::io::{ErrorKind, Read};
use std::path::Path;
use toml::{Table, Value};

/// The values are checked where they are read, so that each one is one plain word of a command line.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct System {
    #[serde(skip_serializing_if = "Option::is_none")]
    language: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    timezone: Option<String>,
}

pub(super) fn locale_name(name: &str) -> bool {
    (2..=40).contains(&name.len()) && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"_.@-".contains(&b))
}

/// A zone never starts with `-`, which a command would take for an option.
pub(super) fn zone_name(name: &str) -> bool {
    let segment = |s: &str| !s.is_empty() && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"_+-".contains(&b));
    !name.starts_with('-') && name.split('/').count() <= 3 && name.split('/').all(segment)
}

fn left_out(path: &str) -> LeftOut {
    LeftOut { owner: "system".to_owned(), path: path.to_owned(), reason: Reason::Unknown }
}

/// The `LANG` of a `locale.conf`; an empty one sets nothing.
fn lang(text: &str) -> Option<&str> {
    let value = text.lines().rev().find_map(|line| line.trim().strip_prefix("LANG="))?;
    let unquoted = ['"', '\''].iter().find_map(|&quote| value.strip_prefix(quote)?.strip_suffix(quote));
    Some(unquoted.unwrap_or(value)).filter(|value| !value.is_empty())
}

fn optional(path: &Path) -> Result<Option<String>> {
    match std::fs::read(path) {
        Ok(bytes) => Ok(Some(String::from_utf8_lossy(&bytes).into_owned())),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(None),
        Err(e) => Err(e).with_context(|| format!("{} cannot be read", path.display())),
    }
}

/// The `LANG` set in `/etc/locale.conf`.
fn language(root: &Path) -> Result<Option<String>> {
    let conf = optional(&root.join("etc/locale.conf"))?.unwrap_or_default();
    Ok(lang(&conf).map(str::to_owned))
}

/// The zone the link `/etc/localtime` leads to; empty when it leads elsewhere. A plain file names no zone.
fn zone(root: &Path) -> Result<Option<String>> {
    let path = root.join("etc/localtime");
    match std::fs::read_link(&path) {
        Ok(target) => {
            let zone = target.to_str().and_then(|target| target.rsplit_once("zoneinfo/"));
            Ok(Some(zone.map_or_else(String::new, |(_, zone)| zone.to_owned())))
        }
        Err(e) if matches!(e.kind(), ErrorKind::NotFound | ErrorKind::InvalidInput) => Ok(None),
        Err(e) => Err(e).with_context(|| format!("{} cannot be read", path.display())),
    }
}

/// A locale name as glibc compares it: its codeset counts by letters and digits only, in any case.
fn compared(name: &str) -> (&str, Option<String>, &str) {
    let (name, modifier) = name.split_at(name.find('@').unwrap_or(name.len()));
    match name.split_once('.') {
        Some((base, codeset)) => {
            let plain = codeset.chars().filter(char::is_ascii_alphanumeric).map(|c| c.to_ascii_lowercase()).collect();
            (base, Some(plain), modifier)
        }
        None => (name, None, modifier),
    }
}

pub(super) fn same_locale(a: &str, b: &str) -> bool {
    compared(a) == compared(b)
}

/// The name as `SUPPORTED` spells it, which goes into a command and so is checked like any other.
fn known_locale(root: &Path, name: &str) -> Result<Option<String>> {
    let supported = optional(&root.join("usr/share/i18n/SUPPORTED"))?.unwrap_or_default();
    let mut names = supported.lines().filter_map(|line| line.split_whitespace().next());
    Ok(names.find(|known| locale_name(known) && same_locale(known, name)).map(str::to_owned))
}

/// A zone file, not one of the folders or tables beside them.
fn known_zone(root: &Path, name: &str) -> Result<bool> {
    let path = root.join("usr/share/zoneinfo").join(name);
    let read = || -> std::io::Result<bool> {
        if !std::fs::metadata(&path)?.is_file() {
            return Ok(false);
        }
        let mut start = Vec::new();
        File::open(&path)?.take(4).read_to_end(&mut start)?;
        Ok(start == b"TZif")
    };
    match read() {
        Ok(known) => Ok(known),
        Err(e) if matches!(e.kind(), ErrorKind::NotFound | ErrorKind::NotADirectory) => Ok(false),
        Err(e) => Err(e).with_context(|| format!("{} cannot be read", path.display())),
    }
}

impl System {
    pub fn language(&self) -> Option<&str> {
        self.language.as_deref()
    }

    pub fn timezone(&self) -> Option<&str> {
        self.timezone.as_deref()
    }

    /// What is set on the computer below `root`; a value a setup cannot hold is left out.
    pub fn read(root: &Path) -> Result<(System, Vec<LeftOut>)> {
        Ok(System::held(language(root)?, zone(root)?))
    }

    /// As `read`, for an export: a value that cannot be read is left out too and does not fail it.
    pub fn listed(root: &Path) -> (System, Vec<LeftOut>) {
        let mut unread = Vec::new();
        let mut value = |read: Result<Option<String>>, path| {
            read.unwrap_or_else(|_| {
                unread.push(LeftOut { reason: Reason::Unreadable, ..left_out(path) });
                None
            })
        };
        let language = value(language(root), "language");
        let timezone = value(zone(root), "timezone");
        let (system, mut refused) = System::held(language, timezone);
        refused.append(&mut unread);
        (system, refused)
    }

    fn held(language: Option<String>, timezone: Option<String>) -> (System, Vec<LeftOut>) {
        let mut refused = Vec::new();
        let mut checked = |value: Option<String>, path, allowed: fn(&str) -> bool| {
            let value = value?;
            if allowed(&value) {
                return Some(value);
            }
            refused.push(left_out(path));
            None
        };
        let language = checked(language, "language", locale_name);
        let timezone = checked(timezone, "timezone", zone_name);
        (System { language, timezone }, refused)
    }

    /// The `[system]` table of a setup file.
    pub fn to_table(&self) -> Table {
        let held = [("language", self.language()), ("timezone", self.timezone())].into_iter();
        held.filter_map(|(key, value)| Some((key.to_owned(), Value::String(value?.to_owned())))).collect()
    }

    /// Refuses a `[system]` table that holds more than a language and a time zone as text.
    pub fn check_table(table: &Table) -> Result<(), Fail> {
        let bad = |message: &str| Fail::new("bad-setup", message, "Export the setup again.");
        for (key, value) in table {
            if !["language", "timezone"].contains(&key.as_str()) {
                return Err(bad("The system table of the setup holds a setting that is not known."));
            }
            if !value.is_str() {
                return Err(bad("The language or time zone of the setup is not text."));
            }
        }
        Ok(())
    }

    /// The values of a stranger's `[system]` table that a setup of this computer may pass on.
    pub fn carried(table: &Table) -> Table {
        let allowed = |key: &str, name: &str| match key {
            "language" => locale_name(name),
            "timezone" => zone_name(name),
            _ => false,
        };
        let held = table.iter().filter(|(key, value)| value.as_str().is_some_and(|name| allowed(key, name)));
        held.map(|(key, value)| (key.clone(), value.clone())).collect()
    }

    /// The `[system]` table of a setup file, which is a stranger's: only what the computer below `root` knows is taken.
    pub fn from_table(table: &Table, root: &Path) -> Result<(System, Vec<LeftOut>)> {
        System::check_table(table)?;
        let mut system = System::default();
        let mut refused = Vec::new();
        for (key, name) in table.iter().filter_map(|(key, value)| Some((key.as_str(), value.as_str()?))) {
            match key {
                "language" => {
                    let known = if locale_name(name) { known_locale(root, name)? } else { None };
                    if known.is_none() {
                        refused.push(left_out("language"));
                    }
                    system.language = known;
                }
                "timezone" => {
                    if zone_name(name) && known_zone(root, name)? {
                        system.timezone = Some(name.to_owned());
                    } else {
                        refused.push(left_out("timezone"));
                    }
                }
                _ => {}
            }
        }
        Ok((system, refused))
    }
}
