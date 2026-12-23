//! Report of a kernel that crashed. The kernel writes its last lines to the firmware's storage (pstore), and
//! systemd-pstore.service moves them to `/var/lib/systemd/pstore` at the next start. The report goes to the crash store
//! that `andromeda debug crashes` reads.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use crate::crash::iso_time;
use crate::sleep_report::is_driver_line;

/// Where the records are after systemd-pstore.service ran, and where they stay on a system without it.
const STORES: [&str; 2] = ["/var/lib/systemd/pstore", "/sys/fs/pstore"];
/// The time of the newest record reported.
const SEEN: &str = "kernel-crash-seen";
const KEEP: usize = 5;
const MAX_LINES: usize = 150;
/// Record files are a few KiB each; a larger one is not the kernel's.
const MAX_FILE: u64 = 1 << 20;

/// How the kernel begins to tell of a fault it does not survive, or survives in a bad state.
const FAULTS: [&str; 10] = [
    "BUG: ",
    "Oops: ",
    "Oops - ",
    "Kernel panic ",
    "Unable to handle ",
    "general protection fault",
    "kernel BUG at ",
    "Internal error: ",
    "watchdog: BUG: ",
    "stack segment",
];
/// Lines of a fault beside the ones every driver report keeps. Names of devices, networks and disks are in others.
const FAULT_LINES: [&str; 7] =
    ["CPU: ", "Hardware name: ", "Workqueue: ", "Modules linked in: ", "Tainted: ", "#PF: ", "---[ "];

/// Reports the kernel crashes not reported yet, the newest `KEEP`. Returns the time of the newest record there is.
pub fn report(state: &Path) -> Option<u64> {
    report_from(&STORES.map(Path::new), state)
}

fn report_from(stores: &[&Path], state: &Path) -> Option<u64> {
    let mut records = BTreeMap::new();
    for store in stores {
        collect(store, 0, &mut records);
    }
    let seen_path = state.join(SEEN);
    let seen = std::fs::read_to_string(&seen_path).ok().and_then(|s| s.trim().parse().ok()).unwrap_or(0);
    let mut newest = None;
    for (&time, parts) in records.iter().rev().take(KEEP).rev() {
        let Some(fault) = Fault::parse(&joined(parts)) else { continue };
        newest = Some(time);
        if time > seen {
            save(state, time, &fault);
        }
    }
    if newest.is_some_and(|t| t > seen)
        && let Err(e) = std::fs::write(&seen_path, format!("{}\n", newest.unwrap_or_default()))
    {
        log::warn!("kernel crash: {}: {e}", seen_path.display());
    }
    newest
}

/// The `dmesg` files below `dir`, by the time of their crash.
fn collect(dir: &Path, depth: u8, records: &mut BTreeMap<u64, Vec<PathBuf>>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    let (dirs, files): (Vec<PathBuf>, Vec<PathBuf>) = entries.flatten().map(|e| e.path()).partition(|p| p.is_dir());
    let name = |p: &Path| p.file_name().unwrap_or_default().to_string_lossy().into_owned();
    let mut parts: Vec<PathBuf> = files.iter().filter(|p| name(p).starts_with("dmesg-")).cloned().collect();
    if parts.is_empty() {
        // systemd-pstore joins the parts of a record in this file.
        parts = files.into_iter().filter(|p| name(p) == "dmesg.txt").collect();
    }
    for part in parts {
        let time = record_time(&name(&part)).or_else(|| record_time(&name(dir))).or_else(|| modified(&part));
        if let Some(time) = time {
            records.entry(time).or_default().push(part);
        }
    }
    if depth < 2 {
        for sub in dirs {
            collect(&sub, depth + 1, records);
        }
    }
}

/// The EFI storage names a record after its time in seconds, then a part and a count: "dmesg-efi_pstore-176649480001001".
fn record_time(name: &str) -> Option<u64> {
    let digits = name.rsplit('-').next()?;
    if !digits.bytes().all(|b| b.is_ascii_digit()) || !(digits.len() == 10 || digits.len() == 15) {
        return None;
    }
    digits.get(..10)?.parse().ok().filter(|t| *t > 1_500_000_000)
}

fn modified(path: &Path) -> Option<u64> {
    let time = std::fs::metadata(path).ok()?.modified().ok()?;
    Some(time.duration_since(std::time::UNIX_EPOCH).ok()?.as_secs())
}

/// The kernel saves its log from the end: "Panic#1 Part1" heads the last lines, a higher part the ones before.
fn joined(parts: &[PathBuf]) -> String {
    let number = |text: &str| {
        let digits = text.lines().next()?.rsplit_once(" Part")?.1.trim();
        digits.parse::<u32>().ok()
    };
    let mut texts: Vec<String> = parts
        .iter()
        .filter(|p| std::fs::metadata(p).is_ok_and(|m| m.len() <= MAX_FILE))
        .filter_map(|p| std::fs::read(p).ok())
        .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
        .collect();
    texts.sort_by_key(|text| std::cmp::Reverse(number(text)));
    texts.join("\n")
}

#[derive(Debug, PartialEq, Eq)]
struct Fault {
    message: String,
    /// The kernel function that was running.
    location: String,
    log: String,
}

impl Fault {
    /// None for a record without a fault, as some kernels save one at every shutdown.
    fn parse(record: &str) -> Option<Self> {
        let lines: Vec<&str> = record.lines().filter_map(message).collect();
        let first = lines.iter().position(|line| FAULTS.iter().any(|f| line.starts_with(f)))?;
        let lines = lines.get(first..)?;
        let head = lines.first()?.split(", address: ").next()?;
        let panic = lines.iter().find(|line| line.starts_with("Kernel panic ") && !line.starts_with(head));
        let rip = lines.iter().find_map(|line| line.strip_prefix("RIP: ").or_else(|| line.strip_prefix("pc : ")));
        let mut log = String::new();
        for line in lines
            .iter()
            .filter(|line| is_driver_line(line) || FAULT_LINES.iter().any(|prefix| line.starts_with(prefix)))
            .take(MAX_LINES)
        {
            log.push_str(line);
            log.push('\n');
        }
        Some(Self {
            message: panic.map_or_else(|| head.to_owned(), |panic| format!("{head} | {panic}")),
            // "0010:amdgpu_dm_atomic_commit_tail+0x1b/0x40 [amdgpu]"
            location: rip.map_or("?", |r| r.split_once(':').map_or(r, |(_, function)| function)).to_owned(),
            log,
        })
    }
}

/// The message of a saved line, "<4>[  123.456789][ T1234] message"; None for the heads of parts.
fn message(line: &str) -> Option<&str> {
    let mut rest = line.strip_prefix('<')?.split_once(">[")?.1.split_once(']')?.1;
    if let Some(caller) = rest.trim_start().strip_prefix("[ ").or_else(|| rest.trim_start().strip_prefix('['))
        && let Some((id, after)) = caller.split_once(']')
        && id.trim().strip_prefix(['T', 'C']).is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))
    {
        rest = after;
    }
    Some(rest.strip_prefix(' ').unwrap_or(rest))
}

fn save(state: &Path, time: u64, fault: &Fault) {
    let store = state.join("crashes");
    let path = store.join(format!("kernel-{}-crash.txt", iso_time(time, true)));
    let text = format!(
        "component: kernel\nversion: {}\nsignal: kernel-crash\ntime: {}\nmessage: {}\nlocation: {}\nlog:\n{}",
        env!("CARGO_PKG_VERSION"),
        iso_time(time, false),
        fault.message,
        fault.location,
        fault.log,
    );
    match std::fs::create_dir_all(&store).and_then(|()| std::fs::write(&path, text)) {
        Ok(()) => log::warn!("kernel crash: saved {}", path.display()),
        Err(e) => log::warn!("kernel crash: report {}: {e}", path.display()),
    }
    crate::crashes::prune(&store, "kernel-", ".txt", KEEP);
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    const EARLIER: &str = "Panic#2 Part2\n\
        <6>[ 4201.100000][  T812] wlan0: associated with HomeNetwork\n\
        <1>[ 4242.000001][ T1234] BUG: kernel NULL pointer dereference, address: 0000000000000048\n\
        <1>[ 4242.000002][ T1234] #PF: supervisor read access in kernel mode\n\
        <4>[ 4242.000003][ T1234] Oops: Oops: 0000 [#1] SMP NOPTI\n\
        <4>[ 4242.000004][ T1234] CPU: 3 UID: 0 PID: 1234 Comm: kworker/u33:2 Not tainted 7.3.1-arch1 #1\n\
        <4>[ 4242.000005][ T1234] RIP: 0010:dm_atomic_commit_tail+0x1b/0x40 [amdgpu]\n\
        <4>[ 4242.000006][ T1234] RAX: 0000000000000000 RBX: ffff8881234567c0 RCX: 0000000000000000\n";
    const LAST: &str = "Panic#2 Part1\n\
        <4>[ 4242.000007][ T1234] Call Trace:\n\
        <4>[ 4242.000008][ T1234]  <TASK>\n\
        <4>[ 4242.000009][ T1234]  commit_tail+0x91/0x130\n\
        <6>[ 4242.000010][  T812] wlan0: disconnect from HomeNetwork\n\
        <0>[ 4242.000011][ T1234] Kernel panic - not syncing: Fatal exception\n";

    fn fresh(name: &str) -> PathBuf {
        let root = std::env::temp_dir().join(format!("{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("state")).unwrap();
        root
    }

    #[test]
    fn a_kernel_crash_is_reported_once_without_private_lines() {
        let root = fresh("kernel-crash");
        let record = root.join("pstore/1794478500/001");
        std::fs::create_dir_all(&record).unwrap();
        std::fs::write(record.join("dmesg-efi_pstore-179447850001001"), LAST).unwrap();
        std::fs::write(record.join("dmesg-efi_pstore-179447850002001"), EARLIER).unwrap();
        std::fs::write(record.join("dmesg.txt"), "joined by systemd").unwrap();
        let (store, state) = (root.join("pstore"), root.join("state"));
        assert_eq!(report_from(&[&store], &state), Some(1_794_478_500));
        let path = state.join("crashes/kernel-20261112T101500Z-crash.txt");
        let text = std::fs::read_to_string(&path).unwrap();
        assert!(text.contains("\nsignal: kernel-crash\ntime: 2026-11-12T10:15:00Z\n"), "{text}");
        assert!(
            text.contains(
                "\nmessage: BUG: kernel NULL pointer dereference | Kernel panic - not syncing: Fatal exception\n"
            ),
            "{text}"
        );
        assert!(text.contains("\nlocation: dm_atomic_commit_tail+0x1b/0x40 [amdgpu]\n"), "{text}");
        assert!(text.contains("\nCall Trace:\n <TASK>\n commit_tail+0x91/0x130\nKernel panic"), "{text}");
        assert!(text.contains("Comm: kworker/u33:2"), "{text}");
        for private in ["HomeNetwork", "ffff8881234567c0", "0000000000000048"] {
            assert!(!text.contains(private), "{private}: {text}");
        }
        std::fs::remove_file(&path).unwrap();
        assert_eq!(report_from(&[&store], &state), Some(1_794_478_500));
        assert!(!path.exists(), "reported twice");
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_record_of_a_shutdown_is_no_crash() {
        let root = fresh("kernel-shutdown");
        let store = root.join("pstore");
        std::fs::create_dir_all(&store).unwrap();
        let text = "Shutdown#1 Part1\n<6>[   99.000001] reboot: Power down\n";
        std::fs::write(store.join("dmesg-efi_pstore-179447850001001"), text).unwrap();
        assert_eq!(report_from(&[&store, Path::new("/nonexistent")], &root.join("state")), None);
        assert!(!root.join("state/crashes").exists());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn only_a_time_names_a_record() {
        assert_eq!(record_time("dmesg-efi_pstore-179447850001001"), Some(1_794_478_500));
        assert_eq!(record_time("1794478500"), Some(1_794_478_500));
        assert_eq!(record_time("dmesg-ramoops-0"), None);
        assert_eq!(record_time("dmesg-erst-7577189400000000001"), None);
    }
}
