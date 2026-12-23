//! Reports of sleeps that went wrong, in the crash store that `andromeda debug` reads, and `Power.SleepFault` for the
//! alert. The note that [`begin`] leaves and [`end`] removes shows the next boot a sleep that never came back.

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use zbus::Connection;

use crate::crash::{iso_time, now_secs};

pub const NOTE: &str = "sleep-pending";
const KEEP: usize = 5;
const KERNEL_LINES: &str = "1000";
/// Starts of the kernel lines a report keeps; the one with a space is a stack frame.
const SLEEP_LINES: [&str; 27] = [
    " ",
    "WARNING: ",
    "Oops: ",
    "RIP: ",
    "PM: ",
    "ACPI: ",
    "Freezing ",
    "OOM killer ",
    "Restarting tasks",
    "printk: Suspending console",
    "smpboot: ",
    "Call Trace:",
    "INFO: task ",
    "watchdog: ",
    "rcu: ",
    "Kernel panic ",
    "BUG: ",
    "NVRM: ",
    "nvidia",
    "nouveau ",
    "amdgpu ",
    "i915 ",
    "xe ",
    "[drm",
    "nvme ",
    "pcieport ",
    "xhci_hcd ",
];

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

pub fn boot_id() -> String {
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

/// Boot id and start (unix seconds) that a note names, when another boot than `boot` left it.
pub fn other_boot(note: &str, boot: &str) -> Option<(String, u64)> {
    let (id, start) = note.trim().split_once(' ')?;
    let valid = id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit());
    (valid && id != boot).then_some((id.to_owned(), start.parse().ok()?))
}

/// At daemon start: reports the sleep of an earlier boot that never ended.
pub async fn report_unfinished(conn: Connection, state: PathBuf) {
    let Ok(note) = tokio::fs::read_to_string(state.join(NOTE)).await else { return };
    let Some((boot, start)) = other_boot(&note, &boot_id()) else {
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
        Ok(out) => driver_lines(&String::from_utf8_lossy(&out.stdout)),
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

/// A kernel message about a sleep, a fault or a driver, with no raw address in it.
pub fn is_driver_line(message: &str) -> bool {
    let raw = message.split(|c: char| !c.is_ascii_hexdigit()).any(|word| word.len() >= 12);
    // A driver whose resume fails logs "<driver> <device>: PM: failed to resume".
    !raw && (message.contains(": PM: ") || SLEEP_LINES.iter().any(|prefix| message.starts_with(prefix)))
}

/// The kernel lines about a sleep, a fault or a driver, without the host name and raw addresses. Every user can read
/// the report, and other lines name networks, serial numbers, mounts and logins.
pub fn driver_lines(lines: &str) -> String {
    let mut out = String::new();
    for line in lines.lines() {
        let Some((head, message)) = line.split_once(" kernel: ") else { continue };
        if is_driver_line(message) {
            let time = head.split(' ').next().unwrap_or_default();
            let _ = writeln!(out, "{time} {message}");
        }
    }
    out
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
        assert_eq!(other_boot(&note, BOOT), None);
        assert_eq!(other_boot(&note, "f"), Some((BOOT.to_owned(), 1_700_000_000)));
        assert_eq!(other_boot("--flush 1700000000", "f"), None);
        assert_eq!(other_boot("", "f"), None);
    }

    #[test]
    fn the_driver_is_the_innermost_module() {
        let stack = "[<0>] msleep+0x1b/0x30\n[<0>] nvkms_resume+0x1/0x2 [nvidia_modeset]\n\
                     [<0>] nv_pm_notifier+0x35/0xa0 [nvidia]\n[<0>] pm_suspend+0x1/0x2\n";
        assert_eq!(driver_of(stack), "nvidia_modeset");
        assert_eq!(driver_of("[<0>] do_wait+0x1/0x2\n"), "");
    }

    #[test]
    fn a_report_keeps_only_the_kernel_lines_of_the_sleep() {
        let log = "t1 host kernel: PM: suspend exit\n\
                   t2 host kernel: [UFW BLOCK] IN=wlan0 SRC=192.168.1.7 DST=192.168.1.8\n\
                   t3 host kernel: usb 1-2: SerialNumber: 4C530001\n\
                   t4 host kernel: EXT4-fs (dm-1): mounted filesystem\n\
                   t5 host kernel:  nv_pm_notifier+0x35/0xa0 [nvidia]\n\
                   t6 host kernel:  RBX: ffff888103a4c000 RCX: 0\n\
                   -- Boot --\n\
                   t7 host kernel: r8169 0000:03:00.0: PM: failed to resume async: error -110\n";
        let kept = "t1 PM: suspend exit\nt5  nv_pm_notifier+0x35/0xa0 [nvidia]\n\
                    t7 r8169 0000:03:00.0: PM: failed to resume async: error -110\n";
        assert_eq!(driver_lines(log), kept);
    }
}
