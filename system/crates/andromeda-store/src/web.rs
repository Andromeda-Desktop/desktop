//! The requests the store makes itself. Each names the store and its version, so a service can tell its traffic apart
//! and find whom to write to, as Flathub asks of other stores. Nothing in it is about the person or the computer.
//! (What libflatpak fetches carries Flatpak's own name.)

use std::time::Duration;

/// A release build has the release's version.
const VERSION: &str = match option_env!("ANDROMEDA_VERSION") {
    Some(version) if !version.is_empty() => version,
    _ => env!("CARGO_PKG_VERSION"),
};

/// Follows at most `redirects`: the address one points to was never checked.
pub fn agent(timeout: Duration, redirects: u32) -> ureq::Agent {
    let name = format!("AndromedaStore/{VERSION} (+https://github.com/Andromeda-Desktop/desktop)");
    let config = ureq::Agent::config_builder().timeout_global(Some(timeout)).max_redirects(redirects).user_agent(name);
    config.build().into()
}
