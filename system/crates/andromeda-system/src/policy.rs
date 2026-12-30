//! The system part's policy state (docs/system-health.md §5-§6): the knob table and rule engine, the explain log,
//! and the actuators that apply a knob's effective value to its backend.

use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{SystemTime, UNIX_EPOCH};

use anyhow::{Result, anyhow};
use tokio::sync::Mutex;
use zbus::Connection;
use zbus::object_server::SignalEmitter;

use crate::before::Before;
use crate::engine::{Changes, Engine};
use crate::explain::{self, Log};
use crate::holds::{Knob, KnobValue, Merge, Source, UserChoice};
use crate::store::{self, Parsed, StateFile, Written};
use crate::{battery, bus, power, wifi};
use andromeda_rt::logged::Logged;

pub const PROFILE: &str = "power.profile";
/// On: each battery that has a charge limit stops at its end value.
pub const CHARGE_LIMIT: &str = "battery.charge_limit";
pub const WIFI_POWER_SAVE: &str = "network.wifi_power_save";

/// Whose value UPower has for the charge limit, as far as this run knows.
#[derive(Clone, Copy, PartialEq)]
enum Limit {
    /// A hold's, or not known: the note of the value from before it stays.
    Held,
    Own,
}

/// The Wi-Fi radios as `network.wifi_power_save` changes them.
trait Radios: Send + Sync {
    fn power_save(&self) -> Result<BTreeMap<String, bool>>;
    fn set_power_save(&self, on: bool) -> Result<()>;
    fn restore_power_save(&self, before: &BTreeMap<String, bool>) -> Result<()>;
}

struct ThisComputer;

impl Radios for ThisComputer {
    fn power_save(&self) -> Result<BTreeMap<String, bool>> {
        wifi::power_save()
    }

    fn set_power_save(&self, on: bool) -> Result<()> {
        wifi::set_power_save(on)
    }

    fn restore_power_save(&self, before: &BTreeMap<String, bool>) -> Result<()> {
        wifi::restore_power_save(before)
    }
}

pub struct Policy {
    pub engine: Engine,
    pub log: Log,
    choices: Choices,
    before: Before,
    limit: Limit,
    radios: Box<dyn Radios>,
    /// Our power-profiles-daemon hold.
    ppd_hold: Option<power::ProfileHold>,
}

pub type Shared = Arc<Mutex<Policy>>;

pub fn now_ms() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| u64::try_from(d.as_millis()).unwrap_or(u64::MAX))
}

pub fn new(log: PathBuf, choices: PathBuf, before: PathBuf) -> Shared {
    let knobs = vec![
        Knob::new(PROFILE, Merge::LowestPower),
        Knob::kept(CHARGE_LIMIT, Merge::AnyTrue),
        Knob::new(WIFI_POWER_SAVE, Merge::AnyTrue),
    ];
    let (mut engine, _) = Engine::new(knobs, Vec::new(), now_ms());
    let choices = load_choices(choices, &mut engine);
    let before = Before::load(before);
    if let Some(on) = before.charge_limit() {
        engine.init_baseline(CHARGE_LIMIT, KnobValue::Bool(on));
    }
    let mut policy = Policy {
        engine,
        log: Log::new(log),
        choices,
        before,
        limit: Limit::Held,
        radios: Box::new(ThisComputer),
        ppd_hold: None,
    };
    // No hold is placed yet, so nothing may keep what one of the last run set.
    policy.end_wifi_power_save().logged("restore Wi-Fi power save");
    Arc::new(Mutex::new(policy))
}

/// The user's choices of `Kept` knobs, stored across restarts (TOML: knob name = value).
pub struct Choices {
    file: StateFile,
    /// What is stored, with the entries of knobs this run does not keep: a save writes them back.
    stored: toml::Table,
    save: Save,
    saves: u64,
}

/// How the latest save of the choices went.
#[derive(Clone, Copy, PartialEq)]
enum Save {
    Stored,
    /// Under way, with its number.
    Pending(u64),
    Failed,
}

/// A save of the choices that is under way.
pub struct Saving {
    number: u64,
    written: Written,
}

/// Applies the stored choice of each kept knob. Returns the names with a value their knob cannot take, which leave
/// `stored`; every other entry stays.
fn restore_choices(stored: &mut toml::Table, engine: &mut Engine) -> Vec<String> {
    let mut bad = Vec::new();
    stored.retain(|name, value| {
        let Some(merge) = engine.knob(name).filter(|k| k.choice == UserChoice::Kept).map(|k| k.merge) else {
            log::info!("the stored choice of {name} is not used here; it stays stored");
            return true;
        };
        let Some(value) = KnobValue::from_toml(value, merge) else {
            bad.push(name.to_owned());
            return false;
        };
        engine.set_baseline(name, value, now_ms());
        true
    });
    bad
}

/// Lays every `Kept` user choice over what is stored, and returns the text of the file.
fn keep_choices(stored: &mut toml::Table, engine: &Engine) -> String {
    stored.extend(engine.knobs().filter_map(|k| Some((k.name.to_owned(), k.kept_choice()?.to_toml()))));
    stored.to_string()
}

/// Restores the stored user choices. An entry whose value its knob cannot take makes the file a damaged one.
pub fn load_choices(path: PathBuf, engine: &mut Engine) -> Choices {
    let (file, stored) = StateFile::load(path, |bytes| {
        let mut table = match store::toml_table(bytes) {
            Ok(table) => table,
            Err(why) => return Parsed::Damaged(why),
        };
        let bad = restore_choices(&mut table, engine);
        if bad.is_empty() {
            Parsed::Whole(table)
        } else {
            Parsed::Partial(table, format!("cannot take the value of {}", bad.join(", ")))
        }
    });
    Choices { file, stored: stored.unwrap_or_default(), save: Save::Stored, saves: 0 }
}

pub fn save_choices(choices: &mut Choices, engine: &Engine) -> Saving {
    let text = keep_choices(&mut choices.stored, engine);
    choices.saves += 1;
    choices.save = Save::Pending(choices.saves);
    Saving { number: choices.saves, written: choices.file.replace(text.into_bytes()) }
}

/// Records how a save ended, without the lock while it runs; the charge limit's note may go then.
pub async fn choices_saved(policy: Shared, saving: Saving) {
    let stored = saving.written.done().await == Ok(true);
    let mut policy = policy.lock().await;
    if policy.choices.save == Save::Pending(saving.number) {
        policy.choices.save = if stored { Save::Stored } else { Save::Failed };
        policy.forget_charge_limit_note();
    }
}

impl Policy {
    /// Hands the `Kept` user choices to the disk; `choices_saved` follows up. A failed write keeps them for this run
    /// only.
    pub fn store_choices(&mut self) -> Saving {
        save_choices(&mut self.choices, &self.engine)
    }

    #[cfg(test)]
    pub fn saving(&self) -> bool {
        matches!(self.choices.save, Save::Pending(_))
    }

    fn charge_limit_held(&self) -> bool {
        self.engine.knob(CHARGE_LIMIT).is_some_and(|k| matches!(k.effective().1, Source::Holds(..)))
    }

    /// Gives each battery `on`. A value that no hold gave needs no note of the one from before.
    pub async fn set_charge_limit(&mut self, conn: &Connection, on: bool) -> Result<()> {
        self.limit = Limit::Held;
        battery::set_charge_limit(conn, on).await?;
        if !self.charge_limit_held() {
            self.limit = Limit::Own;
            self.forget_charge_limit_note();
        }
        Ok(())
    }

    /// The note goes once UPower has a value that no hold gave and the save of the choices did not fail.
    fn forget_charge_limit_note(&mut self) {
        if self.limit == Limit::Own && self.choices.save == Save::Stored {
            self.before.set_charge_limit(None);
        }
    }

    /// Writes the entries, then applies each moved knob. `user_profile` is set when the user picked a profile: it
    /// becomes `ActiveProfile` first (power-profiles-daemon drops every hold then), and our hold is placed again.
    /// A knob that fails does not stop the others; the first error is returned.
    pub async fn commit(&mut self, conn: &Connection, changes: Changes, user_profile: Option<&str>) -> Result<()> {
        let mut done = Ok(());
        for entry in &changes.entries {
            if let Err(e) = self.log.append(entry) {
                log::warn!("explain log: {e}");
            }
            done = done.and(emit(conn, entry).await);
        }
        if let Some(profile) = user_profile {
            let set = power::set_profile(conn, profile).await;
            if set.is_ok() {
                self.ppd_hold = None;
            }
            done = done.and(set);
        }
        if user_profile.is_some() || changes.apply.iter().any(|(k, _)| *k == PROFILE) {
            done = done.and(self.apply_profile(conn).await);
        }
        if let Some((_, Some(KnobValue::Bool(on)))) = changes.apply.iter().find(|(k, _)| *k == CHARGE_LIMIT) {
            done = done.and(self.apply_charge_limit(conn, *on).await);
        }
        if let Some((_, value)) = changes.apply.iter().find(|(k, _)| *k == WIFI_POWER_SAVE) {
            done = done.and(self.apply_wifi_power_save(value.as_ref()).await);
        }
        done
    }

    /// A hold's value reaches UPower only after the note of the one from before is on disk. The caller's lock stays
    /// held for that wait: no other change of the limit may come between the two.
    async fn apply_charge_limit(&mut self, conn: &Connection, on: bool) -> Result<()> {
        let before = self.engine.knob(CHARGE_LIMIT).and_then(|k| k.baseline.value()).cloned();
        if self.charge_limit_held()
            && let Some(KnobValue::Bool(before)) = before
        {
            let note = self.before.set_charge_limit(Some(before));
            self.before.ahead(note).await;
        }
        self.set_charge_limit(conn, on).await
    }

    /// For a battery that came: UPower keeps the limit on its own, so it may still have what a hold of an earlier run
    /// set. The user's stored choice, a hold that runs now, or the value from before the holds replaces it.
    pub async fn restore_charge_limit(&mut self, conn: &Connection) -> Result<()> {
        let Some(knob) = self.engine.knob(CHARGE_LIMIT) else { return Ok(()) };
        match knob.effective().0 {
            Some(KnobValue::Bool(on)) if knob.kept_choice().is_some() || self.before.charge_limit().is_some() => {
                self.apply_charge_limit(conn, on).await
            }
            _ => Ok(()),
        }
    }

    /// As for the charge limit, the note is on disk before a hold turns power save on.
    async fn apply_wifi_power_save(&mut self, value: Option<&KnobValue>) -> Result<()> {
        if value == Some(&KnobValue::Bool(true)) {
            let now = self.radios.power_save()?;
            let note = self.before.keep_wifi_power_save(now);
            self.before.ahead(note).await;
            return self.radios.set_power_save(true);
        }
        self.end_wifi_power_save()
    }

    fn end_wifi_power_save(&mut self) -> Result<()> {
        self.radios.restore_power_save(self.before.wifi_power_save())?;
        self.before.forget_wifi_power_save();
        Ok(())
    }

    /// power-profiles-daemon started, perhaps again: a new one knows no hold, so ours is placed anew.
    pub async fn profiles_back(&mut self, conn: &Connection) -> Result<()> {
        self.release_profile(conn).await;
        self.apply_profile(conn).await
    }

    async fn release_profile(&mut self, conn: &Connection) {
        if let Some(hold) = self.ppd_hold.take() {
            // It fails for a hold that is over already: the daemon restarted, or another program set `ActiveProfile`.
            power::release_profile(conn, &hold).await.expected("release the power profile hold");
        }
    }

    async fn apply_profile(&mut self, conn: &Connection) -> Result<()> {
        let Some(knob) = self.engine.knob(PROFILE) else { return Ok(()) };
        let (value, source) = knob.effective();
        let wanted = match (value, source) {
            (Some(KnobValue::Str(p)), Source::Holds(..)) if Some(&p) != knob_baseline(knob).as_ref() => Some(p),
            _ => None,
        };
        if self.ppd_hold.as_ref().map(|h| &h.profile) == wanted.as_ref() {
            return Ok(());
        }
        self.release_profile(conn).await;
        let Some(profile) = wanted else { return Ok(()) };
        if profile == "balanced" {
            return Err(anyhow!("power-profiles-daemon cannot hold balanced"));
        }
        match power::hold_profile(conn, profile, "andromeda-system rule").await {
            Ok(hold) => self.ppd_hold = Some(hold),
            Err(e) if bus::has_owner(conn, power::PPD).await? => return Err(e),
            // `profiles_back` places it.
            Err(e) => log::info!("the power profile hold waits for {}: {e:#}", power::PPD),
        }
        Ok(())
    }
}

async fn emit(conn: &Connection, entry: &explain::Entry) -> Result<()> {
    let emitter = SignalEmitter::new(conn, explain::PATH)?;
    Ok(explain::Explain::entry(&emitter, entry.to_dict()).await?)
}

fn knob_baseline(knob: &Knob) -> Option<String> {
    match knob.baseline.value() {
        Some(KnobValue::Str(p)) => Some(p.clone()),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use std::collections::BTreeMap;
    use std::path::PathBuf;
    use std::sync::{Arc, Mutex};
    use std::task::Poll;

    use anyhow::Result;

    use super::{Radios, keep_choices, load_choices, new, restore_choices, save_choices};
    use crate::engine::Engine;
    use crate::holds::{Baseline, Knob, KnobValue, Merge};
    use crate::store;

    /// The radios the note on disk had at each moment power save was turned on.
    type Noted = Arc<Mutex<Vec<Option<toml::Value>>>>;

    /// One radio with power save off.
    struct OneRadio {
        note: PathBuf,
        noted: Noted,
    }

    impl Radios for OneRadio {
        fn power_save(&self) -> Result<BTreeMap<String, bool>> {
            Ok(BTreeMap::from([("wlan0".to_owned(), false)]))
        }

        fn set_power_save(&self, _on: bool) -> Result<()> {
            let text = std::fs::read_to_string(&self.note).unwrap_or_default();
            self.noted.lock().unwrap().push(text.parse::<toml::Table>().unwrap().remove("wifi_power_save"));
            Ok(())
        }

        fn restore_power_save(&self, _before: &BTreeMap<String, bool>) -> Result<()> {
            Ok(())
        }
    }

    #[tokio::test]
    async fn power_save_turns_on_only_once_its_note_is_on_disk() {
        let dir = std::env::temp_dir().join(format!("andromeda-radio-{}", std::process::id()));
        tokio::fs::create_dir_all(&dir).await.unwrap();
        let (note, noted) = (dir.join("before-holds.toml"), Noted::default());
        let policy = new(dir.join("explain.jsonl"), dir.join("knobs.toml"), note.clone());
        let mut policy = policy.lock().await;
        policy.radios = Box::new(OneRadio { note, noted: noted.clone() });
        let on = KnobValue::Bool(true);

        let held = store::hold();
        let mut apply = std::pin::pin!(policy.apply_wifi_power_save(Some(&on)));
        let waits = std::future::poll_fn(|cx| Poll::Ready(apply.as_mut().poll(cx).is_pending())).await;
        assert!(waits && noted.lock().unwrap().is_empty());
        held.recv().unwrap();
        apply.await.unwrap();

        let radio = toml::Table::from_iter([("wlan0".to_owned(), false.into())]);
        assert_eq!(*noted.lock().unwrap(), [Some(toml::Value::Table(radio))]);
        tokio::fs::remove_dir_all(dir).await.unwrap();
    }

    #[derive(Clone, Copy, Debug)]
    enum Event {
        User(bool),
        AutoHold,
        Release,
        Restart,
    }

    fn new_engine() -> Engine {
        let knobs =
            vec![Knob::kept("battery.charge_limit", Merge::AnyTrue), Knob::new("power.profile", Merge::LowestPower)];
        Engine::new(knobs, Vec::new(), 0).0
    }

    /// A run that starts with `file` as the stored text.
    fn restarted(file: &str) -> (Engine, toml::Table) {
        let mut engine = new_engine();
        let mut stored = file.parse::<toml::Table>().unwrap();
        assert!(restore_choices(&mut stored, &mut engine).is_empty());
        (engine, stored)
    }

    #[test]
    fn a_stored_choice_of_a_knob_this_run_lacks_survives_a_save() {
        let dir = std::env::temp_dir().join(format!("andromeda-absent-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let (path, broken) = (dir.join("knobs.toml"), dir.join("knobs.toml.broken"));
        let read = || std::fs::read_to_string(&path).unwrap().parse::<toml::Table>().unwrap();
        let absent = ("gpu.mode".to_owned(), toml::Value::from("eco"));
        let limit = |on: bool| ("battery.charge_limit".to_owned(), toml::Value::from(on));

        let load = || {
            let mut engine = new_engine();
            let choices = load_choices(path.clone(), &mut engine);
            (engine, choices)
        };

        std::fs::write(&path, "\"gpu.mode\" = \"eco\"\n\"battery.charge_limit\" = false\n").unwrap();
        let (mut e, mut choices) = load();
        for on in [true, false] {
            e.set_baseline("battery.charge_limit", KnobValue::Bool(on), 0).unwrap();
            assert_eq!(save_choices(&mut choices, &e).written.wait(), Ok(true));
            assert_eq!(read(), toml::Table::from_iter([absent.clone(), limit(on)]));
        }
        assert!(!broken.exists());

        let bad = "\"gpu.mode\" = \"eco\"\n\"battery.charge_limit\" = \"full\"\n";
        std::fs::write(&path, bad).unwrap();
        let (e, mut choices) = load();
        assert_eq!(save_choices(&mut choices, &e).written.wait(), Ok(true));
        assert_eq!(read(), toml::Table::from_iter([absent]));
        assert_eq!(std::fs::read_to_string(&broken).unwrap(), bad);
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// Every sequence of user choices, automatic holds (as `battery.optimized_charging` places them), releases and
    /// restarts: once the user chose, the charge limit is that choice in every later state; before it, an automatic
    /// hold turns it on. `power.profile` keeps the episode model: its user choice is not stored.
    #[test]
    fn kept_user_choice_beats_automatic_holds_across_restarts() {
        let events = [Event::User(true), Event::User(false), Event::AutoHold, Event::Release, Event::Restart];
        let len = 5;
        for n in 0..events.len().pow(len) {
            let mut file = String::new();
            let (mut e, mut stored) = restarted(&file);
            let (mut user, mut seeded) = (None, false);
            let mut held;
            let mut trace = Vec::new();
            let mut code = n;
            for _ in 0..len {
                let event = events[code % events.len()];
                code /= events.len();
                trace.push(event);
                match event {
                    Event::User(on) => {
                        e.set_baseline("battery.charge_limit", KnobValue::Bool(on), 0).unwrap();
                        e.set_baseline("power.profile", KnobValue::Str("performance".into()), 0).unwrap();
                        file = keep_choices(&mut stored, &e);
                        (user, held) = (Some(on), false);
                    }
                    Event::AutoHold => {
                        if e.knob("battery.charge_limit").unwrap().baseline == Baseline::Unknown {
                            e.init_baseline("battery.charge_limit", KnobValue::Bool(true));
                            seeded = true;
                        }
                        e.hold("battery.charge_limit", ":1.9", "battery.optimized_charging", &true.into(), 0).unwrap();
                        e.hold("power.profile", ":1.9", "power.low_power_plan", &"power-saver".into(), 0).unwrap();
                        held = true;
                    }
                    Event::Release => {
                        e.release(":1.9", None);
                        held = false;
                    }
                    Event::Restart => {
                        (e, stored) = restarted(&file);
                        (held, seeded) = (false, false);
                    }
                }
                let expected = match (user, held) {
                    (Some(on), _) => Some(KnobValue::Bool(on)),
                    (None, true) => Some(KnobValue::Bool(true)),
                    (None, false) => seeded.then_some(KnobValue::Bool(true)),
                };
                assert_eq!(e.knob("battery.charge_limit").unwrap().effective().0, expected, "{trace:?}");
                let profile = e.knob("power.profile").unwrap();
                if held {
                    assert_eq!(profile.effective().0, Some(KnobValue::Str("power-saver".into())), "{trace:?}");
                }
                if matches!(event, Event::Restart) {
                    assert_eq!(profile.baseline, Baseline::Unknown, "{trace:?}");
                }
            }
        }
    }
}
