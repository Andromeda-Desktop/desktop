//! Snaps, as a third place for an app where snapd is set up. snapd does everything itself and asks for the password with
//! polkit; this is a small client for its socket.

use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::{Context, Result};
use libflatpak::gio::Cancellable;
use libflatpak::gio::prelude::CancellableExt;
use serde_json::{Value, json};

use crate::flatpak::Failure;

/// A search goes to the Snap Store and back.
const TIMEOUT: Duration = Duration::from_secs(20);
/// A call that asks for the password waits for the person.
const PROMPT: Duration = Duration::from_secs(300);
const POLL: Duration = Duration::from_millis(300);
const MAX_ANSWER: u64 = 32 * 1024 * 1024;

/// A snap that holds an app.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Snap {
    pub name: String,
    pub version: String,
    pub publisher: String,
    /// The Snap Store checked the publisher.
    pub verified: bool,
    /// Bytes to download, or on disk for one that is here.
    pub bytes: u64,
    /// Confined like a Flatpak app; a "classic" snap can do what the account can.
    pub sandboxed: bool,
    /// `AppStream` ids.
    pub ids: Vec<String>,
    /// Its desktop file without ".desktop"; only of a snap that is here.
    pub launch: String,
}

fn socket() -> PathBuf {
    // The variable is only for tests.
    std::env::var_os("ANDROMEDA_STORE_SNAPD").map_or_else(|| "/run/snapd.socket".into(), PathBuf::from)
}

/// Snaps are set up on this computer.
pub fn is_here() -> bool {
    socket().exists()
}

/// One request; HTTP 1.0, so the answer is whole when the socket closes.
fn ask(method: &str, path: &str, body: Option<&Value>) -> Result<Value> {
    let mut stream = UnixStream::connect(socket()).context("snapd")?;
    stream.set_read_timeout(Some(if body.is_some() { PROMPT } else { TIMEOUT }))?;
    let body = body.map(Value::to_string).unwrap_or_default();
    write!(
        stream,
        "{method} {path} HTTP/1.0\r\nHost: localhost\r\nX-Allow-Interaction: true\r\n\
         Content-Type: application/json\r\nContent-Length: {}\r\n\r\n{body}",
        body.len()
    )?;
    let mut answer = String::new();
    stream.take(MAX_ANSWER).read_to_string(&mut answer).map_err(|e| match e.kind() {
        std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut => {
            Failure::error("timeout", "snapd did not answer in time")
        }
        _ => anyhow::Error::new(e).context("snapd"),
    })?;
    let (_, json) = answer.split_once("\r\n\r\n").context("snapd: no answer")?;
    let answer: Value = serde_json::from_str(json).context("snapd's answer")?;
    if answer["type"] == "error" {
        return Err(trouble(&answer["result"]));
    }
    Ok(answer)
}

/// The person closed the password dialog.
#[derive(Debug)]
pub struct Dismissed;

impl std::fmt::Display for Dismissed {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("the password was not given")
    }
}

impl std::error::Error for Dismissed {}

fn trouble(result: &Value) -> anyhow::Error {
    let message = result["message"].as_str().unwrap_or_default().to_owned();
    let reason = match result["kind"].as_str().unwrap_or_default() {
        "auth-cancelled" => return Dismissed.into(),
        "login-required" => "denied",
        "network-timeout" => "timeout",
        "dns-failure" => "network",
        "snap-not-found" | "snap-not-installed" => "gone",
        "snap-change-conflict" => "busy",
        "insufficient-disk-space" => "space",
        _ => "other",
    };
    Failure::error(reason, message)
}

fn plain(id: &str) -> String {
    andromeda_packages::plain(id)
}

fn read(row: &Value, size: &str) -> Option<Snap> {
    let text = |value: &Value| value.as_str().unwrap_or_default().to_owned();
    // Only apps, and none that is still made for developers.
    if row["type"] != "app" || !matches!(row["confinement"].as_str(), Some("strict" | "classic")) {
        return None;
    }
    let publisher = &row["publisher"];
    // A snap can bring several programs; the one with its own name is the app.
    let programs = row["apps"].as_array().map(Vec::as_slice).unwrap_or_default();
    let main = programs.iter().find(|a| a["name"] == row["name"] && a["desktop-file"].is_string());
    let main = main.or_else(|| programs.iter().find(|a| a["desktop-file"].is_string()));
    let file = main.and_then(|a| Path::new(a["desktop-file"].as_str()?).file_stem()?.to_str()).unwrap_or_default();
    Some(Snap {
        name: text(&row["name"]),
        version: text(&row["version"]),
        publisher: text(&publisher["display-name"]),
        verified: matches!(publisher["validation"].as_str(), Some("verified" | "starred")),
        bytes: row[size].as_u64().unwrap_or(0),
        sandboxed: row["confinement"] == "strict",
        ids: row["common-ids"].as_array().into_iter().flatten().filter_map(Value::as_str).map(plain).collect(),
        launch: file.to_owned(),
    })
}

/// The snap that holds the app `id`, from the Snap Store. Blocking.
pub fn find(id: &str) -> Result<Option<Snap>> {
    // An id has only letters, digits, ".", "-" and "_" (catalogue::valid_id).
    let answer = ask("GET", &format!("/v2/find?common-id={id}"), None);
    let answer = match answer {
        Err(e) if crate::flatpak::reason(&e) == "gone" => return Ok(None),
        other => other?,
    };
    let snaps: Vec<Snap> =
        answer["result"].as_array().into_iter().flatten().filter_map(|row| read(row, "download-size")).collect();
    Ok(pick(snaps, id))
}

/// Several snaps can name the same app; one from a checked publisher counts first.
fn pick(snaps: Vec<Snap>, id: &str) -> Option<Snap> {
    let mut fitting: Vec<Snap> = snaps.into_iter().filter(|s| s.ids.contains(&plain(id))).collect();
    fitting.sort_by_key(|s| !s.verified);
    fitting.into_iter().next()
}

/// The snaps on this computer that hold an app. Blocking.
pub fn installed() -> Result<Vec<Snap>> {
    let answer = ask("GET", "/v2/snaps", None)?;
    let rows = answer["result"].as_array().into_iter().flatten();
    Ok(rows.filter_map(|row| read(row, "installed-size")).filter(|s| !s.ids.is_empty()).collect())
}

/// Installs or removes a snap, and returns when it is done. `progress` gets bytes. Blocking.
pub fn change(snap: &Snap, install: bool, cancel: &Cancellable, progress: impl Fn(u64, u64)) -> Result<()> {
    let mut wish = json!({ "action": if install { "install" } else { "remove" } });
    if install && !snap.sandboxed {
        wish["classic"] = true.into();
    }
    let answer = ask("POST", &format!("/v2/snaps/{}", snap.name), Some(&wish))?;
    let change = answer["change"].as_str().context("snapd named no change")?.to_owned();
    let mut stopping = false;
    loop {
        std::thread::sleep(POLL);
        if cancel.is_cancelled() && !stopping {
            stopping = true;
            if let Err(e) = ask("POST", &format!("/v2/changes/{change}"), Some(&json!({ "action": "abort" }))) {
                log::warn!("snapd goes on: {e:#}");
            }
        }
        let now = ask("GET", &format!("/v2/changes/{change}"), None)?;
        let now = &now["result"];
        if let Some((done, total)) = download(now) {
            progress(done, total);
        }
        if now["ready"] == true {
            return match now["err"].as_str() {
                Some(e) if !e.is_empty() => Err(Failure::error("other", e)),
                _ => Ok(()),
            };
        }
    }
}

/// Bytes of the downloads of a change, with the parts that the snap needs.
fn download(change: &Value) -> Option<(u64, u64)> {
    let tasks = change["tasks"].as_array()?.iter().filter(|t| t["kind"] == "download-snap");
    // A download that did not start yet counts its size as 1.
    let of = |task: &Value, key: &str| task["progress"][key].as_u64().filter(|n| *n > 1);
    let (done, total) = tasks.fold((0, 0), |(done, total), task| {
        let all = of(task, "total").unwrap_or(0);
        (done + of(task, "done").unwrap_or(0).min(all), total + all)
    });
    (total > 0).then_some((done, total))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn row(name: &str, confinement: &str, validation: &str) -> Value {
        json!({
            "type": "app", "name": name, "version": "3.2", "confinement": confinement, "download-size": 500,
            "publisher": { "display-name": "Somebody", "validation": validation },
            "common-ids": ["org.gimp.GIMP"],
            "apps": [{ "name": "help" }, { "name": "gimp", "desktop-file": "/var/lib/snapd/desktop/applications/gimp_gimp.desktop" }],
        })
    }

    #[test]
    fn the_checked_publisher_of_an_app_counts_first() {
        let rows = [row("gimp-x", "strict", "unproven"), row("gimp", "classic", "verified"), row("g", "devmode", "")];
        let snaps: Vec<Snap> = rows.iter().filter_map(|r| read(r, "download-size")).collect();
        assert_eq!(snaps.len(), 2, "one for developers is left out");
        let found = pick(snaps.clone(), "org.gimp.GIMP.desktop").unwrap();
        assert_eq!((found.name.as_str(), found.sandboxed, found.bytes), ("gimp", false, 500));
        assert_eq!(found.launch, "gimp_gimp");
        assert_eq!(pick(snaps, "org.gimp.Other"), None);
    }

    #[test]
    fn a_change_counts_only_downloads() {
        let change = json!({ "tasks": [
            { "kind": "download-snap", "progress": { "done": 30, "total": 100 } },
            { "kind": "download-snap", "progress": { "done": 0, "total": 1 } },
            { "kind": "mount-snap", "progress": { "done": 7, "total": 9 } },
        ] });
        assert_eq!(download(&change), Some((30, 100)));
        assert_eq!(download(&json!({ "tasks": [] })), None);
    }

    #[test]
    fn a_closed_password_dialog_is_no_failure() {
        assert!(trouble(&json!({ "kind": "auth-cancelled", "message": "x" })).is::<Dismissed>());
        assert_eq!(crate::flatpak::reason(&trouble(&json!({ "kind": "dns-failure", "message": "x" }))), "network");
    }
}
