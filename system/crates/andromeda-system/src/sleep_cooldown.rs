//! Holds suspend-to-idle until the CPU package cools. In s2idle the firmware stops the fans and the CPU stays
//! powered, so a laptop that sleeps right after heavy work can heat-soak until its firmware cuts power. The systemd
//! sleep hook runs after user.slice is frozen, so the CPU idles with the fans still on while it waits. The panel
//! would show the frozen session meanwhile; the wait blanks the backlights and the post hook lights them again.

use std::path::Path;
use std::time::{Duration, Instant};

/// Below this the CPU has shed the heat of a workload.
const TARGET_C: f64 = 60.0;
/// systemd-sleep kills hooks after `DEFAULT_TIMEOUT_USEC` (90 s); suspend goes ahead after this either way.
const MAX_WAIT: Duration = Duration::from_secs(75);
const POLL: Duration = Duration::from_secs(1);
/// Backlights this wait blanked, for the post hook. Outside the daemon's `RuntimeDirectory=`, which a restart clears.
const BLANKED: &str = "/run/andromeda-sleep-blanked";
/// `FB_BLANK_POWERDOWN` and `FB_BLANK_UNBLANK` in a backlight's `bl_power`.
const BL_OFF: &str = "4";
const BL_ON: &str = "0";

/// Pre hook: waits while the CPU is hot, when `action` suspends to idle.
pub fn pre(action: &str, mode: &str) {
    if !matches!(action, "suspend" | "hybrid-sleep" | "suspend-after-failed-hibernate") || mode != "s2idle" {
        return;
    }
    let sys = Path::new("/sys");
    let read = || crate::thermal::cpu_package_c(sys);
    let Some(start) = read().filter(|c| *c > TARGET_C) else { return };
    let blanked = blank(&sys.join("class/backlight"));
    if !blanked.is_empty()
        && let Err(e) = std::fs::write(BLANKED, blanked.join("\n"))
    {
        eprintln!("sleep cooldown: {BLANKED}: {e}");
    }
    let (end, waited) = wait_cool(read, TARGET_C, MAX_WAIT, || std::thread::sleep(POLL));
    eprintln!(
        "sleep cooldown: CPU {start:.0} °C -> {} after {:.0} s (target {TARGET_C:.0} °C)",
        end.map_or_else(|| "unreadable".to_owned(), |c| format!("{c:.0} °C")),
        waited.as_secs_f64()
    );
}

/// Post hook: lights the backlights the pre hook blanked.
pub fn post() {
    let Ok(list) = std::fs::read_to_string(BLANKED) else { return };
    unblank(&list);
    if let Err(e) = std::fs::remove_file(BLANKED) {
        eprintln!("sleep cooldown: {BLANKED}: {e}");
    }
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

/// Powers down every lit backlight under `root`; returns the `bl_power` paths it changed.
fn blank(root: &Path) -> Vec<String> {
    let Ok(entries) = std::fs::read_dir(root) else { return Vec::new() };
    entries
        .flatten()
        .map(|e| e.path().join("bl_power"))
        .filter(|p| std::fs::read_to_string(p).is_ok_and(|s| s.trim() == BL_ON))
        .filter(|p| std::fs::write(p, BL_OFF).is_ok())
        .map(|p| p.to_string_lossy().into_owned())
        .collect()
}

fn unblank(list: &str) {
    for path in list.lines().filter(|l| !l.is_empty()) {
        if let Err(e) = std::fs::write(path, BL_ON) {
            eprintln!("sleep cooldown: {path}: {e}");
        }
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
    fn blanks_lit_backlights_and_lights_only_those() {
        let root = std::env::temp_dir().join(format!("sleep-cooldown-{}", std::process::id()));
        let put = |dev: &str, v: &str| {
            std::fs::create_dir_all(root.join(dev)).unwrap();
            std::fs::write(root.join(dev).join("bl_power"), v).unwrap();
        };
        let get = |dev: &str| std::fs::read_to_string(root.join(dev).join("bl_power")).unwrap();
        put("intel_backlight", "0\n");
        put("already_off", "4\n");
        let blanked = blank(&root);
        assert_eq!((get("intel_backlight").as_str(), get("already_off").as_str()), ("4", "4\n"));
        unblank(&blanked.join("\n"));
        assert_eq!((get("intel_backlight").as_str(), get("already_off").as_str()), ("0", "4\n"));
        std::fs::remove_dir_all(&root).unwrap();
    }
}
