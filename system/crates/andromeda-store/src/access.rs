//! What a person takes away from an app: Flatpak's own override file, which `flatpak override --user` and Flatseal
//! write too. Only taking away: nothing here gives an app more than its makers asked for.

use std::fs;
use std::path::Path;

use anyhow::{Context, Result, bail};
use libflatpak::glib::{KeyFile, KeyFileFlags};

use crate::catalogue::valid_id;
use crate::flatpak::permissions;

const CONTEXT: &str = "Context";
const FALLBACK: &str = "fallback-x11";
/// The words for one service on a bus, and the group each stands in.
const POLICIES: [(&str, &str); 2] = [("talk", "Session Bus Policy"), ("system", "System Bus Policy")];
const KEYS: [&str; 5] = ["shared", "filesystems", "devices", "sockets", "features"];

/// Where a permission word ("files:home:ro", "network", …) stands in the file: its key and its value there.
fn entry(word: &str) -> Option<(&'static str, &str)> {
    match word.split_once(':') {
        None if word == "network" => Some(("shared", "network")),
        Some(("files", place)) => Some(("filesystems", place.strip_suffix(":ro").unwrap_or(place))),
        Some(("devices", device)) => Some(("devices", device)),
        Some(("sockets", socket)) => Some(("sockets", socket)),
        Some(("features", feature)) => Some(("features", feature)),
        Some(("bus", "session")) => Some(("sockets", "session-bus")),
        Some(("bus", "system")) => Some(("sockets", "system-bus")),
        _ => None,
    }
    // A value with a list separator would become two.
    .filter(|(_, value)| !value.is_empty() && !value.contains([';', '\n', '!']))
}

/// The word of a key and a value, the other way round.
fn word(key: &str, value: &str) -> String {
    match (key, value) {
        ("shared", _) => value.to_owned(),
        ("filesystems", _) => format!("files:{}", value.split(':').next().unwrap_or(value)),
        ("sockets", "session-bus") => "bus:session".to_owned(),
        ("sockets", "system-bus") => "bus:system".to_owned(),
        _ => format!("{key}:{value}"),
    }
}

/// The values of a list as they stand in the file, escapes included, so that writing them back changes nothing.
fn list(file: &KeyFile, key: &str) -> Vec<String> {
    let raw = file.value(CONTEXT, key).map(|v| v.to_string()).unwrap_or_default();
    let mut values = vec![String::new()];
    let mut escaped = false;
    for c in raw.chars() {
        if c == ';' && !escaped {
            values.push(String::new());
        } else if let Some(value) = values.last_mut() {
            value.push(c);
        }
        escaped = c == '\\' && !escaped;
    }
    values.retain(|v| !v.is_empty());
    values
}

fn open(overrides: &Path, id: &str) -> Result<KeyFile> {
    if !valid_id(id) {
        bail!("not an app id: {id:?}");
    }
    let (file, path) = (KeyFile::new(), overrides.join(id));
    if path.exists() {
        file.load_from_file(&path, KeyFileFlags::KEEP_COMMENTS).with_context(|| path.display().to_string())?;
    }
    Ok(file)
}

/// The permission words taken from the app `id`, without ":ro". Blocking.
pub fn refused(overrides: &Path, id: &str) -> Result<Vec<String>> {
    let file = open(overrides, id)?;
    let mut out: Vec<String> = KEYS
        .iter()
        .flat_map(|key| {
            let taken = list(&file, key);
            let taken = taken.iter().filter_map(|v| v.strip_prefix('!')).filter(|v| *v != FALLBACK);
            taken.map(|v| word(key, v)).collect::<Vec<_>>()
        })
        .collect();
    for (word, group) in POLICIES {
        if let Ok(names) = file.keys(group) {
            let taken = names.iter().filter(|n| file.string(group, n).is_ok_and(|p| p == "none"));
            out.extend(taken.map(|n| format!("{word}:{n}")));
        }
    }
    Ok(out)
}

/// What another tool gave the app `id` on top, or every app: Flatpak and Flatseal write it into the same files.
/// Blocking.
pub fn granted(overrides: &Path, id: &str) -> Vec<String> {
    let mut out = Vec::new();
    for name in ["global", id] {
        let file = KeyFile::new();
        if file.load_from_file(overrides.join(name), KeyFileFlags::NONE).is_ok() {
            out.extend(permissions(&file));
        }
    }
    out
}

/// Takes the permission `word` from the app `id`, or gives it back. What else the file says stays. Blocking.
pub fn refuse(overrides: &Path, id: &str, word: &str, refuse: bool) -> Result<()> {
    let file = open(overrides, id)?;
    let service = word
        .split_once(':')
        .and_then(|(kind, name)| POLICIES.iter().find(|(word, _)| *word == kind).map(|(_, group)| (*group, name)));
    if let Some((group, name)) = service {
        // A name can stand for all below it: "org.kde.*".
        if !valid_id(name.strip_suffix(".*").unwrap_or(name)) {
            bail!("not a bus name: {name:?}");
        }
        if refuse {
            file.set_string(group, name, "none");
        } else if file.has_key(group, name).unwrap_or(false) {
            file.remove_key(group, name)?;
        }
    } else {
        let (key, value) = entry(word).with_context(|| format!("not a permission: {word:?}"))?;
        let mut values = list(&file, key);
        // An app can have X11 under two names, and the second one gives it where Wayland is missing.
        let both: &[&str] = if word == "sockets:x11" { &[value, FALLBACK] } else { &[value] };
        // What another tool gave stays in front, for the day it is given back: the last word on a value counts.
        values.retain(|v| !v.strip_prefix('!').is_some_and(|v| both.contains(&v.split(':').next().unwrap_or(v))));
        if refuse {
            values.extend(both.iter().map(|v| format!("!{v}")));
        }
        if !values.is_empty() {
            file.set_value(CONTEXT, key, &format!("{};", values.join(";")));
        } else if file.has_key(CONTEXT, key).unwrap_or(false) {
            file.remove_key(CONTEXT, key)?;
        }
    }
    fs::create_dir_all(overrides).with_context(|| overrides.display().to_string())?;
    file.save_to_file(overrides.join(id)).with_context(|| format!("the overrides of {id}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_permission_goes_and_comes_back_and_the_rest_stays() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let dir = tmp.path().join("overrides");
        let id = "org.a.A";
        assert!(refused(&dir, id)?.is_empty());
        fs::create_dir_all(&dir)?;
        fs::write(dir.join(id), "[Context]\nfilesystems=xdg-music/a\\;b;host;\n[Environment]\nLANG=C\n")?;
        for word in ["files:host", "network", "devices:all", "bus:session", "talk:org.freedesktop.Flatpak"] {
            refuse(&dir, id, word, true)?;
        }
        let text = fs::read_to_string(dir.join(id))?;
        assert!(
            text.contains("filesystems=xdg-music/a\\;b;host;!host;") && text.contains("shared=!network;"),
            "{text}"
        );
        assert!(text.contains("sockets=!session-bus;") && text.contains("org.freedesktop.Flatpak=none"), "{text}");
        assert!(text.contains("LANG=C"), "what another program wrote stays");
        let taken = ["network", "files:host", "devices:all", "bus:session", "talk:org.freedesktop.Flatpak"];
        assert_eq!(refused(&dir, id)?, taken);
        fs::write(dir.join("global"), "[Context]\nsockets=pulseaudio;\n")?;
        assert_eq!(granted(&dir, id), ["sockets:pulseaudio", "files:host", "files:xdg-music/a;b"], "from other tools");

        refuse(&dir, id, "files:host:ro", false)?;
        refuse(&dir, id, "network", false)?;
        refuse(&dir, id, "talk:org.freedesktop.Flatpak", false)?;
        let text = fs::read_to_string(dir.join(id))?;
        assert!(text.contains("filesystems=xdg-music/a\\;b;host;\n") && !text.contains("shared"), "{text}");
        assert_eq!(refused(&dir, id)?, ["devices:all", "bus:session"]);
        Ok(())
    }

    #[test]
    fn every_permission_of_an_offer_can_be_taken() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        let id = "org.a.A";
        let words = [
            "files:xdg-run/pipewire-0",
            "sockets:pulseaudio",
            "sockets:x11",
            "features:bluetooth",
            "talk:org.freedesktop.secrets",
            "talk:org.kde.*",
            "system:org.freedesktop.UDisks2",
        ];
        for word in words {
            refuse(tmp.path(), id, word, true)?;
        }
        assert_eq!(refused(tmp.path(), id)?, words);
        let text = fs::read_to_string(tmp.path().join(id))?;
        assert!(text.contains("sockets=!pulseaudio;!x11;!fallback-x11;"), "{text}");
        assert!(text.contains("[System Bus Policy]\norg.freedesktop.UDisks2=none"), "{text}");
        for word in words {
            refuse(tmp.path(), id, word, false)?;
        }
        assert!(refused(tmp.path(), id)?.is_empty());
        assert!(!fs::read_to_string(tmp.path().join(id))?.contains('!'));
        Ok(())
    }

    #[test]
    fn nothing_but_a_permission_gets_into_the_file() {
        let tmp = tempfile::tempdir().unwrap();
        for word in [
            "",
            "files:",
            "files:home;host",
            "files:!home",
            "shared:ipc",
            "network:x",
            "talk:a b.c",
            "talk:x",
            "talk:*",
            "system:x",
        ] {
            assert!(refuse(tmp.path(), "org.a.A", word, true).is_err(), "{word}");
        }
        assert!(refuse(tmp.path(), "../a", "network", true).is_err());
        assert!(!tmp.path().join("org.a.A").exists());
    }
}
