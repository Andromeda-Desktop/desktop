//! Holds suspend-to-idle until the CPU package cools. In s2idle the firmware stops the fans and the CPU stays
//! powered, so a laptop that sleeps right after heavy work can heat-soak until its firmware cuts power. The systemd
//! sleep hook runs after user.slice is frozen, so the CPU idles with the fans still on while it waits. The
//! compositor has powered its outputs off by then.

use std::path::Path;
use std::time::{Duration, Instant};

/// Below this the CPU has shed the heat of a workload.
const TARGET_C: f64 = 60.0;
/// systemd-sleep kills hooks after `DEFAULT_TIMEOUT_USEC` (90 s); suspend goes ahead after this either way.
const MAX_WAIT: Duration = Duration::from_secs(75);
const POLL: Duration = Duration::from_secs(1);

/// Pre hook: waits while the CPU is hot, when `action` suspends to idle and user sessions are frozen.
pub fn pre(action: &str, mode: &str) {
    if !matches!(action, "suspend" | "hybrid-sleep" | "suspend-after-failed-hibernate") || mode != "s2idle" {
        return;
    }
    let sys = Path::new("/sys");
    let read = || crate::thermal::cpu_package_c(sys);
    let Some(start) = read().filter(|c| *c > TARGET_C) else { return };
    // SYSTEMD_SLEEP_FREEZE_USER_SESSIONS=false (NVIDIA drop-ins) leaves the workload running: waiting cannot cool it.
    if !frozen(Path::new(USER_SESSIONS)) {
        eprintln!("sleep cooldown: CPU {start:.0} °C but user sessions are not frozen; not waiting");
        return;
    }
    let (end, waited) = wait_cool(read, TARGET_C, MAX_WAIT, || std::thread::sleep(POLL));
    eprintln!(
        "sleep cooldown: CPU {start:.0} °C -> {} after {:.0} s (target {TARGET_C:.0} °C)",
        end.map_or_else(|| "unreadable".to_owned(), |c| format!("{c:.0} °C")),
        waited.as_secs_f64()
    );
}

/// `cgroup.events` of every user session, which systemd-sleep freezes across a sleep.
pub const USER_SESSIONS: &str = "/sys/fs/cgroup/user.slice/cgroup.events";

/// The cgroup's `cgroup.events` reports it frozen.
pub fn frozen(events: &Path) -> bool {
    std::fs::read_to_string(events).is_ok_and(|s| s.lines().any(|l| l.trim() == "frozen 1"))
}

/// Polls `read` until it reports `target` or below, the sensor goes away, or `max` passes. Returns the last reading
/// and the time waited.
fn wait_cool(
    mut read: impl FnMut() -> Option<f64>,
    target: f64,
    max: Duration,
    mut pause: impl FnMut(),
) -> (Option<f64>, Duration) {
    let start = Instant::now();
    loop {
        let c = read();
        if c.is_none_or(|c| c <= target) || start.elapsed() >= max {
            return (c, start.elapsed());
        }
        pause();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn waits_until_the_cpu_reaches_the_target() {
        let mut temps = [92.0, 80.0, 70.0, 59.0, 50.0].into_iter();
        let mut pauses = 0;
        let (end, _) = wait_cool(|| temps.next(), 60.0, Duration::from_secs(60), || pauses += 1);
        assert_eq!((end, pauses), (Some(59.0), 3));
    }

    #[test]
    fn gives_up_at_the_limit_or_when_the_sensor_goes_away() {
        let (end, waited) = wait_cool(
            || Some(95.0),
            60.0,
            Duration::from_millis(30),
            || {
                std::thread::sleep(Duration::from_millis(5));
            },
        );
        assert_eq!(end, Some(95.0));
        assert!(waited >= Duration::from_millis(30));
        let mut temps = [90.0].into_iter();
        assert_eq!(wait_cool(|| temps.next(), 60.0, Duration::from_secs(60), || {}).0, None);
    }

    #[test]
    fn waits_only_when_user_sessions_are_frozen() {
        let dir = std::env::temp_dir().join(format!("sleep-cooldown-events-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let events = dir.join("cgroup.events");
        std::fs::write(&events, "populated 1\nfrozen 0\n").unwrap();
        assert!(!frozen(&events));
        std::fs::write(&events, "populated 1\nfrozen 1\n").unwrap();
        assert!(frozen(&events));
        assert!(!frozen(&dir.join("missing")));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
