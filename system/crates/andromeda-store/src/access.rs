//! What a person takes away from an app: Flatpak's own override file, which `flatpak override --user` and Flatseal
//! write too. Only taking away: nothing here gives an app more than its makers asked for.

use std::fs;
use std::path::Path;

use anyhow::{Context, Result, bail};
use libflatpak::glib::{KeyFile, KeyFileFlags};

use crate::catalogue::valid_id;

const CONTEXT: &str = "Context";
const POLICY: &str = "Session Bus Policy";

/// Where a permission word ("files:home:ro", "network", …) stands in the file: its key and its value there.
fn entry(word: &str) -> Option<(&'static str, &str)> {
    match word.split_once(':') {
        None if word == "network" => Some(("shared", "network")),
        Some(("files", place)) => Some(("filesystems", place.strip_suffix(":ro").unwrap_or(place))),
        Some(("devices", device)) => Some(("devices", device)),
        Some(("sockets", socket)) => Some(("sockets", socket)),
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
    let mut out: Vec<String> = ["shared", "filesystems", "devices", "sockets"]
        .iter()
        .flat_map(|key| {
            let taken = list(&file, key);
            taken.iter().filter_map(|v| v.strip_prefix('!')).map(|v| word(key, v)).collect::<Vec<_>>()
        })
        .collect();
    if let Ok(names) = file.keys(POLICY) {
        let taken = names.iter().filter(|n| file.string(POLICY, n).is_ok_and(|p| p == "none"));
        out.extend(taken.map(|n| format!("talk:{n}")));
    }
    Ok(out)
}

/// Takes the permission `word` from the app `id`, or gives it back. What else the file says stays. Blocking.
pub fn refuse(overrides: &Path, id: &str, word: &str, refuse: bool) -> Result<()> {
    let file = open(overrides, id)?;
    if let Some(name) = word.strip_prefix("talk:") {
        if !valid_id(name) {
            bail!("not a bus name: {name:?}");
        }
        if refuse {
            file.set_string(POLICY, name, "none");
        } else if file.has_key(POLICY, name).unwrap_or(false) {
            file.remove_key(POLICY, name)?;
        }
    } else {
        let (key, value) = entry(word).with_context(|| format!("not a permission: {word:?}"))?;
        let mut values = list(&file, key);
        values.retain(|v| v.trim_start_matches('!').split(':').next() != Some(value));
        if refuse {
            values.push(format!("!{value}"));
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
        assert!(text.contains("filesystems=xdg-music/a\\;b;!host;") && text.contains("shared=!network;"), "{text}");
        assert!(text.contains("sockets=!session-bus;") && text.contains("org.freedesktop.Flatpak=none"), "{text}");
        assert!(text.contains("LANG=C"), "what another program wrote stays");
        let taken = ["network", "files:host", "devices:all", "bus:session", "talk:org.freedesktop.Flatpak"];
        assert_eq!(refused(&dir, id)?, taken);

        refuse(&dir, id, "files:host:ro", false)?;
        refuse(&dir, id, "network", false)?;
        refuse(&dir, id, "talk:org.freedesktop.Flatpak", false)?;
        let text = fs::read_to_string(dir.join(id))?;
        assert!(text.contains("filesystems=xdg-music/a\\;b;\n") && !text.contains("shared"), "{text}");
        assert_eq!(refused(&dir, id)?, ["devices:all", "bus:session"]);
        Ok(())
    }

    #[test]
    fn nothing_but_a_permission_gets_into_the_file() {
        let tmp = tempfile::tempdir().unwrap();
        for word in ["", "files:", "files:home;host", "files:!home", "shared:ipc", "network:x", "talk:a b.c", "talk:x"]
        {
            assert!(refuse(tmp.path(), "org.a.A", word, true).is_err(), "{word}");
        }
        assert!(refuse(tmp.path(), "../a", "network", true).is_err());
        assert!(!tmp.path().join("org.a.A").exists());
    }
}
