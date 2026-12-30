//! Which windows an agent with access may see and use.

use std::collections::BTreeSet;

use serde_json::Value;

use crate::access::Scope;

/// Apps that keep passwords: no agent gets their windows, whatever the user allowed. Compared without case, with the
/// app id as a whole and with its last part.
const PASSWORD_APPS: [&str; 21] = [
    "1password",
    "authenticator",
    "bitwarden",
    "com.bitwarden.desktop",
    "dashlane",
    "enpass",
    "keepass",
    "keepass2",
    "keepassxc",
    "keeper password manager",
    "keeperpasswordmanager",
    "keyguard",
    "kwalletmanager",
    "kwalletmanager5",
    "lastpass",
    "nordpass",
    "org.gnome.seahorse.application",
    "org.gnome.world.secrets",
    "proton pass",
    "proton-pass",
    "roboform",
];

#[derive(Clone, Debug)]
pub enum Reach {
    /// Every window of its own desktop, where nothing is the user's.
    Own,
    Picked(BTreeSet<String>),
    All,
}

impl Reach {
    pub fn of(scope: &Scope) -> Self {
        match scope {
            Scope::Separate => Self::Own,
            Scope::Windows(ids) => Self::Picked(ids.clone()),
            Scope::All => Self::All,
        }
    }

    /// `window` is an entry of the compositor's list; a dialog comes with the window it belongs to.
    pub fn sees(&self, window: &Value) -> bool {
        match self {
            Self::Own => true,
            Self::Picked(ids) => {
                !keeps_passwords(window)
                    && [&window["id"], &window["parent"]].iter().any(|w| w.as_str().is_some_and(|w| ids.contains(w)))
            }
            Self::All => !keeps_passwords(window),
        }
    }
}

pub fn keeps_passwords(window: &Value) -> bool {
    let app = window["app_id"].as_str().unwrap_or_default().to_lowercase();
    let last = app.rsplit('.').next().unwrap_or_default();
    PASSWORD_APPS.iter().any(|known| *known == app || *known == last)
}
