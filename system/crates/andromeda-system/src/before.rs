//! What a backend had before an automatic hold changed it. It is stored: UPower and the Wi-Fi drivers keep our value
//! when this daemon restarts inside a hold, and the new daemon must not take that value for the one from before.

use std::collections::BTreeMap;
use std::path::PathBuf;

use serde::Serialize;

use crate::sleep_report::boot_id;
use crate::store::{self, Parsed, StateFile, Written};

#[derive(Clone, Debug, Default, PartialEq, Serialize)]
struct Stored {
    /// UPower keeps the charge limit when the computer restarts, so this counts in later boots too.
    charge_limit: Option<bool>,
    /// The boot of `wifi_power_save`: in a new one each driver starts with its own value.
    boot: String,
    /// By interface.
    wifi_power_save: BTreeMap<String, bool>,
}

fn parse(bytes: &[u8]) -> Parsed<Stored> {
    let table = match store::toml_table(bytes) {
        Ok(table) => table,
        Err(why) => return Parsed::Damaged(why),
    };
    let mut stored = Stored::default();
    let mut bad = Vec::new();
    if let Some(value) = table.get("charge_limit") {
        match value.as_bool() {
            Some(on) => stored.charge_limit = Some(on),
            None => bad.push("charge_limit".to_owned()),
        }
    }
    if let Some(value) = table.get("boot") {
        match value.as_str() {
            Some(boot) => boot.clone_into(&mut stored.boot),
            None => bad.push("boot".to_owned()),
        }
    }
    if let Some(value) = table.get("wifi_power_save") {
        match value.as_table() {
            Some(interfaces) => {
                for (interface, value) in interfaces {
                    match value.as_bool() {
                        Some(on) => _ = stored.wifi_power_save.insert(interface.clone(), on),
                        None => bad.push(format!("wifi_power_save.{interface}")),
                    }
                }
            }
            None => bad.push("wifi_power_save".to_owned()),
        }
    }
    if bad.is_empty() {
        Parsed::Whole(stored)
    } else {
        Parsed::Partial(stored, format!("cannot read {}", bad.join(", ")))
    }
}

/// An entry is there while the backend may still have a value that a hold set.
pub struct Before {
    file: StateFile,
    stored: Stored,
    /// The last awaited write failed: the next change writes again, even when it changes nothing.
    missed: bool,
}

impl Before {
    /// Loads what an earlier run left at `path`.
    pub fn load(path: PathBuf) -> Self {
        let (file, stored) = StateFile::load(path, parse);
        let mut stored = stored.unwrap_or_default();
        if stored.boot != boot_id() {
            stored.wifi_power_save.clear();
        }
        Self { file, stored, missed: false }
    }

    /// Returns once `note` is on disk. When that fails, the writer logs why and the caller goes on: this daemon knows
    /// the value, and a refused hold would help nobody.
    pub async fn ahead(&mut self, note: Option<Written>) {
        if let Some(note) = note {
            self.missed = note.done().await != Ok(true);
        }
    }

    pub fn charge_limit(&self) -> Option<bool> {
        self.stored.charge_limit
    }

    pub fn set_charge_limit(&mut self, before: Option<bool>) -> Option<Written> {
        self.change(|s| s.charge_limit = before)
    }

    pub fn wifi_power_save(&self) -> &BTreeMap<String, bool> {
        &self.stored.wifi_power_save
    }

    /// Keeps the value each interface has `now`, except where the value from before the hold is known already.
    pub fn keep_wifi_power_save(&mut self, now: BTreeMap<String, bool>) -> Option<Written> {
        self.change(|s| {
            s.boot = boot_id();
            for (interface, on) in now {
                s.wifi_power_save.entry(interface).or_insert(on);
            }
        })
    }

    pub fn forget_wifi_power_save(&mut self) {
        self.change(|s| s.wifi_power_save.clear());
    }

    /// The write of a changed note, `None` when nothing changed. A failed write keeps the change for this run only.
    fn change(&mut self, change: impl FnOnce(&mut Stored)) -> Option<Written> {
        let old = self.stored.clone();
        change(&mut self.stored);
        if self.stored == old && !self.missed {
            return None;
        }
        match toml::to_string(&self.stored) {
            Ok(text) => Some(self.file.replace(text.into_bytes())),
            Err(e) => {
                log::warn!("before-holds: {e}");
                None
            }
        }
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn wifi_values_from_before_a_hold_survive_a_restart_but_not_a_boot() {
        let path = std::env::temp_dir().join(format!("andromeda-before-{}.toml", std::process::id()));
        let _ = std::fs::remove_file(&path);
        let map = |entries: &[(&str, bool)]| entries.iter().map(|(n, on)| ((*n).to_owned(), *on)).collect();
        let on_disk = || assert!(store::finish(std::time::Duration::from_secs(10)));
        let mut before = Before::load(path.clone());
        before.keep_wifi_power_save(map(&[("wlan0", false), ("wlan1", true)]));
        on_disk();

        // The hold turned both on, the daemon restarts, and a third interface came.
        let mut before = Before::load(path.clone());
        before.keep_wifi_power_save(map(&[("wlan0", true), ("wlan1", true), ("wlan2", false)]));
        assert_eq!(before.wifi_power_save(), &map(&[("wlan0", false), ("wlan1", true), ("wlan2", false)]));

        before.set_charge_limit(Some(false));
        on_disk();
        let text = std::fs::read_to_string(&path).unwrap().replace(&boot_id(), "another-boot");
        std::fs::write(&path, text).unwrap();
        let before = Before::load(path.clone());
        assert!(before.wifi_power_save().is_empty());
        assert_eq!(before.charge_limit(), Some(false), "UPower keeps the limit over a boot");
        std::fs::remove_file(path).unwrap();
    }
}
