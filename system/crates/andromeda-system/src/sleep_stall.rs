//! Finds a sleep that a driver or a sleep hook holds up. systemd keeps the user sessions frozen and off their VT until
//! every driver's `PM_POST_SUSPEND` step is done, so login.rs must give the session back.

use std::path::{Path, PathBuf};
use std::time::Duration;

use tokio::sync::mpsc::UnboundedSender;
use tokio::time::Instant;
use zbus::Connection;

use crate::sleep_report::{self, Fault};

const POLL: Duration = Duration::from_millis(500);
/// Past the longest cool-down and its hook limit (`sleep_cooldown.rs`).
const ENTRY_LIMIT: Duration = Duration::from_secs(100);
/// A wake ends within about 1.5 s, network and GPU included.
const WAKE_LIMIT: Duration = Duration::from_secs(3);
/// How long after the session is back a wake must still hang for the user to be told.
const ALERT_AFTER: Duration = Duration::from_secs(10);

/// The clocks drift apart by less than this while the machine runs.
const ASLEEP: Duration = Duration::from_secs(1);

/// The machine runs, and the kernel or a sleep hook holds up the way into its sleep or out of it.
#[derive(Debug)]
pub struct StuckSleep;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Late {
    Entry,
    Wake,
}

/// Time the machine has been asleep since boot.
fn slept() -> Duration {
    let read = |id| {
        let t = rustix::time::clock_gettime(id);
        Duration::new(t.tv_sec.unsigned_abs(), u32::try_from(t.tv_nsec).unwrap_or(0))
    };
    read(rustix::time::ClockId::Boottime).saturating_sub(read(rustix::time::ClockId::Monotonic))
}

/// Returns when a sleep is late: not entered after `entry`, or not over `limit` after `woke` turns true. `entry` None:
/// only the wake counts. `slept` growing within `limit` is another sleep, whose wake counts anew.
async fn late(
    woke: impl Fn() -> bool,
    slept: impl Fn() -> Duration,
    entry: Option<Duration>,
    limit: Duration,
    poll: Duration,
) -> Late {
    let entry_end = entry.map(|entry| Instant::now() + entry);
    while !woke() {
        if entry_end.is_some_and(|end| Instant::now() >= end) {
            return Late::Entry;
        }
        tokio::time::sleep(poll).await;
    }
    loop {
        let before = slept();
        tokio::time::sleep(limit).await;
        if slept().saturating_sub(before) < ASLEEP {
            return Late::Wake;
        }
    }
}

/// Whether systemd-sleep with `cmdline` and kernel stack `stack` can hang on its way out of a suspend. The other sleeps
/// wake in the middle, to suspend again or to write the hibernation image: those count only past the suspend.
fn leaves_suspend(cmdline: &str, stack: &str) -> bool {
    !cmdline.contains("hibernate") && !cmdline.contains("hybrid") || past_suspend(stack)
}

/// Whether kernel stack `stack` of systemd-sleep is past the suspend: in the drivers' `PM_POST_SUSPEND` steps (those of
/// `PM_SUSPEND_PREPARE` run through `blocking_notifier_call_chain_robust`) or in the VT's return. The clocks do not
/// show a wake that came at once.
fn past_suspend(stack: &str) -> bool {
    ["blocking_notifier_call_chain+", "pm_restore_console+"].iter().any(|frame| stack.contains(frame))
}

/// The kernel stack of a systemd-sleep that suspends or has not finished leaving a suspend.
fn stuck_sleeper(proc_root: &Path) -> Option<String> {
    crate::diagnostics::sleepers(proc_root).iter().find_map(|dir| {
        let read = |name| std::fs::read_to_string(dir.join(name)).unwrap_or_default();
        let stack = read("stack");
        leaves_suspend(&read("cmdline"), &stack).then_some(stack)
    })
}

/// Runs from logind's `PrepareForSleep(true)`; the caller aborts it when the sleep ends.
pub async fn watch(conn: Connection, state: PathBuf, stuck: UnboundedSender<StuckSleep>) {
    let proc_root = Path::new("/proc");
    let mut before = slept();
    let mut entry = Some(ENTRY_LIMIT);
    loop {
        let woke = || {
            slept().saturating_sub(before) >= ASLEEP
                || stuck_sleeper(proc_root).is_some_and(|stack| past_suspend(&stack))
        };
        let late = late(woke, slept, entry, WAKE_LIMIT, POLL).await;
        entry = None;
        let Some(sleeper) = stuck_sleeper(proc_root) else {
            // Hibernation, or a sleep that just ended.
            before = slept();
            continue;
        };
        // First: the rest writes to the disk, which may be what hangs.
        if stuck.send(StuckSleep).is_err() {
            return;
        }
        let driver = sleep_report::driver_of(&sleeper).to_owned();
        let message = match late {
            Late::Entry => format!("not asleep {} s after the sleep began", ENTRY_LIMIT.as_secs()),
            Late::Wake => format!("the wake did not finish within {} s", WAKE_LIMIT.as_secs()),
        };
        log::error!("sleep: {message}, in {}; blocked tasks:", if driver.is_empty() { "no module" } else { &driver });
        // On its own: the alert must not wait for the disk, and a wake that still ends must not cut the report off.
        let (state, culprit) = (state.clone(), driver.clone());
        tokio::spawn(async move {
            let stacks = log_blocked().await;
            sleep_report::save(state, Fault::Stuck, message, culprit, stacks).await;
        });
        // A slow driver that still finishes ends this task before the user hears of it.
        tokio::time::sleep(ALERT_AFTER).await;
        sleep_report::publish(&conn, Fault::Stuck, &driver).await;
        match late {
            Late::Entry => {}
            Late::Wake => return,
        }
    }
}

/// Logs the kernel stacks of the blocked tasks and returns them.
async fn log_blocked() -> String {
    let stacks = tokio::task::spawn_blocking(|| crate::diagnostics::blocked(Path::new("/proc"))).await;
    let stacks = stacks.unwrap_or_default();
    for line in stacks.lines() {
        log::error!("{line}");
    }
    sync_journal().await;
    stacks
}

/// Forces the journal, the kernel's lines included, to disk.
pub async fn sync_journal() {
    match tokio::process::Command::new("journalctl").arg("--sync").status().await {
        Ok(status) if status.success() => {}
        Ok(status) => log::warn!("sleep: journalctl --sync: {status}"),
        Err(e) => log::warn!("sleep: journalctl --sync: {e}"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    const MS: Duration = Duration::from_millis(1);

    #[tokio::test]
    async fn a_sleep_that_never_starts_is_late_at_the_entry_limit() {
        assert_eq!(late(|| false, || Duration::ZERO, Some(20 * MS), MS, MS).await, Late::Entry);
    }

    #[tokio::test]
    async fn a_sleep_within_the_limit_starts_the_limit_again() {
        let reads = Cell::new(0);
        let slept = || {
            reads.set(reads.get() + 1);
            Duration::from_secs(if reads.get() < 2 { 100 } else { 7300 })
        };
        assert_eq!(late(|| true, slept, None, MS, MS).await, Late::Wake);
        assert_eq!(reads.get(), 4);
    }

    #[tokio::test]
    async fn a_wake_counts_from_the_first_sign_of_it() {
        let reads = Cell::new(0);
        let woke = || {
            reads.set(reads.get() + 1);
            reads.get() > 3
        };
        assert_eq!(late(woke, || Duration::ZERO, Some(Duration::from_secs(60)), MS, MS).await, Late::Wake);
        assert_eq!(reads.get(), 4);
    }

    #[test]
    fn only_the_drivers_wake_steps_are_past_the_suspend() {
        let chain = |robust| {
            format!(
                "[<0>] nv_pm_notifier+0x3/0xa [nvidia]\n[<0>] blocking_notifier_call_chain{robust}+0x4/0x6\n[<0>] pm_suspend+0x1/0x2\n"
            )
        };
        assert!(past_suspend(&chain("")));
        assert!(!past_suspend(&chain("_robust")));
        assert!(past_suspend("[<0>] vt_move_to_console+0x1/0x2\n[<0>] pm_restore_console+0x1/0x2\n"));
    }

    #[tokio::test]
    async fn after_a_late_entry_only_the_wake_counts() {
        let waited = tokio::time::timeout(50 * MS, late(|| false, || Duration::ZERO, None, MS, MS)).await;
        assert!(waited.is_err());
    }

    #[test]
    fn a_wake_in_the_middle_of_a_sleep_is_no_stuck_wake() {
        let suspend = "[<0>] blocking_notifier_call_chain+0x4/0x6\n[<0>] pm_suspend+0x1/0x2\n";
        let again = "[<0>] ksys_sync+0x1/0x2\n[<0>] pm_suspend+0x1/0x2\n";
        let image = "[<0>] swsusp_write+0x1/0x2\n[<0>] hibernate+0x1/0x2\n";
        assert!(leaves_suspend("/usr/lib/systemd/systemd-sleep\0suspend\0", suspend));
        assert!(leaves_suspend("/usr/lib/systemd/systemd-sleep\0suspend\0", ""), "a hook hangs after the suspend");
        assert!(leaves_suspend("/usr/lib/systemd/systemd-sleep\0suspend-then-hibernate\0", suspend));
        assert!(!leaves_suspend("/usr/lib/systemd/systemd-sleep\0suspend-then-hibernate\0", again));
        assert!(!leaves_suspend("/usr/lib/systemd/systemd-sleep\0suspend-then-hibernate\0", image));
        assert!(!leaves_suspend("/usr/lib/systemd/systemd-sleep\0hybrid-sleep\0", image));
    }
}
