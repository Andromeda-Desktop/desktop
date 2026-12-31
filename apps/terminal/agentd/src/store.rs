use std::{
    collections::{HashMap, HashSet},
    fs::{self, File},
    io,
    path::{Path, PathBuf},
    sync::Mutex,
};

use chrono::Utc;
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use serde_json::{Map, Value};

use crate::runner::McpServer;

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Session {
    pub cwd: PathBuf,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub claude_session_id: Option<String>,
    pub created_at: String,
    pub updated_at: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub mode: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub model: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    #[serde(default, rename = "configOverrides")]
    pub config_overrides: HashMap<String, Value>,
    #[serde(skip)]
    pub mcp_servers: Vec<McpServer>,
    #[serde(skip)]
    pub native: bool,
    /// A newer version's keys.
    #[serde(flatten)]
    pub other: Map<String, Value>,
}

impl Session {
    pub fn new(cwd: PathBuf, mcp_servers: Vec<McpServer>) -> Self {
        let now = Utc::now().to_rfc3339_opts(chrono::SecondsFormat::Millis, true);
        Self {
            cwd,
            claude_session_id: None,
            created_at: now.clone(),
            updated_at: now,
            mode: None,
            model: None,
            title: None,
            config_overrides: HashMap::new(),
            mcp_servers,
            native: false,
            other: Map::new(),
        }
    }
    pub fn touch(&mut self) {
        self.updated_at = Utc::now().to_rfc3339_opts(chrono::SecondsFormat::Millis, true);
    }
}

/// Each registry holds this many, and the one used longest ago goes first.
const MAX_SESSIONS: usize = 500;

/// The good entries of a registry file, in its order, and whether it holds anything else.
struct Registry {
    entries: Map<String, Value>,
    damaged: bool,
}

pub struct Store {
    dir: PathBuf,
    sessions: Mutex<HashMap<String, Session>>,
    /// The files whose read error is logged.
    unreadable: Mutex<HashSet<String>>,
}

impl Store {
    pub fn new(dir: PathBuf) -> Self {
        let store = Self {
            dir,
            sessions: Mutex::default(),
            unreadable: Mutex::default(),
        };
        if let Some(mut saved) = store.read::<Session>("acp-sessions.json") {
            trim_sessions(&mut saved.entries, "");
            *store.sessions.lock().unwrap() = saved
                .entries
                .into_iter()
                .filter_map(|(id, value)| Some((id, serde_json::from_value(value).ok()?)))
                .collect();
        }
        store
    }

    pub fn get(&self, id: &str) -> Option<Session> {
        self.sessions.lock().unwrap().get(id).cloned()
    }

    pub fn list(&self, cwd: Option<&Path>) -> Vec<(String, Session)> {
        self.sessions
            .lock()
            .unwrap()
            .iter()
            .filter(|(_, session)| cwd.is_none_or(|cwd| cwd == session.cwd))
            .map(|(id, session)| (id.clone(), session.clone()))
            .collect()
    }

    pub fn create(&self, id: String, mut session: Session, restore: bool) {
        if restore {
            let key = persistence_key(&session.cwd);
            session.claude_session_id = self.read::<String>("sessions.json").and_then(|saved| {
                saved
                    .entries
                    .get(&key)
                    .and_then(Value::as_str)
                    .map(str::to_owned)
            });
        }
        self.sessions.lock().unwrap().insert(id.clone(), session);
        self.save(&id);
    }

    pub fn update(&self, id: &str, update: impl FnOnce(&mut Session)) -> bool {
        let found = {
            let mut sessions = self.sessions.lock().unwrap();
            if let Some(session) = sessions.get_mut(id) {
                update(session);
                session.touch();
                true
            } else {
                false
            }
        };
        if found {
            self.save(id);
        }
        found
    }

    pub fn set_claude_id(&self, id: &str, claude_id: String, persist: bool) {
        if claude_id.is_empty() {
            return;
        }
        let cwd = self.get(id).map(|s| s.cwd);
        self.update(id, |session| {
            session.claude_session_id = Some(claude_id.clone())
        });
        if persist && let Some(cwd) = cwd {
            self.change::<String>("sessions.json", |saved| {
                // The file holds no times: its order is the order of use.
                let key = persistence_key(&cwd);
                saved.shift_remove(&key);
                saved.insert(key, claude_id.into());
                let extra = saved.len().saturating_sub(MAX_SESSIONS);
                let oldest: Vec<String> = saved.keys().take(extra).cloned().collect();
                for key in oldest {
                    saved.shift_remove(&key);
                }
                Ok(())
            });
        }
    }

    pub fn clear_persisted(&self, cwd: &Path) {
        self.change::<String>("sessions.json", |saved| {
            saved.shift_remove(&persistence_key(cwd));
            Ok(())
        });
    }

    /// Writes session `id`, and keeps the entries that another process wrote.
    fn save(&self, id: &str) {
        self.change::<Session>("acp-sessions.json", |saved| {
            for (other, session) in self.sessions.lock().unwrap().iter() {
                if other == id || !saved.contains_key(other) {
                    saved.insert(other.clone(), serde_json::to_value(session)?);
                }
            }
            trim_sessions(saved, id);
            Ok(())
        });
    }

    /// `None`: the file cannot be read, so it must not be written.
    fn read<T: DeserializeOwned>(&self, name: &str) -> Option<Registry> {
        let path = self.dir.join(name);
        let bytes = match fs::read(&path) {
            Ok(bytes) => bytes,
            Err(err) if err.kind() == io::ErrorKind::NotFound => {
                return Some(Registry {
                    entries: Map::new(),
                    damaged: false,
                });
            }
            Err(err) => {
                if self.unreadable.lock().unwrap().insert(name.to_owned()) {
                    eprintln!("cannot read {}, it is left as it is: {err}", path.display());
                }
                return None;
            }
        };
        let Ok(all) = serde_json::from_slice::<Map<String, Value>>(&bytes) else {
            return Some(Registry {
                entries: Map::new(),
                damaged: true,
            });
        };
        let count = all.len();
        let entries: Map<String, Value> = all
            .into_iter()
            .filter(|(_, value)| T::deserialize(value).is_ok())
            .collect();
        let damaged = entries.len() != count;
        Some(Registry { entries, damaged })
    }

    /// Reads `name`, applies `change` and writes it whole, with no other change in between, in this process or
    /// another. A damaged file is kept beside the new one.
    fn change<T: DeserializeOwned>(
        &self,
        name: &str,
        change: impl FnOnce(&mut Map<String, Value>) -> serde_json::Result<()>,
    ) {
        if let Err(err) = (|| -> io::Result<()> {
            fs::create_dir_all(&self.dir)?;
            let lock = File::create(self.dir.join("store.lock"))?;
            lock.lock()?;
            let Some(mut registry) = self.read::<T>(name) else {
                return Ok(());
            };
            change(&mut registry.entries)?;
            let path = self.dir.join(name);
            if registry.damaged {
                keep_damaged(&path)?;
            }
            let mut file = tempfile::NamedTempFile::new_in(&self.dir)?;
            serde_json::to_writer_pretty(&mut file, &registry.entries)?;
            file.as_file().sync_all()?;
            file.persist(path).map_err(|e| e.error)?;
            File::open(&self.dir)?.sync_all()
        })() {
            eprintln!("failed to save session registry: {err}");
        }
    }
}

/// Keeps the sessions updated last, `keep` among them.
fn trim_sessions(saved: &mut Map<String, Value>, keep: &str) {
    let extra = saved.len().saturating_sub(MAX_SESSIONS);
    if extra == 0 {
        return;
    }
    let mut by_use: Vec<(&str, &String)> = saved
        .iter()
        .filter(|(id, _)| *id != keep)
        .map(|(id, session)| (session["updatedAt"].as_str().unwrap_or_default(), id))
        .collect();
    by_use.sort_unstable();
    let gone: HashSet<String> = by_use
        .iter()
        .take(extra)
        .map(|(_, id)| (*id).clone())
        .collect();
    saved.retain(|id, _| !gone.contains(id));
}

/// Moves a damaged file to the first free `.broken` name, so earlier copies stay.
fn keep_damaged(path: &Path) -> io::Result<()> {
    let mut number = 1_u32;
    let side = loop {
        let mut side = path.as_os_str().to_owned();
        side.push(if number == 1 {
            ".broken".to_owned()
        } else {
            format!(".broken-{number}")
        });
        let side = PathBuf::from(side);
        match fs::symlink_metadata(&side) {
            Err(err) if err.kind() == io::ErrorKind::NotFound => break side,
            Err(err) => return Err(err),
            Ok(_) => number += 1,
        }
    };
    match fs::rename(path, &side) {
        Ok(()) => {
            eprintln!(
                "{} was damaged; it is kept as {}",
                path.display(),
                side.display()
            );
            Ok(())
        }
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(io::Error::new(
            err.kind(),
            format!(
                "cannot keep the damaged {} as {}: {err}",
                path.display(),
                side.display()
            ),
        )),
    }
}

fn persistence_key(cwd: &Path) -> String {
    match std::env::var("ACPX_SESSION_NAME") {
        Ok(name) if !name.is_empty() => format!("session:{name}"),
        _ => format!("cwd:{}", cwd.display()),
    }
}

#[cfg(all(test, unix))]
mod tests {
    use std::{os::unix::fs::PermissionsExt, thread};

    use super::*;

    fn add(store: &Store, id: &str) {
        let cwd = PathBuf::from(format!("/{id}"));
        store.create(id.to_owned(), Session::new(cwd, Vec::new()), false);
    }

    fn saved<T: DeserializeOwned>(dir: &Path, name: &str) -> HashMap<String, T> {
        serde_json::from_slice(&fs::read(dir.join(name)).unwrap()).unwrap()
    }

    fn key(id: &str) -> String {
        persistence_key(Path::new(&format!("/{id}")))
    }

    fn chmod(path: &Path, mode: u32) {
        fs::set_permissions(path, fs::Permissions::from_mode(mode)).unwrap();
    }

    #[test]
    fn damaged_files_are_kept_byte_for_byte_beside_the_new_ones() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path();
        let sessions: &[u8] = b"{not json\xff";
        let bad_entry = r#"{"cwd:/b":"kept","cwd:/c":7}"#;
        fs::write(dir.join("acp-sessions.json"), sessions).unwrap();
        fs::write(dir.join("sessions.json"), bad_entry).unwrap();

        let store = Store::new(dir.to_owned());
        add(&store, "a");
        store.set_claude_id("a", "claude-a".to_owned(), true);
        let broken = fs::read(dir.join("acp-sessions.json.broken")).unwrap();
        assert_eq!(broken, sessions);
        assert!(saved::<Session>(dir, "acp-sessions.json").contains_key("a"));
        let broken = fs::read_to_string(dir.join("sessions.json.broken")).unwrap();
        assert_eq!(broken, bad_entry);
        assert_eq!(
            saved::<String>(dir, "sessions.json"),
            HashMap::from([
                (key("a"), "claude-a".to_owned()),
                (key("b"), "kept".to_owned())
            ])
        );

        fs::write(dir.join("sessions.json"), "[").unwrap();
        store.clear_persisted(Path::new("/a"));
        let second = fs::read_to_string(dir.join("sessions.json.broken-2")).unwrap();
        assert_eq!(second, "[");
        let first = fs::read_to_string(dir.join("sessions.json.broken")).unwrap();
        assert_eq!(first, bad_entry);
        assert!(saved::<String>(dir, "sessions.json").is_empty());
    }

    #[test]
    fn a_file_that_cannot_be_read_is_left_as_it_is() {
        let temp = tempfile::tempdir().unwrap();
        let path = temp.path().join("sessions.json");
        let text = r#"{"cwd:/b":"kept"}"#;
        fs::write(&path, text).unwrap();
        chmod(&path, 0o000);
        // Root reads it all the same.
        if fs::read(&path).is_ok() {
            return;
        }
        let store = Store::new(temp.path().to_owned());
        add(&store, "a");
        store.set_claude_id("a", "claude-a".to_owned(), true);
        store.clear_persisted(Path::new("/b"));
        chmod(&path, 0o600);
        assert_eq!(fs::read_to_string(&path).unwrap(), text);
        assert!(!temp.path().join("sessions.json.broken").exists());
    }

    #[test]
    fn nothing_is_written_while_the_damaged_file_cannot_be_moved() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path();
        let store = Store::new(dir.to_owned());
        add(&store, "a");
        store.set_claude_id("a", "one".to_owned(), true);
        fs::write(dir.join("sessions.json"), "[").unwrap();
        chmod(dir, 0o500);
        // Root writes into it all the same.
        if fs::write(dir.join("probe"), "").is_ok() {
            chmod(dir, 0o700);
            return;
        }
        store.set_claude_id("a", "two".to_owned(), true);
        chmod(dir, 0o700);
        assert_eq!(fs::read_to_string(dir.join("sessions.json")).unwrap(), "[");
        assert!(!dir.join("sessions.json.broken").exists());

        store.set_claude_id("a", "three".to_owned(), true);
        assert_eq!(
            saved::<String>(dir, "sessions.json"),
            HashMap::from([(key("a"), "three".to_owned())])
        );
        let broken = fs::read_to_string(dir.join("sessions.json.broken")).unwrap();
        assert_eq!(broken, "[");
    }

    #[test]
    fn a_newer_versions_keys_stay_through_a_change() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path();
        let session = serde_json::json!({
            "cwd": "/a", "createdAt": "2026-01-01T00:00:00.000Z",
            "updatedAt": "2026-01-01T00:00:00.000Z", "configOverrides": {}, "pinned": true,
        });
        let all = serde_json::json!({"a": session, "b": session});
        fs::write(dir.join("acp-sessions.json"), all.to_string()).unwrap();

        let store = Store::new(dir.to_owned());
        assert!(store.update("a", |session| session.title = Some("New".to_owned())));

        let kept = saved::<Value>(dir, "acp-sessions.json");
        assert_eq!(kept["a"]["pinned"], true);
        assert_eq!(kept["a"]["title"], "New");
        assert_eq!(kept["b"]["pinned"], true);
        assert!(!dir.join("acp-sessions.json.broken").exists());
    }

    #[test]
    fn each_registry_drops_the_session_used_longest_ago_past_its_limit() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path();
        let mut sessions = Map::new();
        let mut ids = Map::new();
        // Full, and the oldest is not the first by name.
        for n in 0..MAX_SESSIONS {
            let mut session = Session::new(PathBuf::from("/x"), Vec::new());
            session.updated_at = format!("2020-01-01T00:00:00.{:03}Z", (n + 1) % MAX_SESSIONS);
            sessions.insert(format!("s{n}"), serde_json::to_value(session).unwrap());
            ids.insert(format!("cwd:/{}", MAX_SESSIONS - n), "id".into());
        }
        let oldest = format!("s{}", MAX_SESSIONS - 1);
        fs::write(
            dir.join("acp-sessions.json"),
            Value::from(sessions).to_string(),
        )
        .unwrap();
        fs::write(dir.join("sessions.json"), Value::from(ids).to_string()).unwrap();

        let store = Store::new(dir.to_owned());
        add(&store, "new");
        store.set_claude_id("new", "claude".to_owned(), true);

        let kept = saved::<Value>(dir, "acp-sessions.json");
        assert_eq!(kept.len(), MAX_SESSIONS);
        assert!(kept.contains_key("new") && kept.contains_key("s0"));
        assert!(!kept.contains_key(&oldest));
        let kept = saved::<String>(dir, "sessions.json");
        assert_eq!(kept.len(), MAX_SESSIONS);
        assert!(kept.contains_key(&key("new")) && kept.contains_key("cwd:/1"));
        assert!(!kept.contains_key(&format!("cwd:/{MAX_SESSIONS}")));
    }

    #[test]
    fn changes_at_the_same_time_all_survive() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path();
        // Two stores on one folder, as two processes have.
        let stores = [Store::new(dir.to_owned()), Store::new(dir.to_owned())];
        thread::scope(|scope| {
            for (n, store) in stores.iter().enumerate() {
                scope.spawn(move || {
                    for i in 0..20 {
                        let id = format!("{n}-{i}");
                        add(store, &id);
                        store.set_claude_id(&id, id.clone(), true);
                    }
                });
            }
        });
        assert_eq!(saved::<Session>(dir, "acp-sessions.json").len(), 40);
        assert_eq!(saved::<String>(dir, "sessions.json").len(), 40);
    }
}
