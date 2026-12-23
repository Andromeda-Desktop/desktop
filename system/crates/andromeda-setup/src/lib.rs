//! A whole desktop setup as one file or folder.

pub mod compare;
pub mod file;
pub mod filter;
pub mod gather;
pub mod picture;
pub mod scopes;

use serde::Serialize;

pub const FORMAT: i64 = 1;

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Part {
    Look,
    Desktop,
    Input,
    App,
    Machine,
    System,
    Command,
}

impl Part {
    pub const ALL: [Part; 7] =
        [Part::Look, Part::Desktop, Part::Input, Part::App, Part::Machine, Part::System, Part::Command];
    /// Parts tied to this computer, and commands, are exported only when named.
    pub const DEFAULT: [Part; 4] = [Part::Look, Part::Desktop, Part::Input, Part::App];

    pub const fn name(self) -> &'static str {
        match self {
            Part::Look => "look",
            Part::Desktop => "desktop",
            Part::Input => "input",
            Part::App => "app",
            Part::Machine => "machine",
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
            Part::Machine => "This computer",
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
        }
    }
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
}

impl std::fmt::Display for Fail {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Fail {}
