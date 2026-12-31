//! `/org/andromeda/System1/People`: switch user. The one door to a switch: it locks the session on screen, waits until
//! the lock is drawn, and only then asks greetd (session/greetd/patches/0011) for the other person or a login screen.
//! It also locks every session that is left another way (Ctrl+Alt+F-key, logind), so nobody at the screen can reach
//! somebody else's open session.

use std::collections::HashMap;
use std::fmt::Write as _;
use std::future::ready;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use futures_util::{StreamExt, stream};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::UnixStream;
use tokio::sync::Mutex;
use tokio::time::{Instant, timeout};
use zbus::fdo::{Error, Result};
use zbus::message::{self, Header};
use zbus::object_server::SignalEmitter;
use zbus::proxy::CacheProperties;
use zbus::{Connection, MatchRule, Message, MessageStream, OwnedObjectPath, Variant, interface};

use crate::login::{self, LOGIN1, SESSION, SessionRow, property};
use crate::store::{Parsed, StateFile};

pub const PATH: &str = "/org/andromeda/System1/People";
const SEAT: &str = "org.freedesktop.login1.Seat";
const SEAT_PATH: &str = "/org/freedesktop/login1/seat/seat0";
/// greetd's socket for root: one line, `greeter` or `person <uid>`, answered with `ok` or `error <reason>`.
const GREETD: &str = "/run/greetd-handoff/control.sock";
/// A lock normally draws in under 0.3 s; the compositor gives a broken output 3 s.
const LOCK_WAIT: Duration = Duration::from_secs(5);
/// greetd starts the login screen, or waits up to 10 s for the other session's terminal.
const GREETD_WAIT: Duration = Duration::from_secs(15);
/// How long a login screen may ask who it was opened for.
const WANTED_FOR: Duration = Duration::from_secs(60);

/// (uid, user, real name, logged in, last at the screen in Unix seconds or 0).
pub type Person = (u32, String, String, bool, u64);

/// A graphical session on seat0.
#[derive(Clone, Debug, PartialEq, Eq)]
struct Seated {
    id: String,
    uid: u32,
    user: String,
    path: OwnedObjectPath,
    greeter: bool,
}

/// An account of /etc/passwd that a person logs in with: the login screen's rule (`listUsers` in `greeter_host.cpp`).
fn accounts(passwd: &str) -> Vec<(u32, String, String)> {
    passwd
        .lines()
        .filter_map(|line| {
            let mut fields = line.split(':');
            let (user, uid, gecos) = (fields.next()?, fields.nth(1)?.parse().ok()?, fields.nth(1)?);
            let shell = fields.nth(1)?;
            if !(1000..60000).contains(&uid) || shell.ends_with("nologin") || shell.ends_with("false") {
                return None;
            }
            let name = gecos.split(',').next().filter(|name| !name.is_empty()).unwrap_or(user);
            Some((uid, user.to_owned(), name.to_owned()))
        })
        .collect()
}

/// Everyone but `me`: logged-in people first, then who was at the screen last, then by name.
fn others(accounts: Vec<(u32, String, String)>, seated: &[Seated], last: &HashMap<u32, u64>, me: u32) -> Vec<Person> {
    let mut people: Vec<Person> = accounts.into_iter().map(|(uid, user, name)| (uid, user, name, false, 0)).collect();
    for session in seated.iter().filter(|s| !s.greeter) {
        match people.iter_mut().find(|p| p.0 == session.uid) {
            Some(person) => person.3 = true,
            // An account from outside /etc/passwd (LDAP, systemd-homed).
            None => people.push((session.uid, session.user.clone(), session.user.clone(), true, 0)),
        }
    }
    people.retain(|p| p.0 != me);
    for person in &mut people {
        person.4 = last.get(&person.0).copied().unwrap_or(0);
    }
    people.sort_by(|a, b| (b.3, b.4).cmp(&(a.3, a.4)).then_with(|| a.2.to_lowercase().cmp(&b.2.to_lowercase())));
    people
}

/// `uid seconds`.
fn parse_line(line: &str) -> Option<(u32, u64)> {
    let (uid, at) = line.split_once(' ')?;
    Some((uid.parse().ok()?, at.parse().ok()?))
}

fn parse_last(text: &str) -> HashMap<u32, u64> {
    text.lines().filter_map(parse_line).collect()
}

fn read_last(bytes: &[u8]) -> Parsed<HashMap<u32, u64>> {
    let text = String::from_utf8_lossy(bytes);
    let last = parse_last(&text);
    if text.lines().all(|line| parse_line(line).is_some()) {
        Parsed::Whole(last)
    } else {
        Parsed::Partial(last, "not every line is a person and a time".to_owned())
    }
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs())
}

fn greetd_path() -> PathBuf {
    match std::env::var_os("ANDROMEDA_GREETD_CONTROL") {
        Some(path) if crate::polkit::test_bus() => path.into(),
        _ => GREETD.into(),
    }
}

async fn greetd(request: &str) -> Result<()> {
    let ask = async {
        let mut stream = UnixStream::connect(greetd_path()).await?;
        stream.write_all(format!("{request}\n").as_bytes()).await?;
        let mut answer = String::new();
        BufReader::new(stream).read_line(&mut answer).await?;
        std::io::Result::Ok(answer)
    };
    match timeout(GREETD_WAIT, ask).await {
        Ok(Ok(answer)) if answer.trim() == "ok" => Ok(()),
        Ok(Ok(answer)) => Err(Error::Failed(format!("greetd: {}", answer.trim().trim_start_matches("error ")))),
        Ok(Err(e)) => Err(Error::Failed(format!("greetd: {e}"))),
        Err(_) => Err(Error::Failed("greetd does not answer".into())),
    }
}

/// The session at seat0's screen; None on a text console without a login.
async fn front(conn: &Connection) -> Result<Option<(String, OwnedObjectPath)>> {
    let (id, path): (String, OwnedObjectPath) = property(conn, SEAT_PATH, SEAT, "ActiveSession").await?;
    Ok((!id.is_empty()).then_some((id, path)))
}

/// seat0's graphical sessions of people and login screens. One that ends during the call is left out.
async fn seated(conn: &Connection) -> Result<Vec<Seated>> {
    let sessions: Vec<SessionRow> = login::manager(conn, "ListSessions", &()).await?;
    let mut seated = Vec::new();
    for (id, uid, user, seat, path) in sessions {
        if seat != "seat0" {
            continue;
        }
        let get = |name: &'static str| property::<String>(conn, path.as_str(), SESSION, name);
        let (Ok(class), Ok(kind), Ok(state)) = (get("Class").await, get("Type").await, get("State").await) else {
            continue;
        };
        let greeter = class == "greeter";
        // greetd starts the login screen without a type, so logind calls it "tty".
        let desktop = class.starts_with("user") && matches!(kind.as_str(), "wayland" | "x11");
        if (greeter || desktop) && state != "closing" {
            seated.push(Seated { id, uid, user, path, greeter });
        }
    }
    Ok(seated)
}

async fn locked(conn: &Connection, session: &Seated) -> Result<bool> {
    property(conn, session.path.as_str(), SESSION, "LockedHint").await
}

/// Asks a session to lock. Andromeda's lock screen listens to `Leaving`, also when the lock screen is off in Settings,
/// and gives up the moment in which a new lock opens without a password; other desktops take logind's `Lock`.
async fn ask_lock(conn: &Connection, session: &Seated) -> Result<()> {
    // Not through `ObjectServer::interface`: that waits for the lock that a running `switch` holds.
    People::leaving(&SignalEmitter::new(conn, PATH)?, session.uid).await?;
    if locked(conn, session).await? {
        return Ok(());
    }
    login::manager::<_, ()>(conn, "LockSession", &(&session.id,)).await
}

/// Before greetd moves the screen: a lock takes a moment, and meanwhile somebody may have come with Ctrl+Alt+F-key.
async fn still_at_screen(conn: &Connection, session: &Seated) -> Result<()> {
    match front(conn).await? {
        Some((_, path)) if path == session.path => Ok(()),
        _ => Err(Error::Failed("somebody else came to the screen".into())),
    }
}

/// Locks `session` and returns once it says that its lock is on screen.
async fn lock(conn: &Connection, session: &Seated) -> Result<()> {
    ask_lock(conn, session).await?;
    let deadline = Instant::now() + LOCK_WAIT;
    while !locked(conn, session).await? {
        if Instant::now() >= deadline {
            return Err(Error::Failed(format!("the session of {} did not lock", session.user)));
        }
        tokio::time::sleep(Duration::from_millis(30)).await;
    }
    Ok(())
}

/// `at_screen` before a person or a login screen was seen there. No account has this uid.
const NOT_KNOWN: u32 = u32::MAX;

/// Who was at the screen, and when they left it or came to it last.
struct Last {
    at: HashMap<u32, u64>,
    file: StateFile,
}

/// Nothing here takes `&mut self`: a method that waits holds the interface, so a writer would wait behind it, and every
/// later call behind the writer.
pub struct People {
    last: Mutex<Last>,
    /// Held during a switch; a second one is refused.
    switching: Mutex<()>,
    /// The person a login screen was opened for.
    wanted: Mutex<Option<(String, Instant)>>,
    at_screen: AtomicU32,
}

impl People {
    pub fn new(state: &Path) -> Self {
        let (file, at) = StateFile::load(state.join("people"), read_last);
        Self {
            last: Mutex::new(Last { at: at.unwrap_or_default(), file }),
            switching: Mutex::new(()),
            wanted: Mutex::new(None),
            at_screen: AtomicU32::new(NOT_KNOWN),
        }
    }

    async fn seen(&self, uids: &[u32]) {
        let mut last = self.last.lock().await;
        for uid in uids {
            last.at.insert(*uid, now());
        }
        let mut text = String::new();
        for (uid, at) in &last.at {
            let _ = writeln!(text, "{uid} {at}");
        }
        last.file.replace(text.into_bytes());
    }

    /// The caller's session, which must be the one on screen: nobody switches from the background.
    async fn caller_at_screen(conn: &Connection, header: &Header<'_>) -> Result<Seated> {
        let caller = login::caller(conn, header).await?;
        let mine = login::session_path(conn, "", &caller).await?;
        let sessions = seated(conn).await?;
        match (front(conn).await?, sessions.into_iter().find(|s| s.path == mine)) {
            (Some((_, front)), Some(session)) if front == mine => Ok(session),
            _ => Err(Error::AccessDenied("only the person at the screen can switch user".into())),
        }
    }
}

#[interface(name = "org.andromeda.System1.People")]
impl People {
    /// Whether this computer can keep several people logged in: greetd runs with Andromeda's hand-off.
    async fn can_switch(&self) -> bool {
        tokio::fs::try_exists(greetd_path()).await.unwrap_or(false)
    }

    /// Everyone but the caller who can use this computer: (uid, user, real name, logged in, last at the screen in Unix
    /// seconds). Logged-in people come first, then who was here last.
    async fn list(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<Vec<Person>> {
        let me = login::caller(conn, &header).await?.uid;
        let passwd = tokio::fs::read_to_string("/etc/passwd").await.unwrap_or_default();
        let sessions = seated(conn).await?;
        Ok(others(accounts(&passwd), &sessions, &self.last.lock().await.at, me))
    }

    /// Switches to `user`, or with an empty one to a login screen; everyone stays logged in. The caller must be at the
    /// screen. Locks the caller's session first, and changes nothing when that fails. Returns "session" when `user` is
    /// logged in and their lock screen is on its way to the screen, "login" for a login screen. A login screen that asks
    /// for someone who has to log in there gets "login" and stays.
    async fn switch(
        &self,
        user: String,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<String> {
        let _one = self.switching.try_lock().map_err(|_| Error::Failed("a switch is under way".into()))?;
        if !self.can_switch().await {
            return Err(Error::NotSupported("switch user needs Andromeda's login service".into()));
        }
        let mine = Self::caller_at_screen(conn, &header).await?;
        let there = seated(conn).await?.into_iter().find(|s| !s.greeter && s.user == user);
        if there.as_ref().is_some_and(|s| s.uid == mine.uid) {
            return Err(Error::InvalidArgs(format!("{user} is at the screen")));
        }
        if !mine.greeter {
            lock(conn, &mine).await?;
            still_at_screen(conn, &mine).await?;
        }
        if let Some(there) = there {
            match lock(conn, &there).await {
                Ok(()) => {
                    still_at_screen(conn, &mine).await?;
                    greetd(&format!("person {}", there.uid)).await?;
                    log::info!("people: from uid {} to uid {}", mine.uid, there.uid);
                    return Ok("session".into());
                }
                // Their password opens it at the login screen.
                Err(e) => log::warn!("people: {e}; a login screen instead"),
            }
        }
        if mine.greeter {
            return Ok("login".into());
        }
        still_at_screen(conn, &mine).await?;
        *self.wanted.lock().await = (!user.is_empty()).then(|| (user, Instant::now()));
        greetd("greeter").await?;
        log::info!("people: a login screen beside uid {}", mine.uid);
        Ok("login".into())
    }

    /// For a login screen: the user it was opened for, once; empty when nobody was chosen.
    async fn take_wanted(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<String> {
        let caller = login::caller(conn, &header).await?;
        let session = login::session_path(conn, "", &caller).await?;
        if property::<String>(conn, session.as_str(), SESSION, "Class").await? != "greeter" {
            return Err(Error::AccessDenied("only a login screen may ask".into()));
        }
        let wanted = self.wanted.lock().await.take();
        Ok(wanted.filter(|(_, since)| since.elapsed() < WANTED_FOR).map(|(user, _)| user).unwrap_or_default())
    }

    /// A timer (or an `alarm`) of the caller went off while somebody else is at the screen: they hear whose it is, never
    /// what it is for.
    async fn ring(
        &self,
        alarm: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
        #[zbus(signal_emitter)] emitter: SignalEmitter<'_>,
    ) -> Result<()> {
        let me = login::caller(conn, &header).await?.uid;
        let Some(session) = seated(conn).await?.into_iter().find(|s| !s.greeter && s.uid == me) else {
            return Err(Error::AccessDenied("only somebody who is logged in at this computer can ring".into()));
        };
        if front(conn).await?.is_some_and(|(id, _)| id == session.id) {
            return Err(Error::InvalidArgs("the caller is at the screen".into()));
        }
        let passwd = tokio::fs::read_to_string("/etc/passwd").await.unwrap_or_default();
        let name = accounts(&passwd).into_iter().find(|a| a.0 == me).map_or(session.user, |(_, _, name)| name);
        Self::rang(&emitter, me, &name, alarm).await?;
        Ok(())
    }

    /// The uid of the person at the screen, 0 while that is a login screen. A text console in front changes nothing: the
    /// person who went there is still here. An error until somebody was seen: logind may not answer, or Andromeda was
    /// started from a text console, and "0" would tell the only person here that somebody else is at the screen.
    #[zbus(property)]
    fn at_screen(&self) -> Result<u32> {
        match self.at_screen.load(Ordering::Relaxed) {
            NOT_KNOWN => Err(Error::Failed("nobody was seen at the screen yet".into())),
            uid => Ok(uid),
        }
    }

    /// Someone else comes to the screen, or is about to: the session of `uid` must lock now, also when its
    /// lock screen is off, and a lock it already has must ask for the password.
    #[zbus(signal)]
    async fn leaving(emitter: &SignalEmitter<'_>, uid: u32) -> zbus::Result<()>;

    /// `Ring` of the session of `uid`, whose person is called `name`.
    #[zbus(signal)]
    async fn rang(emitter: &SignalEmitter<'_>, uid: u32, name: &str, alarm: bool) -> zbus::Result<()>;
}

/// Whoever is at the screen finds everyone else's session locked. A session is left alone while only a text console is
/// in front: that is its own user's Ctrl+Alt+F3.
async fn guard(conn: &Connection, before: &mut Option<Option<u32>>) -> Result<()> {
    let Some((_, path)) = front(conn).await? else { return Ok(()) };
    let sessions = seated(conn).await?;
    let Some(at) = sessions.iter().find(|s| s.path == path) else { return Ok(()) };
    for session in sessions.iter().filter(|s| !s.greeter && s.uid != at.uid) {
        if let Err(e) = ask_lock(conn, session).await {
            log::error!("people: session {} not asked to lock: {e}", session.id);
        }
    }
    let here = (!at.greeter).then_some(at.uid);
    if *before != Some(here) {
        let seen: Vec<u32> = [before.flatten(), here].into_iter().flatten().collect();
        let iface = conn.object_server().interface::<_, People>(PATH).await?;
        let people = iface.get().await;
        people.at_screen.store(here.unwrap_or(0), Ordering::Relaxed);
        people.at_screen_changed(iface.signal_emitter()).await?;
        people.seen(&seen).await;
    }
    *before = Some(here);
    Ok(())
}

/// Follows who is at seat0's screen until the connection closes.
pub async fn run(conn: Connection) {
    if let Err(e) = follow(&conn).await {
        log::error!("people: seat0 is not followed: {e}");
    }
}

fn changes_type(message: &Message) -> bool {
    let body = message.body();
    body.deserialize::<(&str, HashMap<&str, Variant<'_>>, Vec<&str>)>()
        .is_ok_and(|(_, changed, _)| changed.contains_key("Type"))
}

async fn follow(conn: &Connection) -> zbus::Result<()> {
    let seat = zbus::fdo::PropertiesProxy::builder(conn)
        .destination(LOGIN1)
        .path(SEAT_PATH)
        .cache_properties(CacheProperties::No)
        .build()
        .await?;
    // A session becomes graphical when its compositor takes it over: after a login on a text console it is in front then.
    let types = MatchRule::builder()
        .msg_type(message::Type::Signal)
        .sender(LOGIN1)
        .interface("org.freedesktop.DBus.Properties")
        .member("PropertiesChanged")
        .path_namespace("/org/freedesktop/login1/session")
        .build()?;
    let types = MessageStream::for_match_rule(types, conn, None).await?;
    let mut changes = stream::select(
        seat.receive_properties_changed().await?.map(|_| ()),
        types.filter_map(|message| ready(message.is_ok_and(|m| changes_type(&m)).then_some(()))),
    );
    let mut before = None;
    loop {
        if let Err(e) = guard(conn, &mut before).await {
            log::warn!("people: {e}");
        }
        if changes.next().await.is_none() {
            return Ok(());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const PASSWD: &str = "root:x:0:0:root:/root:/bin/bash\n\
        greeter:x:999:996::/home/greeter:/bin/sh\n\
        asha:x:1000:1000:Asha Rai,,,:/home/asha:/bin/bash\n\
        bina:x:1001:1001::/home/bina:/usr/bin/fish\n\
        dev:x:1002:1002:Dev:/home/dev:/bin/zsh\n\
        ftp:x:1003:1003:FTP:/srv/ftp:/usr/bin/nologin\n\
        nobody:x:65534:65534:nobody:/:/bin/sh\n\
        broken line\n";

    fn session(uid: u32, user: &str, greeter: bool) -> Seated {
        let path = OwnedObjectPath::try_from(format!("/s/{user}")).unwrap();
        Seated { id: user.into(), uid, user: user.into(), path, greeter }
    }

    #[test]
    fn people_are_accounts_that_can_log_in() {
        let names: Vec<_> =
            accounts(PASSWD).into_iter().map(|(uid, user, name)| format!("{uid} {user} {name}")).collect();
        assert_eq!(names, ["1000 asha Asha Rai", "1001 bina bina", "1002 dev Dev"]);
    }

    #[test]
    fn logged_in_people_come_first_then_the_most_recent() {
        let last = HashMap::from([(1002, 50), (1001, 90), (1000, 10)]);
        let names = |seated: &[Seated], last: &HashMap<u32, u64>, me| -> Vec<String> {
            others(accounts(PASSWD), seated, last, me)
                .into_iter()
                .map(|p| format!("{}{}", p.1, if p.3 { "+" } else { "" }))
                .collect()
        };
        assert_eq!(names(&[], &last, 1000), ["bina", "dev"]);
        assert_eq!(names(&[session(1002, "dev", false)], &last, 1000), ["dev+", "bina"]);
        assert_eq!(names(&[], &HashMap::new(), 999), ["asha", "bina", "dev"]);
        // An account from elsewhere shows while it is logged in; a login screen is nobody.
        let seated = [session(70000, "guest", false), session(999, "greeter", true)];
        assert_eq!(names(&seated, &last, 1000), ["guest+", "bina", "dev"]);
    }

    #[test]
    fn last_times_survive_a_bad_line() {
        assert_eq!(parse_last("1000 5\nx\n1001 y\n1002 7\n"), HashMap::from([(1000, 5), (1002, 7)]));
    }
}
