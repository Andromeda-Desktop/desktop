//! Plug history for `battery.optimized_charging` (docs/system-health.md §4.3): each charger plug and unplug, kept in
//! the state directory, and the unplug time of day learned from the last 30 days.

use std::path::PathBuf;
use std::sync::{Mutex, OnceLock};

use serde::{Deserialize, Serialize};

use crate::store::{Parsed, StateFile};

const WINDOW_S: u64 = 30 * 86_400;
/// The file keeps this many events. It does not drop them by age: a clock that is wrong for a while would empty it.
const KEEP: usize = 2000;
const LEARN_AFTER_S: u64 = 14 * 86_400;
/// Only an unplug after a long charge (the overnight one) teaches the unplug time.
const LONG_CHARGE_S: u64 = 3 * 3600;
const MIN_UNPLUGS: usize = 7;

#[derive(Clone, Copy, Debug, Deserialize, PartialEq, Serialize)]
pub struct Event {
    /// Unix time, seconds.
    pub t: u64,
    pub plugged: bool,
}

struct Plugs {
    file: StateFile,
    events: Vec<Event>,
}

static PLUGS: OnceLock<Mutex<Plugs>> = OnceLock::new();

/// Loads the history from `path`.
pub fn init(path: PathBuf) {
    let _ = PLUGS.set(Mutex::new(load(path)));
}

fn lines(events: &[Event]) -> String {
    events.iter().filter_map(|e| serde_json::to_string(e).ok()).map(|l| l + "\n").collect()
}

/// The newest `KEEP` events, and whether the file holds anything else. A last line without its newline that does not
/// parse was cut by a power loss and is no damage.
fn parse(bytes: &[u8]) -> Parsed<(Vec<Event>, bool)> {
    let mut whole: Vec<&[u8]> = bytes.split(|b| *b == b'\n').collect();
    let tail = whole.pop().unwrap_or_default();
    let mut events: Vec<Event> = Vec::with_capacity(whole.len() + 1);
    let mut bad = 0_usize;
    for line in whole.into_iter().filter(|line| !line.trim_ascii().is_empty()) {
        match serde_json::from_slice(line) {
            Ok(event) => events.push(event),
            Err(_) => bad += 1,
        }
    }
    events.extend(serde_json::from_slice::<Event>(tail).ok());
    events.drain(..events.len().saturating_sub(KEEP));
    let changed = lines(&events).as_bytes() != bytes;
    if bad == 0 {
        Parsed::Whole((events, changed))
    } else {
        Parsed::Partial((events, changed), format!("{bad} lines do not parse"))
    }
}

/// Reads the history, and writes it back when `parse` left something out.
fn load(path: PathBuf) -> Plugs {
    let (file, read) = StateFile::load(path, parse);
    let (events, changed) = read.unwrap_or_default();
    if changed {
        file.replace(lines(&events).into_bytes());
    }
    Plugs { file, events }
}

/// Records a change of the power source; a repeat of the last state is ignored.
pub fn record(plugged: bool, now: u64) {
    let Some(plugs) = PLUGS.get() else { return };
    let Ok(mut plugs) = plugs.lock() else { return };
    if plugs.events.last().map(|e| e.plugged) == Some(plugged) {
        return;
    }
    let event = Event { t: now, plugged };
    plugs.events.push(event);
    let line = serde_json::to_string(&event).unwrap_or_default();
    plugs.file.append(line, lines(&plugs.events).into_bytes());
}

/// The learned unplug time, in minutes after midnight UTC, or `None` before 14 days of history.
pub fn learned(now: u64) -> Option<u32> {
    learned_from(&PLUGS.get()?.lock().ok()?.events, now)
}

fn learned_from(events: &[Event], now: u64) -> Option<u32> {
    let events: Vec<Event> = events.iter().copied().filter(|e| e.t <= now && e.t + WINDOW_S >= now).collect();
    if events.first().is_none_or(|e| e.t + LEARN_AFTER_S > now) {
        return None;
    }
    let mut minutes: Vec<u32> = events
        .windows(2)
        .filter(|w| w[0].plugged && !w[1].plugged && w[1].t.saturating_sub(w[0].t) >= LONG_CHARGE_S)
        .filter_map(|w| u32::try_from(w[1].t % 86_400 / 60).ok())
        .collect();
    if minutes.len() < MIN_UNPLUGS {
        return None;
    }
    minutes.sort_unstable();
    Some(minutes[minutes.len() / 2])
}

#[cfg(test)]
mod tests {
    use super::*;

    const DAY: u64 = 86_400;

    /// Plugged at 22:00, unplugged at `unplug_min` past midnight, for `days` days from day 1.
    fn nights(days: u64, unplug_min: impl Fn(u64) -> u64) -> Vec<Event> {
        (1..=days)
            .flat_map(|d| {
                [
                    Event { t: d * DAY - 2 * 3600, plugged: true },
                    Event { t: d * DAY + unplug_min(d) * 60, plugged: false },
                ]
            })
            .collect()
    }

    /// The events `load` gives, once its rewrite is on disk.
    fn loaded(path: &std::path::Path) -> Vec<Event> {
        let events = load(path.to_owned()).events;
        assert!(crate::store::finish(std::time::Duration::from_secs(10)));
        events
    }

    #[test]
    fn the_median_overnight_unplug_is_learned_after_two_weeks() {
        let events = nights(20, |d| if d % 5 == 0 { 600 } else { 450 + d % 3 });
        assert_eq!(learned_from(&events, 21 * DAY), Some(451));
    }

    #[test]
    fn nothing_is_learned_before_two_weeks_or_from_short_charges() {
        assert_eq!(learned_from(&nights(10, |_| 450), 11 * DAY), None);
        let short: Vec<Event> = (1..=20)
            .flat_map(|d| [Event { t: d * DAY, plugged: true }, Event { t: d * DAY + 1800, plugged: false }])
            .collect();
        assert_eq!(learned_from(&short, 21 * DAY), None);
    }

    #[test]
    fn a_wrong_clock_leaves_the_history_as_it_is() {
        let path = std::env::temp_dir().join(format!("andromeda-plugs-{}.jsonl", std::process::id()));
        let events = nights(20, |_| 450);
        let line = |e: &Event| serde_json::to_string(e).unwrap() + "\n";
        std::fs::write(&path, events.iter().map(line).collect::<String>() + "cut off").unwrap();
        assert_eq!(loaded(&path), events);
        assert_eq!(learned_from(&events, 3000 * DAY), None);
        assert_eq!(learned_from(&loaded(&path), 21 * DAY), Some(450));

        let many: String = (0..KEEP as u64 + 5).map(|t| line(&Event { t, plugged: t % 2 == 0 })).collect();
        std::fs::write(&path, many).unwrap();
        assert_eq!(loaded(&path).len(), KEEP);
        assert_eq!(loaded(&path)[0].t, 5);
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn a_cut_last_line_costs_only_itself_and_a_bad_line_keeps_the_old_file() {
        let dir = std::env::temp_dir().join(format!("andromeda-plug-lines-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let (path, broken) = (dir.join("plugs.jsonl"), dir.join("plugs.jsonl.broken"));
        let events = [Event { t: 1, plugged: true }, Event { t: 2, plugged: false }];
        let [first, second] = events.map(|e| serde_json::to_string(&e).unwrap() + "\n");

        std::fs::write(&path, format!("{first}\n{second}{{\"t\":3,\"plu")).unwrap();
        assert_eq!(loaded(&path), events);
        assert_eq!(std::fs::read_to_string(&path).unwrap(), format!("{first}{second}"));
        assert!(!broken.exists());

        let bad = format!("{first}{{\"t\":3,\"plu\n{second}");
        std::fs::write(&path, &bad).unwrap();
        assert_eq!(loaded(&path), events);
        assert_eq!(std::fs::read_to_string(&path).unwrap(), format!("{first}{second}"));
        assert_eq!(std::fs::read_to_string(&broken).unwrap(), bad);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_clock_that_steps_back_in_a_charge_teaches_nothing() {
        let back: Vec<Event> = (1..=20)
            .flat_map(|d| [Event { t: d * DAY + 3600, plugged: true }, Event { t: d * DAY, plugged: false }])
            .collect();
        assert_eq!(learned_from(&back, 21 * DAY), None);
    }
}
