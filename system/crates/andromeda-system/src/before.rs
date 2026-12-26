//! What a backend had before an automatic hold changed it. It is stored: UPower and the Wi-Fi drivers keep our value
//! when this daemon restarts inside a hold, and the new daemon must not take that value for the one from before.

use std::collections::BTreeMap;
use std::path::PathBuf;

use serde::{Deserialize, Serialize};

use crate::sleep_report::boot_id;

#[derive(Clone, Debug, Default, Deserialize, PartialEq, Serialize)]
#[serde(default)]
struct Stored {
    /// UPower keeps the charge limit when the computer restarts, so this counts in later boots too.
    charge_limit: Option<bool>,
    /// The boot of `wifi_power_save`: in a new one each driver starts with its own value.
    boot: String,
    /// By interface.
    wifi_power_save: BTreeMap<String, bool>,
}

/// An entry is there while the backend may still have a value that a hold set.
pub struct Before {
    path: PathBuf,
    stored: Stored,
}

impl Before {
    /// Loads what an earlier run left at `path`; an unreadable file counts as empty.
    pub fn load(path: PathBuf) -> Self {
        let mut stored = match std::fs::read_to_string(&path) {
            Ok(text) => toml::from_str(&text).unwrap_or_else(|e| {
                log::warn!("{}: {e}", path.display());
                Stored::default()
            }),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Stored::default(),
            Err(e) => {
                log::warn!("{}: {e}", path.display());
                Stored::default()
            }
        };
        if stored.boot != boot_id() {
            stored.wifi_power_save.clear();
        }
        Self { path, stored }
    }

    pub fn charge_limit(&self) -> Option<bool> {
        self.stored.charge_limit
    }

    pub fn set_charge_limit(&mut self, before: Option<bool>) {
        self.change(|s| s.charge_limit = before);
    }

    pub fn wifi_power_save(&self) -> &BTreeMap<String, bool> {
        &self.stored.wifi_power_save
    }

    /// Keeps the value each interface has `now`, except where the value from before the hold is known already.
    pub fn keep_wifi_power_save(&mut self, now: BTreeMap<String, bool>) {
        self.change(|s| {
            s.boot = boot_id();
            for (interface, on) in now {
                s.wifi_power_save.entry(interface).or_insert(on);
            }
        });
    }

    pub fn forget_wifi_power_save(&mut self) {
        self.change(|s| s.wifi_power_save.clear());
    }

    /// A failed write keeps the change for this run only.
    fn change(&mut self, change: impl FnOnce(&mut Stored)) {
        let old = self.stored.clone();
        change(&mut self.stored);
        if self.stored == old {
            return;
        }
        let tmp = self.path.with_extension("tmp");
        let written = toml::to_string(&self.stored)
            .map_err(std::io::Error::other)
            .and_then(|text| std::fs::write(&tmp, text))
            .and_then(|()| std::fs::rename(&tmp, &self.path));
        if let Err(e) = written {
            log::warn!("{}: {e}", self.path.display());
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
        let mut before = Before::load(path.clone());
        before.keep_wifi_power_save(map(&[("wlan0", false), ("wlan1", true)]));

        // The hold turned both on, the daemon restarts, and a third interface came.
        let mut before = Before::load(path.clone());
        before.keep_wifi_power_save(map(&[("wlan0", true), ("wlan1", true), ("wlan2", false)]));
        assert_eq!(before.wifi_power_save(), &map(&[("wlan0", false), ("wlan1", true), ("wlan2", false)]));

        before.set_charge_limit(Some(false));
        let text = std::fs::read_to_string(&path).unwrap().replace(&boot_id(), "another-boot");
        std::fs::write(&path, text).unwrap();
        let before = Before::load(path.clone());
        assert!(before.wifi_power_save().is_empty());
        assert_eq!(before.charge_limit(), Some(false), "UPower keeps the limit over a boot");
        std::fs::remove_file(path).unwrap();
    }
}
