//! Tracks each `wpa_supplicant` interface's latest EAP server certificate chain and verification verdict.

use std::collections::{BTreeMap, HashMap};
use std::sync::{Arc, Mutex, MutexGuard};

use anyhow::{Result, anyhow};
use futures_util::StreamExt;
use zbus::names::BusName;
use zbus::{Connection, MatchRule, OwnedObjectPath, OwnedVariant};

use crate::bus;
use andromeda_rt::logged::Logged;

const WPA: &str = "fi.w1.wpa_supplicant1";
const WPA_IFACE: &str = "fi.w1.wpa_supplicant1.Interface";
const WPA_BSS: &str = "fi.w1.wpa_supplicant1.BSS";
const PROPS_IFACE: &str = "org.freedesktop.DBus.Properties";

const MAX_DEPTH: u32 = 9;
const MAX_DER_BYTES: usize = 64 * 1024;
const MAX_CERTS: usize = 10;

pub type CertEntry = (u32, String, Vec<u8>);
pub type Snapshot = (String, String, Vec<CertEntry>);

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Session {
    pub ssid: Vec<u8>,
    pub certs: BTreeMap<u32, (String, Vec<u8>)>,
    pub verdict: String,
    generation: u64,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Event {
    Eap { status: String, parameter: String },
    Certification { depth: u32, cert_hash: String, cert: Option<Vec<u8>> },
}

/// `current` is the session in progress; `judged` is the latest one that reached a verification verdict, kept so a
/// retry the connection manager cuts off before its own verdict does not hide why the join failed.
#[derive(Debug, Default)]
struct Iface {
    current: Session,
    judged: Option<Session>,
}

#[derive(Debug, Default)]
struct State {
    ifaces: HashMap<String, Iface>,
    next_gen: u64,
}

impl State {
    fn apply(&mut self, iface: &str, event: Event) -> Option<u64> {
        match event {
            Event::Eap { status, parameter } => match status.as_str() {
                "started" => {
                    self.next_gen = self.next_gen.wrapping_add(1);
                    if self.next_gen == 0 {
                        self.next_gen = 1;
                    }
                    let generation = self.next_gen;
                    self.ifaces.entry(iface.to_owned()).or_default().current =
                        Session { generation, ..Session::default() };
                    Some(generation)
                }
                "remote certificate verification" => {
                    let entry = self.ifaces.entry(iface.to_owned()).or_default();
                    entry.current.verdict = parameter;
                    entry.judged = Some(entry.current.clone());
                    None
                }
                "completion" => {
                    let entry = self.ifaces.entry(iface.to_owned()).or_default();
                    if entry.current.verdict.is_empty() {
                        entry.judged = None;
                    }
                    None
                }
                _ => None,
            },
            Event::Certification { depth, cert_hash, cert } => {
                let der = cert?;
                if depth > MAX_DEPTH || der.len() > MAX_DER_BYTES || !is_sha256_hex(&cert_hash) {
                    return None;
                }
                let session = &mut self.ifaces.entry(iface.to_owned()).or_default().current;
                if !session.certs.contains_key(&depth) && session.certs.len() >= MAX_CERTS {
                    return None;
                }
                session.certs.insert(depth, (cert_hash.to_ascii_lowercase(), der));
                None
            }
        }
    }

    fn set_ssid(&mut self, iface: &str, generation: u64, ssid: &[u8]) {
        let Some(entry) = self.ifaces.get_mut(iface) else { return };
        for session in std::iter::once(&mut entry.current).chain(entry.judged.as_mut()) {
            if session.generation == generation {
                session.ssid = ssid.to_vec();
            }
        }
    }

    fn snapshot(&self, iface: &str) -> Option<&Session> {
        let entry = self.ifaces.get(iface)?;
        Some(entry.judged.as_ref().unwrap_or(&entry.current))
    }

    fn clear(&mut self) {
        self.ifaces.clear();
    }
}

#[derive(Clone, Default)]
pub struct Store {
    inner: Arc<Mutex<State>>,
}

impl Store {
    pub fn apply(&self, iface: &str, event: Event) -> Option<u64> {
        lock(&self.inner).apply(iface, event)
    }

    pub fn set_ssid(&self, iface: &str, generation: u64, ssid: &[u8]) {
        lock(&self.inner).set_ssid(iface, generation, ssid);
    }

    pub fn clear(&self) {
        lock(&self.inner).clear();
    }

    pub fn snapshot(&self, iface: &str) -> Snapshot {
        let state = lock(&self.inner);
        let Some(session) = state.snapshot(iface) else {
            return (String::new(), String::new(), Vec::new());
        };
        let ssid = String::from_utf8_lossy(&session.ssid).into_owned();
        let verdict = session.verdict.clone();
        let chain = session.certs.iter().map(|(&depth, (hash, der))| (depth, hash.clone(), der.clone())).collect();
        (ssid, verdict, chain)
    }
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

fn is_sha256_hex(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

fn parse_certification(mut fields: HashMap<String, OwnedVariant>) -> Option<Event> {
    let depth = u32::try_from(fields.remove("depth")?).ok()?;
    let cert_hash = String::try_from(fields.remove("cert_hash")?).ok()?;
    let cert = fields.remove("cert").and_then(|v| Vec::<u8>::try_from(v).ok());
    Some(Event::Certification { depth, cert_hash, cert })
}

async fn read_current_ssid(conn: &Connection, owner: &str, iface_path: &str) -> Option<Vec<u8>> {
    let reply = conn
        .call_method(Some(owner), iface_path, Some(PROPS_IFACE), "Get", &(WPA_IFACE, "CurrentBSS"))
        .await
        .expected("eap_chain: current BSS")?;
    let bss_var: OwnedVariant = reply.body().deserialize().ok()?;
    let bss_path = OwnedObjectPath::try_from(bss_var).ok()?;
    if bss_path.as_str() == "/" {
        return None;
    }
    let reply = conn
        .call_method(Some(owner), bss_path.as_str(), Some(PROPS_IFACE), "Get", &(WPA_BSS, "SSID"))
        .await
        .expected("eap_chain: BSS SSID")?;
    let ssid_var: OwnedVariant = reply.body().deserialize().ok()?;
    Vec::<u8>::try_from(ssid_var).ok()
}

fn handle_signal(conn: &Connection, store: &Store, owner: &str, msg: &zbus::Message) {
    let header = msg.header();
    let Some(path) = header.path().map(|p| p.as_str().to_owned()) else { return };
    let Some(member) = header.member().map(zbus::names::MemberName::as_str) else { return };
    let event = match member {
        "EAP" => {
            let Ok((status, parameter)) = msg.body().deserialize::<(String, String)>() else { return };
            Event::Eap { status, parameter }
        }
        "Certification" => {
            let Ok(fields) = msg.body().deserialize::<HashMap<String, OwnedVariant>>() else { return };
            let Some(event) = parse_certification(fields) else { return };
            event
        }
        _ => return,
    };
    if let Some(generation) = store.apply(&path, event) {
        let conn = conn.clone();
        let store = store.clone();
        let owner = owner.to_owned();
        tokio::spawn(async move {
            if let Some(ssid) = read_current_ssid(&conn, &owner, &path).await {
                store.set_ssid(&path, generation, &ssid);
            }
        });
    }
}

pub async fn run(conn: Connection, store: Store) {
    loop {
        if let Err(e) = bus::appeared(&conn, WPA).await {
            log::warn!("eap_chain: waiting for {WPA} failed: {e}");
            return;
        }
        let res = follow(&conn, &store).await;
        store.clear();
        if let Err(e) = res {
            log::warn!("eap_chain: {WPA} stream ended: {e:#}");
            if let Err(e) = bus::vanished(&conn, WPA).await {
                log::warn!("eap_chain: waiting for {WPA} exit failed: {e}");
                return;
            }
        }
    }
}

async fn follow(conn: &Connection, store: &Store) -> Result<()> {
    let dbus = zbus::fdo::DBusProxy::new(conn).await?;
    let mut owner_changes = dbus.receive_name_owner_changed_with_args(&[(0, WPA)]).await?;
    let wpa_name = BusName::from_static_str(WPA)?;
    let owner = dbus.get_name_owner(wpa_name.clone()).await?;
    let rule = MatchRule::builder()
        .msg_type(zbus::message::Type::Signal)
        .sender(BusName::from(owner.as_ref()))
        .interface(WPA_IFACE)
        .build()?;
    let mut signals = bus::drain(zbus::MessageStream::for_match_rule(rule, conn, None).await?);
    if dbus.get_name_owner(wpa_name).await.expected("eap_chain: wpa_supplicant owner").as_ref() != Some(&owner) {
        return Ok(());
    }
    loop {
        tokio::select! {
            change = owner_changes.next() => match change {
                Some(signal) => {
                    if let Ok(args) = signal.args()
                        && args.new_owner().as_ref().map(zbus::names::UniqueName::as_str) != Some(owner.as_str())
                    {
                        return Ok(());
                    }
                }
                None => return Err(anyhow!("NameOwnerChanged stream ended")),
            },
            msg = signals.recv() => match msg {
                Some(Ok(msg)) => handle_signal(conn, store, owner.as_str(), &msg),
                Some(Err(e)) => return Err(e.into()),
                None => return Err(anyhow!("signal stream ended")),
            },
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const IFACE: &str = "/fi/w1/wpa_supplicant1/Interfaces/0";

    fn hex(ch: char) -> String {
        std::iter::repeat_n(ch, 64).collect()
    }

    fn cert_event(depth: u32, hash: String, der: Option<Vec<u8>>) -> Event {
        Event::Certification { depth, cert_hash: hash, cert: der }
    }

    fn eap(status: &str, parameter: &str) -> Event {
        Event::Eap { status: status.to_owned(), parameter: parameter.to_owned() }
    }

    #[test]
    fn reset_on_started_and_fill_sorted() {
        let store = Store::default();
        assert_eq!(store.snapshot(IFACE), (String::new(), String::new(), Vec::new()));

        let g1 = store.apply(IFACE, eap("started", "")).unwrap();
        store.set_ssid(IFACE, g1, b"TEC-WiFi");
        store.apply(IFACE, cert_event(1, hex('b'), Some(vec![2, 3])));
        store.apply(IFACE, cert_event(0, hex('a'), Some(vec![1])));
        store.apply(IFACE, eap("accept proposed method", "PEAP"));
        store.apply(IFACE, eap("remote certificate verification", "self-signed certificate in certificate chain"));
        store.apply(IFACE, eap("completion", "failure"));

        let (ssid, verdict, chain) = store.snapshot(IFACE);
        assert_eq!(ssid, "TEC-WiFi");
        assert_eq!(verdict, "self-signed certificate in certificate chain");
        assert_eq!(chain, vec![(0, hex('a'), vec![1]), (1, hex('b'), vec![2, 3])]);

        let g2 = store.apply(IFACE, eap("started", "")).unwrap();
        assert_ne!(g1, g2);
        store.apply(IFACE, cert_event(0, hex('c'), Some(vec![5])));
        assert_eq!(store.snapshot(IFACE).1, "self-signed certificate in certificate chain", "a cut-off retry keeps it");
        assert_eq!(store.snapshot(IFACE).2, vec![(0, hex('a'), vec![1]), (1, hex('b'), vec![2, 3])]);

        store.apply(IFACE, eap("completion", "failure"));
        assert_eq!(store.snapshot(IFACE), (String::new(), String::new(), vec![(0, hex('c'), vec![5])]));
    }

    #[test]
    fn newer_verdict_replaces_judged_session() {
        let store = Store::default();
        let g1 = store.apply(IFACE, eap("started", "")).unwrap();
        store.set_ssid(IFACE, g1, b"A");
        store.apply(IFACE, eap("remote certificate verification", "certificate has expired"));
        let g2 = store.apply(IFACE, eap("started", "")).unwrap();
        store.apply(IFACE, cert_event(0, hex('d'), Some(vec![4])));
        store.apply(IFACE, eap("remote certificate verification", "success"));
        store.set_ssid(IFACE, g2, b"B");

        assert_eq!(store.snapshot(IFACE), ("B".to_owned(), "success".to_owned(), vec![(0, hex('d'), vec![4])]));
    }

    #[test]
    fn repeated_depth_keeps_latest() {
        let store = Store::default();
        store.apply(IFACE, eap("started", ""));
        store.apply(IFACE, cert_event(1, hex('a'), Some(vec![1])));
        store.apply(IFACE, cert_event(1, hex('c'), Some(vec![9, 9])));

        let (_, _, chain) = store.snapshot(IFACE);
        assert_eq!(chain, vec![(1, hex('c'), vec![9, 9])]);
    }

    #[test]
    fn enforces_limits_and_validation() {
        let store = Store::default();
        store.apply(IFACE, eap("started", ""));

        // Depth > 9, missing cert, oversized DER, and malformed hashes are dropped.
        store.apply(IFACE, cert_event(10, hex('a'), Some(vec![1])));
        store.apply(IFACE, cert_event(0, hex('a'), None));
        store.apply(IFACE, cert_event(0, hex('a'), Some(vec![0; MAX_DER_BYTES + 1])));
        store.apply(IFACE, cert_event(0, "a".repeat(63), Some(vec![1])));
        store.apply(IFACE, cert_event(0, "a".repeat(65), Some(vec![1])));
        store.apply(IFACE, cert_event(0, format!("{}g", "a".repeat(63)), Some(vec![1])));
        assert!(store.snapshot(IFACE).2.is_empty());

        // Exactly 64 KiB and depths 0..=9 are accepted (10 entries max), uppercase hex is normalized.
        for d in 0..=MAX_DEPTH {
            let der = if d == MAX_DEPTH { vec![7; MAX_DER_BYTES] } else { vec![u8::try_from(d).unwrap()] };
            store.apply(IFACE, cert_event(d, hex('A'), Some(der)));
        }
        let (_, _, chain) = store.snapshot(IFACE);
        assert_eq!(chain.len(), MAX_CERTS);
        assert_eq!(chain[0].1, hex('a'));
        assert_eq!(chain[9].0, MAX_DEPTH);
        assert_eq!(chain[9].2.len(), MAX_DER_BYTES);
    }

    #[test]
    fn ssid_kept_only_for_matching_generation_and_cleared_on_exit() {
        let store = Store::default();
        let g1 = store.apply(IFACE, eap("started", "")).unwrap();
        let g2 = store.apply(IFACE, eap("started", "")).unwrap();

        store.set_ssid(IFACE, g1, b"old-ssid");
        assert_eq!(store.snapshot(IFACE).0, "");

        store.set_ssid(IFACE, g2, b"new-\xff");
        assert_eq!(store.snapshot(IFACE).0, "new-\u{fffd}");

        store.clear();
        assert_eq!(store.snapshot(IFACE), (String::new(), String::new(), Vec::new()));

        store.set_ssid(IFACE, g2, b"zombie");
        assert_eq!(store.snapshot(IFACE), (String::new(), String::new(), Vec::new()));
    }
}
