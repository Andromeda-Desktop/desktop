//! What each agent did, for the user to read afterwards. Kept on this computer for seven days.
//!
//! One thread owns the files, so a reader sees every step written before it and nothing deleted comes back.

use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, DirBuilder, OpenOptions};
use std::io::{self, ErrorKind, Write};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, RecvTimeoutError, Sender, channel};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::thread::JoinHandle;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde_json::{Map, Value, json};
use tokio::sync::oneshot;

use crate::input;
use crate::look;

/// How often what is too old goes.
const SWEEP: Duration = Duration::from_secs(60 * 60);
const KEPT: Duration = Duration::from_secs(7 * 24 * 60 * 60);
const MAX_STEPS: usize = 500;
const MAX_PICTURES: usize = 200;
/// The pixels of one kept picture.
pub const PICTURE: u32 = 480 * 300;
const STEPS_FILE: &str = "steps.jsonl";

type Png = Arc<Vec<u8>>;

#[derive(Default)]
pub struct History {
    inner: Mutex<Inner>,
}

#[derive(Default)]
struct Inner {
    jobs: Option<Sender<Job>>,
    writer: Option<JoinHandle<()>>,
    begun: u64,
    live: BTreeMap<String, Session>,
}

/// One time that an agent had access, from the user's yes until its access and its last call are over.
pub struct Record {
    history: Arc<History>,
    session: String,
}

impl Record {
    /// The agent got a picture of `window`.
    pub fn seen(&self, window: &str, png: Vec<u8>) {
        if let Some(live) = self.history.lock().live.get_mut(&self.session) {
            live.seen = Some((window.to_owned(), Arc::new(png)));
        }
    }

    /// Notes a call of the agent. `names` are the app and the title of its window.
    pub fn step(
        &self,
        action: &str,
        args: &Map<String, Value>,
        names: (Option<String>, Option<String>),
    ) -> Option<Step<'_>> {
        self.history.step(&self.session, action, args, names)
    }
}

impl Drop for Record {
    fn drop(&mut self) {
        self.history.lock().live.remove(&self.session);
    }
}

struct Session {
    header: Value,
    steps: usize,
    pictures: usize,
    looked: Option<String>,
    /// The last picture the agent got, and its window.
    seen: Option<(String, Png)>,
    stored: Option<(Png, String)>,
    /// How often the user deleted it. A step from before that has a picture that is gone.
    deleted: u32,
}

impl Session {
    fn new(header: Value, deleted: u32) -> Self {
        Self { header, steps: 0, pictures: 0, looked: None, seen: None, stored: None, deleted }
    }
}

enum Job {
    Step { session: String, header: String, line: String, pictures: Vec<(String, Png)> },
    List { live: BTreeSet<String>, reply: oneshot::Sender<Value> },
    Read { session: String, live: bool, reply: oneshot::Sender<Option<Value>> },
    Delete { session: Option<String>, reply: oneshot::Sender<bool> },
}

fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |t| u64::try_from(t.as_millis()).unwrap_or(u64::MAX))
}

/// What an agent is about to do. One that never hears of its end was interrupted.
pub struct Step<'a> {
    history: &'a History,
    session: String,
    line: Value,
    window: Option<String>,
    before: Option<(u32, Png)>,
    ended: bool,
}

impl Step<'_> {
    pub fn end(mut self, reply: &Value) {
        let result = if reply["ok"] == true {
            // Steps of an input that were left out: a menu or dialog came in between.
            if let (Some(done), Some(of)) = (reply["value"]["steps"].as_u64(), reply["value"]["of"].as_u64())
                && done < of
            {
                self.line["done"] = done.into();
            }
            "done"
        } else {
            let error = &reply["error"];
            // A refusal of the arguments can repeat them, and they can be typed text.
            if error["code"] != "invalid_argument" {
                self.line["error"] = error["message"].clone();
            }
            if let Some(done) = error["done"].as_u64().filter(|done| *done > 0) {
                self.line["done"] = done.into();
            }
            "failed"
        };
        self.ended = true;
        self.write(result);
    }

    fn write(&mut self, result: &str) {
        self.line["result"] = result.into();
        self.history.write(&self.session, self.line.take(), self.window.as_deref(), self.before.take());
    }
}

impl Drop for Step<'_> {
    fn drop(&mut self) {
        if !self.ended {
            self.write("interrupted");
        }
    }
}

fn is_modifier(name: &str) -> bool {
    const NAMES: [&str; 11] =
        ["shift", "ctrl", "control", "ctl", "alt", "option", "super", "logo", "win", "meta", "mod4"];
    NAMES.iter().any(|modifier| name.eq_ignore_ascii_case(modifier))
}

/// Keys that write no letter: a shortcut, or a key such as Return.
fn is_shortcut(keys: &str) -> bool {
    const NAMES: [&str; 28] = [
        "return",
        "enter",
        "tab",
        "iso_left_tab",
        "shift_tab",
        "escape",
        "esc",
        "backspace",
        "delete",
        "del",
        "insert",
        "ins",
        "home",
        "end",
        "prior",
        "next",
        "page_up",
        "page_down",
        "pageup",
        "pagedown",
        "pgup",
        "pgdn",
        "up",
        "down",
        "left",
        "right",
        "space",
        "menu",
    ];
    let (mut key, mut command) = (keys, false);
    while let Some((modifier, rest)) = key.split_once('+').filter(|(name, _)| is_modifier(name)) {
        command |= !modifier.eq_ignore_ascii_case("shift");
        key = rest;
    }
    let function = key.strip_prefix(['f', 'F']).and_then(|n| n.parse::<u8>().ok()).is_some_and(|n| n <= 24);
    function
        || is_modifier(key)
        || NAMES.iter().any(|name| key.eq_ignore_ascii_case(name))
        || (command && key.chars().count() == 1)
}

/// The program of a shell command. The rest can hold a secret, and so can the variables set before it.
fn program(command: &str) -> &str {
    let mut words = command.split_whitespace().skip_while(|word| word.contains('='));
    let set = command.split_whitespace().take_while(|word| word.contains('='));
    if set.into_iter().any(|word| word.contains(['"', '\'', '\\', '$', '`'])) {
        return "";
    }
    words.next().unwrap_or_default()
}

/// An input step without what it typed.
fn told(step: &Value) -> Value {
    let Some(step) = step.as_object() else { return Value::Null };
    let mut kept = Map::new();
    for (name, value) in step {
        let value = match name.as_str() {
            "type" => json!(value.as_str().map_or(0, |text| text.chars().count())),
            // One letter at a time is typing too.
            "press" if !value.as_str().is_some_and(is_shortcut) => {
                kept.insert("type".to_owned(), 1.into());
                continue;
            }
            "with" if !value.as_str().is_some_and(|keys| keys.split('+').all(is_modifier)) => continue,
            "button" if !matches!(value.as_str(), Some("left" | "right" | "middle")) => continue,
            "click" | "move" | "scroll" | "drag"
                if !value.as_array().is_some_and(|at| at.iter().all(Value::is_number)) =>
            {
                continue;
            }
            "count" if !value.is_number() => continue,
            "click" | "move" | "scroll" | "drag" | "count" | "press" | "with" | "button" => value.clone(),
            _ => continue,
        };
        kept.insert(name.clone(), value);
    }
    kept.into()
}

impl History {
    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn open(&self, dir: PathBuf) {
        let (jobs, queue) = channel();
        let writer = std::thread::Builder::new()
            .name("agent-history".into())
            .spawn(move || Files { dir, failed: false }.run(&queue));
        match writer {
            Ok(writer) => {
                let mut inner = self.lock();
                inner.jobs = Some(jobs);
                inner.writer = Some(writer);
            }
            Err(e) => log::warn!("no history of agents: {e}"),
        }
    }

    /// Returns once everything is written.
    pub fn close(&self) {
        let writer = {
            let mut inner = self.lock();
            inner.jobs = None;
            inner.writer.take()
        };
        if writer.is_some_and(|w| w.join().is_err()) {
            log::warn!("the history of agents ended early");
        }
    }

    pub fn begin(self: &Arc<Self>, name: &str, program: &Path, scope: &str) -> Arc<Record> {
        let started = now_ms();
        let header = json!({"name":name,"program":program,"scope":scope,"started_ms":started});
        let mut inner = self.lock();
        inner.begun += 1;
        let session = format!("{started}-{}", inner.begun);
        inner.live.insert(session.clone(), Session::new(header, 0));
        Arc::new(Record { history: Arc::clone(self), session })
    }

    fn step(
        &self,
        session: &str,
        action: &str,
        args: &Map<String, Value>,
        (app, title): (Option<String>, Option<String>),
    ) -> Option<Step<'_>> {
        // It changes nothing, and the picker shows the same list.
        if action == "window.list" {
            return None;
        }
        let window = args.get("id").and_then(Value::as_str).map(str::to_owned);
        let mut line = json!({"at_ms":now_ms(),"action":action});
        for (name, value) in [("app", app), ("title", title)] {
            if let Some(value) = value {
                line[name] = value.into();
            }
        }
        match action {
            input::NAME => {
                line["steps"] = args.get("steps").and_then(Value::as_array).into_iter().flatten().map(told).collect();
            }
            // The rest of a command can hold a secret.
            "app.open" => {
                let command = args.get("command").and_then(Value::as_str).unwrap_or_default();
                line["command"] = program(command).into();
            }
            _ => {}
        }
        let mut inner = self.lock();
        let open = inner.live.get_mut(session)?;
        if action == look::NAME {
            // An agent that watches a window looks again and again.
            if open.looked == window {
                return None;
            }
            open.looked.clone_from(&window);
        } else {
            open.looked = None;
        }
        let before = open.seen.as_ref().filter(|(of, _)| action != look::NAME && Some(of) == window.as_ref());
        let before = before.map(|(_, png)| (open.deleted, Arc::clone(png)));
        drop(inner);
        Some(Step { history: self, session: session.to_owned(), line, window, before, ended: false })
    }

    fn write(&self, session: &str, mut line: Value, window: Option<&str>, before: Option<(u32, Png)>) {
        let mut inner = self.lock();
        let Inner { jobs: Some(jobs), live, .. } = &mut *inner else { return };
        let Some(open) = live.get_mut(session) else { return };
        // The look after one that failed is the first that the agent got.
        if line["action"] == look::NAME && line["result"] != "done" && open.looked.as_deref() == window {
            open.looked = None;
        }
        if open.steps == MAX_STEPS {
            return;
        }
        open.steps += 1;
        if open.steps == MAX_STEPS {
            line["last"] = true.into();
        }
        let before = before.filter(|(deleted, _)| *deleted == open.deleted).map(|(_, png)| png);
        let after = open.seen.as_ref().filter(|(of, _)| Some(of.as_str()) == window).map(|(_, png)| Arc::clone(png));
        let changed = after.filter(|after| before.as_ref().is_none_or(|before| !Arc::ptr_eq(before, after)));
        let mut pictures = Vec::new();
        for (place, png) in [("before", before), ("after", changed)] {
            let Some(png) = png else { continue };
            let known =
                open.stored.as_ref().filter(|(stored, _)| Arc::ptr_eq(stored, &png)).map(|(_, name)| name.clone());
            let name = match known {
                Some(name) => name,
                None if open.pictures == MAX_PICTURES => continue,
                None => {
                    open.pictures += 1;
                    let name = format!("{}.png", open.pictures);
                    pictures.push((name.clone(), Arc::clone(&png)));
                    open.stored = Some((png, name.clone()));
                    name
                }
            };
            line[place] = name.into();
        }
        let job = Job::Step {
            session: session.to_owned(),
            header: open.header.to_string(),
            line: line.to_string(),
            pictures,
        };
        let _ = jobs.send(job);
    }

    async fn ask<T>(&self, job: impl FnOnce(&BTreeMap<String, Session>, oneshot::Sender<T>) -> Job) -> Option<T> {
        let answer = {
            let inner = self.lock();
            let (reply, answer) = oneshot::channel();
            inner.jobs.as_ref()?.send(job(&inner.live, reply)).ok()?;
            answer
        };
        answer.await.inspect_err(|e| log::warn!("the history writer is gone: {e}")).ok()
    }

    /// Every session with a step, the newest first.
    pub async fn list(&self) -> Option<Value> {
        self.ask(|live, reply| Job::List { live: live.keys().cloned().collect(), reply }).await
    }

    pub async fn read(&self, session: &str) -> Option<Value> {
        let session = session.to_owned();
        self.ask(|live, reply| Job::Read { live: live.contains_key(&session), session, reply }).await?
    }

    /// Deletes one session or all. An agent at work goes on, with an empty history.
    pub async fn delete(&self, session: Option<&str>) -> bool {
        let answer = {
            let mut inner = self.lock();
            let Some(jobs) = inner.jobs.clone() else { return false };
            for (name, open) in &mut inner.live {
                if session.is_none_or(|s| s == name) {
                    *open = Session::new(open.header.take(), open.deleted + 1);
                }
            }
            // Under the lock: a step after this one numbers its pictures anew.
            let (reply, answer) = oneshot::channel();
            if jobs.send(Job::Delete { session: session.map(str::to_owned), reply }).is_err() {
                return false;
            }
            answer
        };
        answer.await.unwrap_or(false)
    }
}

struct Files {
    dir: PathBuf,
    failed: bool,
}

fn missing_is_fine(result: io::Result<()>) -> io::Result<()> {
    match result {
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(()),
        result => result,
    }
}

/// `<start in ms>-<agent>`, never a path.
fn is_session(name: &str) -> bool {
    name.split_once('-').is_some_and(|(start, agent)| {
        !start.is_empty()
            && start.bytes().all(|b| b.is_ascii_digit())
            && agent.bytes().all(|b| b.is_ascii_alphanumeric())
    })
}

impl Files {
    fn run(mut self, queue: &Receiver<Job>) {
        self.sweep();
        let mut swept = SystemTime::now();
        loop {
            // By the wall clock: the wait below does not count the time that the computer sleeps.
            if swept.elapsed().map_or(true, |since| since >= SWEEP) {
                self.sweep();
                swept = SystemTime::now();
            }
            match queue.recv_timeout(SWEEP) {
                Ok(Job::Step { session, header, line, pictures }) => {
                    if let Err(e) = self.add(&session, &header, &line, &pictures) {
                        if !self.failed {
                            log::warn!("writing the history of agents: {e}");
                        }
                        self.failed = true;
                    }
                }
                Ok(Job::List { live, reply }) => {
                    self.sweep();
                    let _ = reply.send(self.list(&live));
                }
                Ok(Job::Read { session, live, reply }) => {
                    let _ = reply.send(self.read(&session, live).map(|(head, steps)| {
                        let mut session = head;
                        session["steps"] = steps.into();
                        session
                    }));
                }
                Ok(Job::Delete { session, reply }) => {
                    let gone = self.delete(session.as_deref());
                    if let Err(e) = &gone {
                        log::warn!("deleting the history of agents: {e}");
                    }
                    let _ = reply.send(gone.is_ok());
                }
                Err(RecvTimeoutError::Timeout) => {}
                Err(RecvTimeoutError::Disconnected) => return,
            }
        }
    }

    fn sessions(&self) -> Vec<String> {
        let entries = fs::read_dir(&self.dir).into_iter().flatten().flatten();
        entries.filter_map(|e| e.file_name().into_string().ok()).filter(|name| is_session(name)).collect()
    }

    fn sweep(&self) {
        for session in self.sessions() {
            let dir = self.dir.join(&session);
            let used = fs::metadata(dir.join(STEPS_FILE)).or_else(|_| fs::metadata(&dir)).and_then(|m| m.modified());
            if used.is_ok_and(|t| t.elapsed().is_ok_and(|age| age > KEPT))
                && let Err(e) = missing_is_fine(fs::remove_dir_all(&dir))
            {
                log::warn!("deleting {}: {e}", dir.display());
            }
        }
    }

    fn add(&self, session: &str, header: &str, line: &str, pictures: &[(String, Png)]) -> io::Result<()> {
        let dir = self.dir.join(session);
        DirBuilder::new().recursive(true).mode(0o700).create(&dir)?;
        for (name, png) in pictures {
            OpenOptions::new()
                .write(true)
                .create(true)
                .truncate(true)
                .mode(0o600)
                .open(dir.join(name))?
                .write_all(png)?;
        }
        let mut file = OpenOptions::new().append(true).create(true).mode(0o600).open(dir.join(STEPS_FILE))?;
        let header = if file.metadata()?.len() == 0 { format!("{header}\n") } else { String::new() };
        file.write_all(format!("{header}{line}\n").as_bytes())
    }

    fn read(&self, session: &str, live: bool) -> Option<(Value, Vec<Value>)> {
        if !is_session(session) {
            return None;
        }
        let dir = self.dir.join(session);
        let text = fs::read(dir.join(STEPS_FILE)).ok()?;
        // A step that a crash cut short is no JSON.
        let mut lines = text.split(|b| *b == b'\n').filter_map(|line| serde_json::from_slice::<Value>(line).ok());
        let mut head = lines.next().filter(|head| head["started_ms"].is_u64())?;
        let mut steps: Vec<Value> = lines.collect();
        for step in &mut steps {
            for place in ["before", "after"] {
                if let Some(name) = step[place].as_str() {
                    step[place] = json!(dir.join(name));
                }
            }
        }
        let apps: BTreeSet<&str> = steps.iter().filter_map(|s| s["app"].as_str()).collect();
        head["apps"] = json!(apps);
        head["picture"] = steps.iter().rev().find_map(|s| s["after"].as_str().or(s["before"].as_str())).into();
        head["ended_ms"] = steps.last().map_or(&head["started_ms"], |s| &s["at_ms"]).clone();
        head["session"] = session.into();
        head["live"] = live.into();
        Some((head, steps))
    }

    fn list(&self, live: &BTreeSet<String>) -> Value {
        let mut sessions: Vec<_> = self
            .sessions()
            .iter()
            .filter_map(|name| self.read(name, live.contains(name)))
            .map(|(head, _)| head)
            .collect();
        sessions.sort_by_key(|head| std::cmp::Reverse(head["started_ms"].as_u64()));
        json!({"sessions":sessions,"failed":self.failed})
    }

    fn delete(&mut self, session: Option<&str>) -> io::Result<()> {
        match session {
            Some(session) if is_session(session) => missing_is_fine(fs::remove_dir_all(self.dir.join(session))),
            Some(_) => Ok(()),
            None => {
                missing_is_fine(fs::remove_dir_all(&self.dir))?;
                self.failed = false;
                Ok(())
            }
        }
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn typed_text_is_kept_as_a_length() {
        assert_eq!(told(&json!({"type":"geheim"})), json!({"type":6}));
        assert_eq!(told(&json!({"press":"g"})), json!({"type":1}));
        assert_eq!(told(&json!({"press":"ctrl+s","count":2})), json!({"press":"ctrl+s","count":2}));
        assert_eq!(told(&json!({"note":"geheim","click":[1,2]})), json!({"click":[1,2]}));
        for typed in ["shift+h", "geheim", "ctrl+geheim", "é"] {
            assert_eq!(told(&json!({"press":typed})), json!({"type":1}), "{typed}");
        }
        for keys in ["Return", "shift+Tab", "ctrl++", "F5", "super", "ctrl+shift+Page_Up"] {
            assert_eq!(told(&json!({"press":keys})), json!({"press":keys}));
        }
    }

    #[test]
    fn a_command_is_kept_as_its_program() {
        assert_eq!(program("firefox --private-window geheim"), "firefox");
        assert_eq!(program("TOKEN=geheim LANG=C tool sync"), "tool");
        assert_eq!(program("TOKEN='sehr geheim' tool"), "");
        assert_eq!(program(""), "");
    }

    #[test]
    fn only_a_session_name_is_one() {
        for name in ["", "-g1", "12", "../12-g1", "12-../x", "12-g1/..", "x-g1"] {
            assert!(!is_session(name), "{name}");
        }
        assert!(is_session("1767139200000-g1"));
    }

    #[test]
    fn a_session_older_than_seven_days_goes() {
        let dir = tempfile::tempdir().unwrap();
        let files = Files { dir: dir.path().join("history"), failed: false };
        for (session, days) in [("1-g1", 8), ("2-g1", 6)] {
            files.add(session, &json!({"started_ms":1}).to_string(), "{}", &[]).unwrap();
            let steps = fs::File::open(files.dir.join(session).join(STEPS_FILE)).unwrap();
            steps.set_modified(SystemTime::now() - days * 24 * SWEEP).unwrap();
        }
        files.sweep();
        assert_eq!(files.sessions(), ["2-g1"]);
    }
}
