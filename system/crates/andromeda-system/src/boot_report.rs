//! Report of a boot that ended without a shutdown: a power cut, a held power button, a kernel that hung or reset. The
//! note that [`begin`] leaves and [`end`] removes shows it to the next boot. The report goes to the crash store that
//! `andromeda debug crashes` reads, with the kernel lines about drivers; the session's own processes report theirs
//! (`protocol/run_record.h`).

use std::fmt::Write as _;
use std::path::{Path, PathBuf};

use crate::crash::{iso_time, now_secs};
use crate::sleep_report::{boot_id, driver_lines, other_boot};

const NOTE: &str = "boot-running";
const KEEP: usize = 5;
const KERNEL_LINES: &str = "1000";

/// Reports an earlier boot that never shut down, then leaves this boot's note. `asleep`: the note of a sleep, which has a
/// report of its own when that boot never ended it (`sleep_report.rs`).
pub async fn begin(state: PathBuf, asleep: String) {
    let earlier = tokio::fs::read_to_string(state.join(NOTE)).await.unwrap_or_default();
    let boot = boot_id();
    let written = tokio::task::spawn_blocking({
        let (state, boot) = (state.clone(), boot.clone());
        move || leave(&state, &format!("{boot} {}\n", now_secs()))
    });
    if let Ok(Err(e)) = written.await {
        log::warn!("boot: note of the running boot: {e}");
    }
    let crashed = tokio::task::spawn_blocking({
        let state = state.clone();
        move || crate::kernel_crash::report(&state)
    });
    let crashed = crashed.await.unwrap_or_else(|e| {
        log::warn!("boot: kernel crash report: {e}");
        None
    });
    let Some((id, start)) = other_boot(&earlier, &boot) else { return };
    // The kernel said why.
    if crashed.is_some_and(|time| time >= start) {
        return;
    }
    if other_boot(&asleep, &boot).is_some_and(|(slept, _)| slept == id) {
        return;
    }
    let last = journal(&["-b", &id, "-n", "1", "-o", "short-unix"]).await;
    // This daemon died before a proper shutdown.
    if last.trim_end().ends_with(": Journal stopped") {
        return;
    }
    let kernel = journal(&["-k", "-b", &id, "-n", KERNEL_LINES, "-o", "short-iso"]).await;
    let written = tokio::task::spawn_blocking(move || {
        write(&state, last_sign(&last).unwrap_or(start), last.is_empty(), &driver_lines(&kernel));
    });
    if let Err(e) = written.await {
        log::warn!("boot: report: {e}");
    }
}

/// This daemon stops as meant: at a shutdown, or for an update that starts it again.
pub async fn end(state: &Path) {
    match tokio::fs::remove_file(state.join(NOTE)).await {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => log::warn!("boot: note of the running boot: {e}"),
        _ => {}
    }
}

fn leave(state: &Path, text: &str) -> std::io::Result<()> {
    use std::io::Write as _;
    let mut file = std::fs::File::create(state.join(NOTE))?;
    file.write_all(text.as_bytes())?;
    file.sync_all()
}

async fn journal(args: &[&str]) -> String {
    match tokio::process::Command::new("journalctl").args(["--no-pager", "-q"]).args(args).output().await {
        Ok(out) => String::from_utf8_lossy(&out.stdout).into_owned(),
        Err(e) => {
            log::warn!("boot: journalctl: {e}");
            String::new()
        }
    }
}

/// The time of a `short-unix` line, "1700000000.123456 host process: message".
fn last_sign(line: &str) -> Option<u64> {
    line.lines().last()?.split('.').next()?.trim().parse().ok()
}

fn write(state: &Path, time: u64, no_journal: bool, kernel: &str) {
    let store = state.join("crashes");
    let path = store.join(format!("boot-{}-power-off.txt", iso_time(time, true)));
    let mut text = format!(
        "component: boot\nversion: {}\nsignal: power-off\ntime: {}\nmessage: the PC restarted or lost power without a \
         shutdown\nlog:\n",
        env!("CARGO_PKG_VERSION"),
        iso_time(time, false),
    );
    if no_journal {
        text.push_str("(the system keeps no journal of that boot)\n");
    } else if kernel.is_empty() {
        text.push_str("(no kernel line about a driver)\n");
    }
    let _ = write!(text, "{kernel}");
    match std::fs::create_dir_all(&store).and_then(|()| std::fs::write(&path, text)) {
        Ok(()) => log::warn!("boot: the last one ended without a shutdown; saved {}", path.display()),
        Err(e) => log::warn!("boot: report {}: {e}", path.display()),
    }
    crate::crashes::prune(&store, "boot-", ".txt", KEEP);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_last_sign_of_life_is_the_last_journal_line() {
        assert_eq!(last_sign("1700000000.123456 host kernel: x\n1700000009.000001 host y: z\n"), Some(1_700_000_009));
        assert_eq!(last_sign(""), None);
        assert_eq!(last_sign("-- No entries --\n"), None);
    }
}
