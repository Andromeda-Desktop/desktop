//! Shared with andromeda-update-helper: the Arch news feed and its read token.

const _: () = assert!(
    cfg!(feature = "arch") as u8
        + cfg!(feature = "apt") as u8
        + cfg!(feature = "dnf") as u8
        + cfg!(feature = "zypper") as u8
        == 1,
    "enable exactly one package backend feature: arch, apt, dnf or zypper"
);

pub mod history;
pub mod news;
pub mod repo;
#[cfg(any(feature = "dnf", feature = "zypper"))]
pub mod rpm;
