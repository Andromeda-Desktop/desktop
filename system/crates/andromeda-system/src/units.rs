//! Failed systemd units for `per = "unit"` rules, from the system and the user manager.

use zbus::Connection;

pub const SYSTEMD: &str = "org.freedesktop.systemd1";
pub const MANAGER_PATH: &str = "/org/freedesktop/systemd1";
pub const MANAGER: &str = "org.freedesktop.systemd1.Manager";

/// One row of `ListUnitsFiltered`.
type UnitRow =
    (String, String, String, String, String, String, zbus::OwnedObjectPath, u32, String, zbus::OwnedObjectPath);

/// Whether a failed unit counts as a failed service: apps launched as units (`app-*`, and the scope snapd makes for an
/// app) exit with errors as apps do.
pub fn counts(unit: &str) -> bool {
    let snap = unit.starts_with("snap.") && matches!(unit.rsplit_once('.'), Some((_, "scope")));
    !snap && !unit.starts_with("app-")
}

/// Lets the processes of a frozen unit run again.
pub async fn thaw(conn: &Connection, unit: &str) -> zbus::Result<()> {
    conn.call_method(Some(SYSTEMD), MANAGER_PATH, Some(MANAGER), "ThawUnit", &(unit,)).await.map(drop)
}

/// Asks systemd to emit unit signals (`UnitNew`, `UnitRemoved`, ...); call once per connection.
pub async fn subscribe(conn: &Connection) -> zbus::Result<()> {
    conn.call_method(Some(SYSTEMD), MANAGER_PATH, Some(MANAGER), "Subscribe", &()).await.map(drop)
}

/// The failed units of one manager; user units get a `user ` prefix, so both managers fit one instance list.
pub async fn failed(conn: &Connection, user: bool) -> zbus::Result<Vec<String>> {
    let reply =
        conn.call_method(Some(SYSTEMD), MANAGER_PATH, Some(MANAGER), "ListUnitsFiltered", &(vec!["failed"],)).await?;
    let rows: Vec<UnitRow> = reply.body().deserialize()?;
    let prefix = if user { "user " } else { "" };
    Ok(rows.into_iter().map(|r| r.0).filter(|u| counts(u)).map(|u| format!("{prefix}{u}")).collect())
}

#[cfg(test)]
mod tests {
    use super::counts;

    #[test]
    fn apps_are_no_services() {
        assert!(!counts("app-firefox@1.service"));
        assert!(!counts("snap.firefox.firefox-3f1c0a5e.scope"));
        assert!(counts("snap.cups.cupsd.service"));
        assert!(counts("pipewire.service"));
    }
}
