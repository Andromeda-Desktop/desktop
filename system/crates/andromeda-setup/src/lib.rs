//! A whole desktop setup as one file or folder.

pub mod apps;
pub mod carry;
pub mod compare;
pub mod disk;
pub mod file;
pub mod filter;
pub mod folder;
pub mod gather;
pub mod host;
pub mod own;
pub mod picture;
pub mod plan;
pub mod scopes;
pub mod state;
pub mod steps;
pub mod switch;

use serde::{Deserialize, Serialize};
use std::io;

pub const FORMAT: i64 = 1;
/// The name of a setup that was not given one.
pub const DEFAULT_NAME: &str = "My setup";

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Part {
    Look,
    Desktop,
    Input,
    App,
    Files,
    Machine,
    Apps,
    System,
    Command,
}

impl Part {
    pub const ALL: [Part; 9] = [
        Part::Look,
        Part::Desktop,
        Part::Input,
        Part::App,
        Part::Files,
        Part::Machine,
        Part::Apps,
        Part::System,
        Part::Command,
    ];
    /// What an import or a restore takes unless other parts are picked.
    pub const DEFAULT: [Part; 4] = [Part::Look, Part::Desktop, Part::Input, Part::App];
    /// What an export holds unless other parts are picked.
    pub const EXPORT: [Part; 6] = [Part::Look, Part::Desktop, Part::Input, Part::App, Part::Apps, Part::System];

    pub const fn name(self) -> &'static str {
        match self {
            Part::Look => "look",
            Part::Desktop => "desktop",
            Part::Input => "input",
            Part::App => "app",
            Part::Files => "files",
            Part::Machine => "machine",
            Part::Apps => "apps",
            Part::System => "system",
            Part::Command => "command",
        }
    }

    pub fn from_name(name: &str) -> Option<Part> {
        Part::ALL.into_iter().find(|part| part.name() == name)
    }

    pub const fn title(self) -> &'static str {
        match self {
            Part::Look => "Look",
            Part::Desktop => "Desktop",
            Part::Input => "Input",
            Part::App => "App settings",
            Part::Files => "Your own files",
            Part::Machine => "This computer",
            Part::Apps => "Apps",
            Part::System => "System",
            Part::Command => "Commands",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Reason {
    Private,
    Command,
    Unknown,
    Secret,
    Home,
    TooLarge,
    TooMany,
    NameTooLong,
    Link,
    Special,
    Unreadable,
    MergeMarks,
    Details,
    Unusable,
    NoScreen,
    NeedsPart,
    Missing,
    Derived,
}

impl Reason {
    pub const fn text(self) -> &'static str {
        match self {
            Reason::Private => "private, stays on this computer",
            Reason::Command => "runs a command",
            Reason::Unknown => "not known to this version",
            Reason::Secret => "looks like a password or key",
            Reason::Home => "names your home folder",
            Reason::TooLarge => "too large",
            Reason::TooMany => "too many files",
            Reason::NameTooLong => "file name too long or not readable as text",
            Reason::Link => "is a link",
            Reason::Special => "not a normal file",
            Reason::Unreadable => "cannot be read",
            Reason::MergeMarks => "holds unresolved merge marks",
            Reason::Details => "holds photo details such as the place; save it as PNG or JPEG",
            Reason::Unusable => "has a name a setup cannot hold",
            Reason::NoScreen => "names a screen this computer does not have",
            Reason::NeedsPart => "comes with a part that was not chosen",
            Reason::Missing => "not found",
            Reason::Derived => "follows another setting",
        }
    }
}

/// A size for people, counted in thousands as the desktop counts: `53 MB`, `1.5 KB`, `36 bytes`.
pub fn size(bytes: u64) -> String {
    if bytes < 1000 {
        return format!("{bytes} byte{}", if bytes == 1 { "" } else { "s" });
    }
    let (mut step, mut unit) = (1000, "KB");
    for next in ["MB", "GB", "TB"] {
        if bytes / step < 1000 {
            break;
        }
        (step, unit) = (step * 1000, next);
    }
    if bytes >= 10 * step {
        return format!("{} {unit}", bytes.saturating_add(step / 2) / step);
    }
    let tenths = (bytes + step / 20) / (step / 10);
    match tenths % 10 {
        0 => format!("{} {unit}", tenths / 10),
        part => format!("{}.{part} {unit}", tenths / 10),
    }
}

/// Seconds since the epoch as `2026-12-23T22:00:00Z`.
pub fn utc(seconds: u64) -> String {
    let (days, time) = (seconds / 86_400, seconds % 86_400);
    // Days since 1970-01-01 to a calendar date, counted from 1 March of year 0.
    let day = days + 719_468;
    let era = day / 146_097;
    let of_era = day % 146_097;
    let year_of_era = (of_era - of_era / 1460 + of_era / 36_524 - of_era / 146_096) / 365;
    let of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let shifted = (5 * of_year + 2) / 153;
    let day = of_year - (153 * shifted + 2) / 5 + 1;
    let month = if shifted < 10 { shifted + 3 } else { shifted - 9 };
    let year = year_of_era + era * 400 + u64::from(month <= 2);
    let (hour, minute, second) = (time / 3600, time / 60 % 60, time % 60);
    format!("{year:04}-{month:02}-{day:02}T{hour:02}:{minute:02}:{second:02}Z")
}

#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Serialize)]
pub struct LeftOut {
    pub owner: String,
    pub path: String,
    pub reason: Reason,
}

/// A refusal or failure with a stable code for callers and a plain sentence for people.
#[derive(Debug)]
pub struct Fail {
    pub code: &'static str,
    pub message: String,
    pub hint: &'static str,
    pub exit: u8,
}

impl Fail {
    pub fn new(code: &'static str, message: impl Into<String>, hint: &'static str) -> Fail {
        Fail { code, message: message.into(), hint, exit: 1 }
    }

    pub fn usage(message: impl Into<String>) -> Fail {
        Fail { code: "usage", message: message.into(), hint: "See andromeda-setup --help.", exit: 2 }
    }

    pub fn not_found(message: impl Into<String>) -> Fail {
        Fail { code: "not-found", message: message.into(), hint: "Check the path.", exit: 5 }
    }

    /// What a caller is told of `error`: its own refusal, a full disk, or that something failed.
    pub fn of(error: anyhow::Error) -> Fail {
        let full = |cause: &(dyn std::error::Error + 'static)| {
            cause
                .downcast_ref::<io::Error>()
                .is_some_and(|e| matches!(e.kind(), io::ErrorKind::StorageFull | io::ErrorKind::QuotaExceeded))
        };
        match error.downcast::<Fail>() {
            Ok(fail) => fail,
            Err(error) if error.chain().any(full) => {
                Fail::new("no-space", "There is not enough free space.", "Free some space and try again.")
            }
            Err(error) => Fail::new("failed", format!("{error:#}"), ""),
        }
    }
}

impl std::fmt::Display for Fail {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Fail {}
