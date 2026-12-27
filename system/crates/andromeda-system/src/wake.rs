//! `Login.WakeAt`: a session names the time of its next alarm, and the computer wakes from sleep for it. Each session
//! has one kernel wake timer here; the kernel gives the earliest one of all to the hardware clock when it goes to sleep.
//! Nothing reads a timer: the session follows the clock itself and only needs the computer awake.

use std::collections::HashMap;
use std::path::Path;
use std::sync::{Arc, Mutex, PoisonError};

use rustix::time::{Itimerspec, TimerfdClockId, TimerfdFlags, TimerfdTimerFlags, Timespec};
use zbus::Connection;
use zbus::fdo::{Error, Result};

use crate::bus::OwnerWatch;

const CLOCKS: &str = "/sys/class/rtc";

struct Wake {
    timer: rustix::fd::OwnedFd,
    _watch: OwnerWatch,
}

/// The wake timers by the unique bus name that asked for them. One ends with its session.
#[derive(Clone, Default)]
pub struct Wakes(Arc<Mutex<HashMap<String, Wake>>>);

/// Whether the kernel lets a hardware clock below `clocks` wake the computer. The firmware may still ignore it.
fn clock_can_wake(clocks: &Path) -> bool {
    clocks.read_dir().is_ok_and(|entries| {
        entries.flatten().any(|clock| {
            std::fs::read_to_string(clock.path().join("device/power/wakeup")).is_ok_and(|s| s.trim() == "enabled")
        })
    })
}

/// The end of a one-shot timer at `usec`, `CLOCK_REALTIME` microseconds.
fn once(usec: u64) -> Itimerspec {
    let at = Timespec {
        tv_sec: i64::try_from(usec / 1_000_000).unwrap_or(i64::MAX),
        // Below a second in nanoseconds: it always fits.
        tv_nsec: i64::try_from(usec % 1_000_000 * 1000).unwrap_or(0),
    };
    Itimerspec { it_interval: Timespec { tv_sec: 0, tv_nsec: 0 }, it_value: at }
}

fn arm(timer: &rustix::fd::OwnedFd, usec: u64) -> Result<()> {
    rustix::time::timerfd_settime(timer, TimerfdTimerFlags::ABSTIME, &once(usec))
        .map(drop)
        .map_err(|e| Error::Failed(format!("wake timer: {e}")))
}

impl Wakes {
    fn all(&self) -> std::sync::MutexGuard<'_, HashMap<String, Wake>> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// Wakes the computer at `usec` for the caller `name`, in place of its earlier time; 0 takes that back.
    pub fn set(&self, conn: &Connection, name: String, usec: u64) -> Result<()> {
        // A test bus runs in containers without a hardware clock and without CAP_WAKE_ALARM.
        let test = crate::polkit::test_bus();
        if !test && !clock_can_wake(Path::new(CLOCKS)) {
            return Err(Error::NotSupported("no clock of this computer can wake it from sleep".into()));
        }
        let mut all = self.all();
        if usec == 0 {
            all.remove(&name);
            return Ok(());
        }
        if let Some(wake) = all.get(&name) {
            return arm(&wake.timer, usec);
        }
        let clock = if test { TimerfdClockId::Realtime } else { TimerfdClockId::RealtimeAlarm };
        let timer = rustix::time::timerfd_create(clock, TimerfdFlags::CLOEXEC | TimerfdFlags::NONBLOCK)
            .map_err(|e| Error::Failed(format!("wake timer: {e}")))?;
        arm(&timer, usec)?;
        let (wakes, conn, owner) = (self.clone(), conn.clone(), name.clone());
        let watch = OwnerWatch::spawn(async move {
            match crate::bus::vanished(&conn, &owner).await {
                Ok(()) => drop(wakes.all().remove(&owner)),
                Err(e) => log::warn!("wake: {owner} not watched: {e}"),
            }
        });
        all.insert(name, Wake { timer, _watch: watch });
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_an_enabled_clock_wakes() {
        let root = std::env::temp_dir().join(format!("andromeda-rtc-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        assert!(!clock_can_wake(&root));
        for (clock, state) in [("rtc0", "disabled\n"), ("rtc1", "enabled\n")] {
            assert!(!clock_can_wake(&root));
            let power = root.join(clock).join("device/power");
            std::fs::create_dir_all(&power).unwrap();
            std::fs::write(power.join("wakeup"), state).unwrap();
        }
        assert!(clock_can_wake(&root));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn microseconds_become_a_time() {
        let at = once(1_766_600_000_250_000).it_value;
        assert_eq!((at.tv_sec, at.tv_nsec), (1_766_600_000, 250_000_000));
        assert_eq!(once(u64::MAX).it_interval.tv_sec, 0);
    }
}
