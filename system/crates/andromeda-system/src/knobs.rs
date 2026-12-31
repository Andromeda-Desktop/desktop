//! `/org/andromeda/System1/Knobs`: machine-wide knobs (docs/system-health.md §5). `Set` is the user's choice;
//! `Hold` and `Release` are for clients that run rules (the session part). Per-device choices are methods on the
//! device (`Battery.SetChargeLimit`, `KbdBacklight.SetBrightness`).

use zbus::fdo::{DBusProxy, Error, Result};
use zbus::message::Header;
use zbus::object_server::SignalEmitter;
use zbus::{Connection, OwnedVariant, Variant, interface};

use crate::holds::{Baseline, KnobValue, Merge};
use crate::policy::{self, CHARGE_LIMIT, PROFILE, Shared, WIFI_POWER_SAVE};
use crate::{battery, polkit};
use andromeda_rt::logged::Logged;

pub const PATH: &str = "/org/andromeda/System1/Knobs";

pub struct Knobs {
    pub policy: Shared,
}

fn failed(e: &anyhow::Error) -> Error {
    Error::Failed(format!("{e:#}"))
}

fn action(knob: &str) -> Result<&'static str> {
    match knob {
        PROFILE => Ok("org.andromeda.system.power-profile"),
        CHARGE_LIMIT => Ok("org.andromeda.system.charge-limit"),
        WIFI_POWER_SAVE => Ok("org.andromeda.system.wifi-power-save"),
        _ => Err(Error::InvalidArgs(format!("unknown knob {knob:?}"))),
    }
}

fn sender(header: &Header<'_>) -> Result<String> {
    header.sender().map(ToString::to_string).ok_or_else(|| Error::Failed("no sender".into()))
}

/// A D-Bus value as a rule value: s, b, numbers, as.
fn to_toml(value: OwnedVariant) -> Option<toml::Value> {
    if let Ok(s) = String::try_from(value.try_clone().ok()?) {
        return Some(toml::Value::String(s));
    }
    if let Ok(b) = bool::try_from(&value) {
        return Some(toml::Value::Boolean(b));
    }
    if let Ok(d) = f64::try_from(&value) {
        return Some(toml::Value::Float(d));
    }
    if let Ok(i) = i32::try_from(&value) {
        return Some(toml::Value::Integer(i.into()));
    }
    if let Ok(u) = u32::try_from(&value) {
        return Some(toml::Value::Integer(u.into()));
    }
    let items = Vec::<String>::try_from(value).ok()?;
    Some(toml::Value::Array(items.into_iter().map(toml::Value::String).collect()))
}

#[interface(name = "org.andromeda.System1.Knobs")]
impl Knobs {
    /// The user's choice for a knob, stored by its backend:
    /// `power.profile` (s): power-saver, balanced or performance; `battery.charge_limit` (b): on or off for each
    /// battery that has a limit. It undoes each automatic episode that holds the knob; safety holds still win.
    async fn set(
        &self,
        knob: &str,
        value: OwnedVariant,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        if knob == WIFI_POWER_SAVE {
            return Err(Error::InvalidArgs(format!("{knob} takes rule holds only")));
        }
        polkit::check(conn, &header, action(knob)?).await?;
        let choice = if knob == CHARGE_LIMIT {
            KnobValue::Bool(bool::try_from(&value).map_err(|_| Error::InvalidArgs(format!("{knob} takes a bool")))?)
        } else {
            let bad = || Error::InvalidArgs("power.profile takes power-saver, balanced or performance".into());
            let profile = String::try_from(value).map_err(|_| bad())?;
            KnobValue::from_toml(&toml::Value::String(profile), Merge::LowestPower).ok_or_else(bad)?
        };
        set_user(conn, &self.policy, knob, choice).await
    }

    /// A user change ended the client hold `id` of `owner`.
    #[zbus(signal)]
    async fn released(emitter: &SignalEmitter<'_>, id: &str, owner: &str) -> zbus::Result<()>;

    /// Holds `knob` at `value` for the rule `reason` until `Release` or until the caller leaves the bus. Client
    /// holds are automatic: the user's next `Set` of the knob ends them (`Released`). Returns the hold id.
    async fn hold(
        &self,
        knob: &str,
        value: OwnedVariant,
        reason: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<String> {
        polkit::check(conn, &header, action(knob)?).await?;
        let value = to_toml(value).ok_or_else(|| Error::InvalidArgs("value is s, b, a number or as".into()))?;
        let owner = sender(&header)?;
        Ok(place(conn, &self.policy, knob, &owner, reason, &value).await?.to_string())
    }

    /// Ends one of the caller's holds.
    async fn release(
        &self,
        id: &str,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        let id = id.parse().map_err(|_| Error::InvalidArgs(format!("bad hold id {id:?}")))?;
        let owner = sender(&header)?;
        let mut policy = self.policy.lock().await;
        let changes = policy.engine.release(&owner, Some(id));
        policy.commit(conn, changes, None).await.map_err(|e| failed(&e))
    }

    /// Each knob: name, effective value (empty string when unset), and its holds: id, owner, value, priority, since
    /// (usec, wall clock).
    async fn list(&self) -> Vec<(String, OwnedVariant, Vec<(String, String, OwnedVariant, String, u64)>)> {
        let policy = self.policy.lock().await;
        let owned = |v: &KnobValue| OwnedVariant::try_from(Variant::from(v)).ok();
        policy
            .engine
            .knobs()
            .filter_map(|k| {
                let effective = k.effective().0.map_or_else(|| Variant::from(""), |v| Variant::from(&v));
                let holds = k
                    .holds
                    .iter()
                    .filter_map(|h| {
                        let priority = format!("{:?}", h.priority).to_lowercase();
                        Some((h.id.to_string(), h.owner.clone(), owned(&h.value)?, priority, h.since_ms * 1000))
                    })
                    .collect();
                Some((k.name.to_owned(), OwnedVariant::try_from(effective).ok()?, holds))
            })
            .collect()
    }
}

/// Holds `knob` for `owner` and applies it; returns the hold id. A hold that fails is not kept.
async fn place(
    conn: &Connection,
    policy: &Shared,
    knob: &str,
    owner: &str,
    reason: &str,
    value: &toml::Value,
) -> Result<u64> {
    let mut policy = policy.lock().await;
    if knob == CHARGE_LIMIT && policy.engine.knob(knob).is_some_and(|k| k.baseline == Baseline::Unknown) {
        let on = battery::charge_limit_enabled(conn).await.map_err(|e| failed(&e))?;
        policy.engine.init_baseline(knob, KnobValue::Bool(on));
    }
    let (id, changes) = policy.engine.hold(knob, owner, reason, value, policy::now_ms()).map_err(Error::InvalidArgs)?;
    if let Err(e) = policy.commit(conn, changes, None).await {
        // The caller never learns the id, so nobody could end this hold.
        let changes = policy.engine.release(owner, Some(id));
        policy.commit(conn, changes, None).await.logged("undo a hold that failed");
        return Err(failed(&e));
    }
    Ok(id)
}

/// The user's choice for `knob`: it ends the automatic episodes and client holds on it, then applies.
pub async fn set_user(conn: &Connection, policy: &Shared, knob: &str, choice: KnobValue) -> Result<()> {
    let shared = policy.clone();
    let mut policy = policy.lock().await;
    let changes = policy
        .engine
        .set_baseline(knob, choice.clone(), policy::now_ms())
        .ok_or_else(|| Error::InvalidArgs(format!("unknown knob {knob:?}")))?;
    let released = changes.released.clone();
    let profile = match &choice {
        KnobValue::Str(p) if knob == PROFILE => Some(p.as_str()),
        _ => None,
    };
    let saving = policy.store_choices();
    tokio::spawn(policy::choices_saved(shared, saving));
    policy.commit(conn, changes, profile).await.map_err(|e| failed(&e))?;
    if let (CHARGE_LIMIT, KnobValue::Bool(on)) = (knob, &choice) {
        // The knob may not move, but each battery must follow the user's choice.
        policy.set_charge_limit(conn, *on).await.map_err(|e| failed(&e))?;
    }
    let emitter = SignalEmitter::new(conn, PATH)?;
    for (id, owner) in released {
        Knobs::released(&emitter, &id.to_string(), &owner).await?;
    }
    Ok(())
}

/// Ends the holds of each client that leaves the bus.
pub async fn release_on_exit(conn: Connection, policy: Shared) -> zbus::Result<()> {
    let mut gone = crate::bus::drain(DBusProxy::new(&conn).await?.receive_name_owner_changed().await?);
    while let Some(signal) = gone.recv().await {
        let Ok(args) = signal.args() else { continue };
        if args.new_owner().is_some() || !args.name().starts_with(':') {
            continue;
        }
        let mut policy = policy.lock().await;
        let changes = policy.engine.release(args.name(), None);
        if !changes.apply.is_empty()
            && let Err(e) = policy.commit(&conn, changes, None).await
        {
            log::warn!("knobs: release for {}: {e:#}", args.name());
        }
    }
    Ok(())
}

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::unused_self, clippy::used_underscore_binding)] // D-Bus signatures
mod tests {
    use std::path::{Path, PathBuf};
    use std::sync::{Arc, Mutex};
    use std::time::Duration;

    use zbus::{OwnedObjectPath, connection};

    use super::*;
    use crate::bus::tests::private_bus;
    use crate::{manager, power, store};

    const DEVICE: &str = "/org/freedesktop/UPower/devices/battery_BAT0";
    const SESSION: &str = ":1.99";

    struct UPower;

    #[interface(name = "org.freedesktop.UPower")]
    impl UPower {
        fn enumerate_devices(&self) -> Vec<OwnedObjectPath> {
            vec![DEVICE.try_into().unwrap()]
        }
    }

    /// Each change of the limit, with the value from before that the note on disk had at that moment.
    type Calls = Arc<Mutex<Vec<(bool, Option<bool>)>>>;

    fn noted_limit(note: &Path) -> Option<bool> {
        std::fs::read_to_string(note).ok()?.parse::<toml::Table>().ok()?.get("charge_limit")?.as_bool()
    }

    /// The charge limit UPower keeps.
    struct Battery {
        limit: Arc<Mutex<bool>>,
        note: PathBuf,
        calls: Calls,
    }

    #[interface(name = "org.freedesktop.UPower.Device")]
    impl Battery {
        fn enable_charge_threshold(&self, enabled: bool) {
            self.calls.lock().unwrap().push((enabled, noted_limit(&self.note)));
            *self.limit.lock().unwrap() = enabled;
        }
        #[zbus(property)]
        fn charge_threshold_supported(&self) -> bool {
            true
        }
        #[zbus(property)]
        fn charge_threshold_enabled(&self) -> bool {
            *self.limit.lock().unwrap()
        }
    }

    /// The holds power-profiles-daemon has, and whether it refuses new ones.
    #[derive(Default)]
    struct Profiles {
        holds: Vec<(u32, String)>,
        refuse: bool,
    }

    struct Ppd(Arc<Mutex<Profiles>>);

    #[interface(name = "org.freedesktop.UPower.PowerProfiles")]
    impl Ppd {
        fn hold_profile(&self, profile: String, _reason: &str, _app: &str) -> Result<u32> {
            let mut profiles = self.0.lock().unwrap();
            if profiles.refuse {
                return Err(Error::Failed("busy".into()));
            }
            let cookie = u32::try_from(profiles.holds.len()).unwrap() + 1;
            profiles.holds.push((cookie, profile));
            Ok(cookie)
        }
        fn release_profile(&self, cookie: u32) -> Result<()> {
            let mut profiles = self.0.lock().unwrap();
            let at = profiles.holds.iter().position(|(c, _)| *c == cookie);
            profiles.holds.remove(at.ok_or_else(|| Error::Failed("no hold".into()))?);
            Ok(())
        }
        #[zbus(property)]
        fn active_profile(&self) -> &'static str {
            "balanced"
        }
    }

    async fn upower(bus: &str, limit: &Arc<Mutex<bool>>) -> Connection {
        upower_noting(bus, limit, PathBuf::new(), Calls::default()).await
    }

    async fn upower_noting(bus: &str, limit: &Arc<Mutex<bool>>, note: PathBuf, calls: Calls) -> Connection {
        let bus = connection::Builder::address(bus).name(battery::UPOWER).serve_at("/org/freedesktop/UPower", UPower);
        bus.serve_at(DEVICE, Battery { limit: limit.clone(), note, calls }).build().await.unwrap()
    }

    /// Waits until the policy knows how the last save of the choices went.
    async fn saved(policy: &Shared) {
        on_disk();
        while policy.lock().await.saving() {
            tokio::task::yield_now().await;
        }
        on_disk();
    }

    async fn ppd(bus: &str, profiles: &Arc<Mutex<Profiles>>) -> Connection {
        let path = "/org/freedesktop/UPower/PowerProfiles";
        let bus = connection::Builder::address(bus).name(power::PPD).serve_at(path, Ppd(profiles.clone()));
        bus.build().await.unwrap()
    }

    fn on_disk() {
        assert!(store::finish(Duration::from_secs(10)));
    }

    fn started(dir: &Path) -> Shared {
        // The run before it has written what it had.
        on_disk();
        policy::new(dir.join("explain.jsonl"), dir.join("knobs.toml"), dir.join("before-holds.toml"))
    }

    fn state_dir(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!("andromeda-knobs-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    async fn end(conn: &Connection, policy: &Shared) {
        let mut policy = policy.lock().await;
        let changes = policy.engine.release(SESSION, None);
        policy.commit(conn, changes, None).await.unwrap();
    }

    #[tokio::test]
    async fn the_charge_limit_goes_back_after_a_restart_in_a_hold() {
        let (_bus, address) = private_bus();
        let limit = Arc::new(Mutex::new(false));
        let _upower = upower(&address, &limit).await;
        let conn = connection::Builder::address(address.as_str()).build().await.unwrap();
        let dir = state_dir("limit");
        let hold = async |policy: &Shared| {
            place(&conn, policy, CHARGE_LIMIT, SESSION, "battery.optimized_charging", &true.into()).await.unwrap();
        };
        let on = || *limit.lock().unwrap();

        // The hold is placed again after the restart, and ends.
        hold(&started(&dir)).await;
        assert!(on());
        let policy = started(&dir);
        hold(&policy).await;
        assert!(on());
        end(&conn, &policy).await;
        assert!(!on(), "the limit of our own hold passed for the value from before it");

        // Nobody places the hold again: UPower's battery comes, and gets its value back.
        hold(&policy).await;
        let policy = started(&dir);
        policy.lock().await.restore_charge_limit(&conn).await.unwrap();
        assert!(!on());

        // UPower comes back during a hold: the hold stays.
        hold(&policy).await;
        policy.lock().await.restore_charge_limit(&conn).await.unwrap();
        assert!(on());
        end(&conn, &policy).await;
        assert!(!on());

        // Without a hold of ours, what UPower has is somebody's choice.
        *limit.lock().unwrap() = true;
        started(&dir).lock().await.restore_charge_limit(&conn).await.unwrap();
        assert!(on());

        // A choice of the user in a hold is what counts after a restart.
        *limit.lock().unwrap() = false;
        let policy = started(&dir);
        hold(&policy).await;
        set_user(&conn, &policy, CHARGE_LIMIT, KnobValue::Bool(true)).await.unwrap();
        started(&dir).lock().await.restore_charge_limit(&conn).await.unwrap();
        assert!(on());
        on_disk();
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[tokio::test]
    async fn a_hold_changes_the_limit_only_once_its_note_is_on_disk() {
        let (_bus, address) = private_bus();
        let (limit, calls) = (Arc::new(Mutex::new(false)), Calls::default());
        let dir = state_dir("ahead");
        let note = dir.join("before-holds.toml");
        let _upower = upower_noting(&address, &limit, note, calls.clone()).await;
        let conn = connection::Builder::address(address.as_str()).build().await.unwrap();
        let policy = started(&dir);
        let value = toml::Value::Boolean(true);

        let held = store::hold();
        let mut place =
            std::pin::pin!(place(&conn, &policy, CHARGE_LIMIT, SESSION, "battery.optimized_charging", &value));
        // UPower answers other calls while the write waits, many more than the hold needs to reach it.
        let others = async {
            for _ in 0..20 {
                let peer = Some("org.freedesktop.DBus.Peer");
                conn.call_method(Some(battery::UPOWER), DEVICE, peer, "Ping", &()).await.unwrap();
            }
        };
        tokio::select! {
            biased;
            done = &mut place => panic!("the hold did not wait for its note: {done:?}"),
            () = others => {}
        }
        assert!(calls.lock().unwrap().is_empty());
        held.recv().unwrap();
        place.await.unwrap();
        assert_eq!(*calls.lock().unwrap(), [(true, Some(false))]);
        on_disk();
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[tokio::test]
    async fn a_hold_applies_when_its_note_cannot_be_written() {
        let (_bus, address) = private_bus();
        let limit = Arc::new(Mutex::new(false));
        let _upower = upower(&address, &limit).await;
        let conn = connection::Builder::address(address.as_str()).build().await.unwrap();
        let dir = state_dir("unnoted");
        let policy = started(&dir);
        // Nothing can be renamed over a folder.
        tokio::fs::create_dir(dir.join("before-holds.toml")).await.unwrap();

        place(&conn, &policy, CHARGE_LIMIT, SESSION, "battery.optimized_charging", &true.into()).await.unwrap();
        assert!(*limit.lock().unwrap());

        // The note that was not written is written before the limit changes again.
        on_disk();
        tokio::fs::remove_dir(dir.join("before-holds.toml")).await.unwrap();
        policy.lock().await.restore_charge_limit(&conn).await.unwrap();
        assert_eq!(noted_limit(&dir.join("before-holds.toml")), Some(false));
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[tokio::test]
    async fn the_note_stays_while_the_choice_is_not_saved() {
        let (_bus, address) = private_bus();
        let limit = Arc::new(Mutex::new(false));
        let _upower = upower(&address, &limit).await;
        let conn = connection::Builder::address(address.as_str()).build().await.unwrap();
        let dir = state_dir("unsaved");
        let (note, knobs) = (dir.join("before-holds.toml"), dir.join("knobs.toml"));
        let policy = started(&dir);
        place(&conn, &policy, CHARGE_LIMIT, SESSION, "battery.optimized_charging", &true.into()).await.unwrap();

        tokio::fs::create_dir(&knobs).await.unwrap();
        set_user(&conn, &policy, CHARGE_LIMIT, KnobValue::Bool(false)).await.unwrap();
        saved(&policy).await;
        assert!(!*limit.lock().unwrap());
        assert_eq!(noted_limit(&note), Some(false));

        tokio::fs::remove_dir(&knobs).await.unwrap();
        set_user(&conn, &policy, CHARGE_LIMIT, KnobValue::Bool(true)).await.unwrap();
        saved(&policy).await;
        assert!(*limit.lock().unwrap());
        assert_eq!(noted_limit(&note), None);
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[tokio::test]
    async fn a_hold_that_fails_is_not_kept() {
        let (_bus, address) = private_bus();
        let profiles = Arc::new(Mutex::new(Profiles { refuse: true, ..Profiles::default() }));
        let _ppd = ppd(&address, &profiles).await;
        let conn = connection::Builder::address(address.as_str()).build().await.unwrap();
        let dir = state_dir("fails");
        let policy = started(&dir);
        let hold =
            || async { place(&conn, &policy, PROFILE, SESSION, "power.low_power_plan", &"power-saver".into()).await };

        hold().await.unwrap_err();
        assert!(policy.lock().await.engine.knob(PROFILE).unwrap().holds.is_empty());
        profiles.lock().unwrap().refuse = false;
        hold().await.unwrap();
        assert_eq!(profiles.lock().unwrap().holds, [(1, "power-saver".to_owned())]);
        on_disk();
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[tokio::test]
    async fn a_profile_hold_outlives_a_restart_of_its_daemon() {
        let (_bus, address) = private_bus();
        let conn = connection::Builder::address(address.as_str())
            .serve_at(manager::PATH, manager::Manager::default())
            .serve_at(power::PATH, power::Power::default())
            .build()
            .await
            .unwrap();
        let limit = Arc::new(Mutex::new(false));
        let _upower = upower(&address, &limit).await;
        let dir = state_dir("restart");
        let policy = started(&dir);
        tokio::spawn(power::run(conn.clone(), policy.clone()));
        let saver = |cookie| (cookie, "power-saver".to_owned());
        let takes = async |daemon: &Arc<Mutex<Profiles>>, holds: &[(u32, String)]| {
            for _ in 0..500 {
                if daemon.lock().unwrap().holds == holds {
                    return;
                }
                tokio::time::sleep(Duration::from_millis(10)).await;
            }
            assert_eq!(daemon.lock().unwrap().holds, holds);
        };

        // It is away when the hold comes, and takes it when it starts.
        place(&conn, &policy, PROFILE, SESSION, "power.low_power_plan", &"power-saver".into()).await.unwrap();
        let first = Arc::new(Mutex::new(Profiles::default()));
        let daemon = ppd(&address, &first).await;
        takes(&first, &[saver(1)]).await;

        // A new one, which another program held first: the old cookie would name that hold.
        daemon.close().await.unwrap();
        let second = Arc::new(Mutex::new(Profiles { holds: vec![(1, "performance".into())], refuse: false }));
        let _daemon = ppd(&address, &second).await;
        takes(&second, &[(1, "performance".to_owned()), saver(2)]).await;

        // Our hold is gone there; its end still ends the other holds.
        place(&conn, &policy, CHARGE_LIMIT, SESSION, "battery.optimized_charging", &true.into()).await.unwrap();
        second.lock().unwrap().holds.pop();
        end(&conn, &policy).await;
        assert!(!*limit.lock().unwrap());
        on_disk();
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }
}
