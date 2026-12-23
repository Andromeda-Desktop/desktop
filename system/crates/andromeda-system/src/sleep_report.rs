//! Reports of sleeps that went wrong, in the crash store that `andromeda debug` reads, and `Power.SleepFault` for the
//! alert. Two cases: a wake that a driver holds up (`sleep_stall.rs`), and a sleep that never came back, known at the
//! next boot from the note [`begin`] leaves and [`end`] removes.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use zbus::Connection;

use crate::crash::{iso_time, now_secs};

const NOTE: &str = "sleep-pending";
const KEEP: usize = 5;
const KERNEL_LINES: &str = "200";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fault {
    /// The machine runs and a driver or a sleep hook holds up the sleep or the wake.
    Stuck,
    /// The machine was off or restarted before the sleep ended.
    Unfinished,
}

impl Fault {
    /// Its name in the report and in `Power.SleepFault`.
    pub const fn name(self) -> &'static str {
        match self {
            Self::Stuck => "stuck",
            Self::Unfinished => "unfinished",
        }
    }
}

fn boot_id() -> String {
    std::fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap_or_default().trim().replace('-', "")
}

/// Leaves the note for the sleep that starts now. The kernel syncs file systems before it suspends.
pub async fn begin(state: &Path) {
    if let Err(e) = tokio::fs::write(state.join(NOTE), format!("{} {}\n", boot_id(), now_secs())).await {
        log::warn!("sleep: note of the pending sleep: {e}");
    }
}

pub async fn end(state: &Path) {
    match tokio::fs::remove_file(state.join(NOTE)).await {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => log::warn!("sleep: note of the pending sleep: {e}"),
        _ => {}
    }
}

/// Boot id and start (unix seconds) of the sleep a note names, when another boot than `boot` left it.
fn unfinished(note: &str, boot: &str) -> Option<(String, u64)> {
    let (id, start) = note.trim().split_once(' ')?;
    let valid = id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit());
    (valid && id != boot).then_some((id.to_owned(), start.parse().ok()?))
}

/// At daemon start: reports the sleep of an earlier boot that never ended.
pub async fn report_unfinished(conn: Connection, state: PathBuf) {
    let Ok(note) = tokio::fs::read_to_string(state.join(NOTE)).await else { return };
    let Some((boot, start)) = unfinished(&note, &boot_id()) else {
        // An earlier daemon of this boot left it and may have missed the end.
        if matches!(crate::login::preparing_for_sleep(&conn).await, Ok(false)) {
            end(&state).await;
        }
        return;
    };
    let kernel = tokio::process::Command::new("journalctl")
        .args(["-k", "--no-pager", "-o", "short-iso", "-n", KERNEL_LINES, "-b", &boot])
        .output()
        .await;
    let log = match kernel {
        Ok(out) => without_addresses(&String::from_utf8_lossy(&out.stdout)),
        Err(e) => format!("journalctl: {e}\n"),
    };
    let message = format!("the sleep that began {} never ended", iso_time(start, false));
    save(state.clone(), Fault::Unfinished, message, String::new(), log).await;
    end(&state).await;
    publish(&conn, Fault::Unfinished, "").await;
}

/// `Power.SleepFault`: the alert's source.
pub async fn publish(conn: &Connection, fault: Fault, driver: &str) {
    let value = (now_secs(), fault.name().to_owned(), driver.to_owned());
    if let Err(e) = crate::power::update(conn, |d| d.sleep_fault = value).await {
        log::warn!("SleepFault: {e}");
    }
}

/// A sleep that ended in this boot leaves no fault, so the next one alerts again.
pub async fn clear(conn: &Connection) {
    if let Err(e) = crate::power::update(conn, |d| d.sleep_fault = (0, String::new(), String::new())).await {
        log::warn!("SleepFault: {e}");
    }
}

/// The report is readable by every user, as each crash report is: a kernel line with a raw address or register stays out.
fn without_addresses(lines: &str) -> String {
    let raw = |line: &str| line.split(|c: char| !c.is_ascii_hexdigit()).any(|word| word.len() >= 12);
    // Audit lines hold logins and command lines.
    lines.lines().filter(|line| !raw(line) && !line.contains("kernel: audit:")).fold(String::new(), |mut out, line| {
        let _ = writeln!(out, "{line}");
        out
    })
}

pub async fn save(state: PathBuf, fault: Fault, message: String, driver: String, log: String) {
    let written = tokio::task::spawn_blocking(move || write(&state, fault, &message, &driver, &log));
    if let Err(e) = written.await {
        log::warn!("sleep: report: {e}");
    }
}

/// Writes the report in the format of crash.rs to `<state>/crashes` and keeps the newest `KEEP`.
fn write(state: &Path, fault: Fault, message: &str, driver: &str, log: &str) {
    let store = state.join("crashes");
    let time = now_secs();
    let path = store.join(format!("sleep-{}-{}.txt", iso_time(time, true), fault.name()));
    let text = format!(
        "component: sleep\nversion: {}\nsignal: {}\ntime: {}\nmessage: {message}\nlocation: {}\nlog:\n{log}",
        env!("CARGO_PKG_VERSION"),
        fault.name(),
        iso_time(time, false),
        if driver.is_empty() { "?" } else { driver },
    );
    match std::fs::create_dir_all(&store).and_then(|()| std::fs::write(&path, text)) {
        Ok(()) => log::warn!("sleep: saved {}", path.display()),
        Err(e) => log::warn!("sleep: report {}: {e}", path.display()),
    }
    crate::crashes::prune(&store, "sleep-", ".txt", KEEP);
}

/// The module of the innermost driver frame in systemd-sleep's kernel stack; empty when no module holds the sleep.
pub fn driver_of(stack: &str) -> &str {
    stack
        .lines()
        .find_map(|line| line.trim_end().strip_suffix(']')?.rsplit_once(" [").map(|(_, module)| module))
        .unwrap_or_default()
}

/// How the alert names `driver`.
pub fn shown_driver(driver: &str) -> String {
    match driver {
        "" => "A driver or a sleep script".to_owned(),
        _ if driver.starts_with("nvidia") => "The NVIDIA graphics driver".to_owned(),
        "amdgpu" => "The AMD graphics driver".to_owned(),
        "i915" | "xe" => "The Intel graphics driver".to_owned(),
        _ => format!("The {driver} driver"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BOOT: &str = "0123456789abcdef0123456789abcdef";

    #[test]
    fn only_another_boots_note_is_an_unfinished_sleep() {
        let note = format!("{BOOT} 1700000000\n");
        assert_eq!(unfinished(&note, BOOT), None);
        assert_eq!(unfinished(&note, "f"), Some((BOOT.to_owned(), 1_700_000_000)));
        assert_eq!(unfinished("--flush 1700000000", "f"), None);
        assert_eq!(unfinished("", "f"), None);
    }

    #[test]
    fn the_driver_is_the_innermost_module() {
        let stack = "[<0>] msleep+0x1b/0x30\n[<0>] nvkms_resume+0x1/0x2 [nvidia_modeset]\n\
                     [<0>] nv_pm_notifier+0x35/0xa0 [nvidia]\n[<0>] pm_suspend+0x1/0x2\n";
        assert_eq!(driver_of(stack), "nvidia_modeset");
        assert_eq!(driver_of("[<0>] do_wait+0x1/0x2\n"), "");
    }

    #[test]
    fn a_report_leaves_out_raw_addresses() {
        let kept = "t kernel: PM: suspend exit\nt kernel: nv_pm_notifier+0x35/0xa0 [nvidia]\n";
        assert_eq!(without_addresses(&format!("{kept}t kernel: RBX: ffff888103a4c000 RCX: 0\n")), kept);
    }
}
