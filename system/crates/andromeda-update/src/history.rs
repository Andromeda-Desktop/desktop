//! Installed updates, read from the package manager's own log.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use chrono::{DateTime, Local, NaiveDateTime};

/// (unix seconds, [(package, old version, new version)])
pub type Entry = (i64, Vec<(String, String, String)>);

const MAX_ENTRIES: usize = 20;
/// The end of the log that is read; pacman.log grows for years.
const TAIL: u64 = 2 << 20;

/// The end of `file` from its first full line; empty when the log does not exist.
pub fn tail(file: &Path) -> std::io::Result<String> {
    let mut log = match File::open(file) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(String::new()),
        log => log?,
    };
    let skipped = log.metadata()?.len().saturating_sub(TAIL);
    log.seek(SeekFrom::Start(skipped))?;
    let mut bytes = Vec::new();
    log.read_to_end(&mut bytes)?;
    let text = String::from_utf8_lossy(&bytes).into_owned();
    Ok(if skipped == 0 { text } else { text.split_once('\n').map(|(_, rest)| rest.to_owned()).unwrap_or_default() })
}

/// pacman.log: `[2026-12-22T06:25:43+0545] [ALPM] upgraded mesa (1:26.1.1-1 -> 1:26.1.2-1)`, one entry per transaction.
pub fn pacman(text: &str) -> Vec<Entry> {
    let mut entries: Vec<Entry> = Vec::new();
    let mut open = false;
    for line in text.lines() {
        let Some((stamp, event)) = line.strip_prefix('[').and_then(|l| l.split_once("] [ALPM] ")) else { continue };
        if event.starts_with("transaction ") {
            open = false;
            continue;
        }
        let Some((name, versions)) = event.strip_prefix("upgraded ").and_then(|e| e.split_once(" (")) else { continue };
        let Some((old, new)) = versions.trim_end_matches(')').split_once(" -> ") else { continue };
        if !open {
            let Ok(time) = DateTime::parse_from_str(stamp, "%Y-%m-%dT%H:%M:%S%z") else { continue };
            entries.push((time.timestamp(), Vec::new()));
            open = true;
        }
        if let Some((_, packages)) = entries.last_mut() {
            packages.push((name.into(), old.into(), new.into()));
        }
    }
    newest_first(entries)
}

/// apt's history.log: `Start-Date: 2026-12-20  10:11:12`, then `Upgrade: mesa:amd64 (1.0, 1.1), curl:amd64 (2, 3)`.
pub fn apt(text: &str) -> Vec<Entry> {
    let mut entries = Vec::new();
    let mut time = None;
    for line in text.lines() {
        if let Some(stamp) = line.strip_prefix("Start-Date: ") {
            time = NaiveDateTime::parse_from_str(stamp, "%Y-%m-%d  %H:%M:%S")
                .ok()
                .and_then(|t| t.and_local_timezone(Local).earliest())
                .map(|t| t.timestamp());
        } else if let (Some(at), Some(list)) = (time, line.strip_prefix("Upgrade: ")) {
            let packages = list
                .split("), ")
                .filter_map(|item| {
                    let (name, versions) = item.trim_end_matches(')').split_once(" (")?;
                    let (old, new) = versions.split_once(", ")?;
                    Some((name.split(':').next()?.to_owned(), old.to_owned(), new.to_owned()))
                })
                .collect();
            entries.push((at, packages));
        }
    }
    newest_first(entries)
}

fn newest_first(mut entries: Vec<Entry>) -> Vec<Entry> {
    entries.reverse();
    entries.truncate(MAX_ENTRIES);
    entries
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn one_entry_per_pacman_transaction_newest_first() {
        let text = "[2026-12-20T10:00:00+0545] [ALPM] transaction started\n\
            [2026-12-20T10:00:01+0545] [ALPM] upgraded linux (6.1-1 -> 6.2-1)\n\
            [2026-12-20T10:00:02+0545] [ALPM] installed foo (1-1)\n\
            [2026-12-20T10:00:03+0545] [ALPM] upgraded mesa (1:26.1.1-1 -> 1:26.1.2-1)\n\
            [2026-12-20T10:00:04+0545] [ALPM] transaction completed\n\
            [2026-12-21T10:00:00+0545] [PACMAN] Running 'pacman -Syu'\n\
            [2026-12-21T10:00:00+0545] [ALPM] transaction started\n\
            [2026-12-21T10:00:01+0545] [ALPM] upgraded curl (8-1 -> 9-1)\n";
        let entries = pacman(text);
        assert_eq!(entries.iter().map(|e| e.1.len()).collect::<Vec<_>>(), [1, 2]);
        assert_eq!(entries[1].1[1], ("mesa".into(), "1:26.1.1-1".into(), "1:26.1.2-1".into()));
        assert_eq!(entries[1].0, 1_797_740_101);
    }

    #[test]
    fn apt_upgrades_without_the_architecture() {
        let text = "Start-Date: 2026-12-20  10:11:12\nInstall: x:amd64 (1)\n\
            Upgrade: mesa:amd64 (1.0, 1.1), curl:amd64 (2, 3)\nEnd-Date: 2026-12-20  10:12:00\n";
        let entries = apt(text);
        assert_eq!(entries.len(), 1);
        assert_eq!(entries[0].1[1], ("curl".into(), "2".into(), "3".into()));
    }
}
