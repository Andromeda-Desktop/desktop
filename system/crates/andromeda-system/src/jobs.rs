//! The job guard's view of the user's apps: each cgroup under the user manager's `app.slice` split into units the
//! guard may pause (`guard.rs`), and the cgroup freezer that pauses, continues or stops them.

use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};

use crate::guard::{Kind, Pressure, STALL_WATCH_LINE, Unit, UnitKey};
use crate::memory::parse_psi;

/// One process of a cgroup, from `/proc/<pid>/stat` and `status`.
#[derive(Clone, Debug, PartialEq)]
pub struct Proc {
    pub pid: u32,
    pub ppid: u32,
    pub pgrp: u32,
    pub sid: u32,
    pub tty: u32,
    /// The foreground process group of the controlling terminal; 0 or less without one.
    pub tpgid: i64,
    pub start: u64,
    pub comm: String,
    /// `RssAnon + VmSwap`: memory only reclaim to swap or an exit can free; page cache is left out.
    pub bytes: u64,
}

/// A unit with the processes it covers and a name for the notice.
#[derive(Clone, Debug, PartialEq)]
pub struct Job {
    pub unit: Unit,
    pub pids: Vec<(u32, u64)>,
    pub label: String,
}

/// The compositor's clients (`Compositor1.Apps.Windows`): the focused window's process (0: none), and the process of
/// each Wayland client and each mapped window (X11 windows included).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Windows {
    pub focused: u32,
    pub clients: Vec<u32>,
}

/// One unit while a cgroup is split: `root_session`: in the session of the cgroup's root; `terminal`: under a shell
/// that has a terminal (the cgroup's root, or a tab's shell in a terminal that keeps every tab in one cgroup).
struct Part {
    job: Job,
    root_session: bool,
    terminal: bool,
}

struct Split<'a> {
    cgroup: &'a str,
    procs: &'a [Proc],
    by_pid: HashMap<u32, &'a Proc>,
    children: HashMap<u32, Vec<&'a Proc>>,
    parts: Vec<Part>,
}

impl<'a> Split<'a> {
    fn make(&mut self, kind: Kind, head: &Proc, members: &[&Proc], root_session: bool, terminal: bool) {
        let largest = members.iter().max_by_key(|p| p.bytes).map_or(head.comm.as_str(), |p| p.comm.as_str());
        let others = members.len() - 1;
        let label = if others == 0 { largest.to_owned() } else { format!("{largest} and {others} more") };
        let job = Job {
            unit: Unit {
                key: UnitKey { cgroup: self.cgroup.to_owned(), pid: head.pid, start_ticks: head.start },
                kind,
                bytes: members.iter().map(|p| p.bytes).sum(),
                stalled: false,
            },
            pids: members.iter().map(|p| (p.pid, p.start)).collect(),
            label,
        };
        self.parts.push(Part { job, root_session, terminal });
    }

    /// `head` and its descendants in its session: another session under it is a unit of its own.
    fn subtree(&self, head: &'a Proc) -> Vec<&'a Proc> {
        let mut out = vec![head];
        let mut i = 0;
        while let Some(p) = out.get(i).copied() {
            out.extend(self.children.get(&p.pid).into_iter().flatten().filter(|c| c.sid == head.sid));
            i += 1;
        }
        out
    }

    /// The session `head` leads: `head` itself (protected when it is a terminal's shell, i.e. leads a session with a
    /// terminal; a job moved into a scope of its own keeps the terminal but not the lead), the terminal's foreground
    /// job, and each other child subtree; processes of the session whose parent is outside it (reparented orphans)
    /// are subtrees too.
    fn session(&mut self, head: &'a Proc, root_session: bool, terminal: bool) {
        let shell = terminal && head.pid == head.sid;
        self.make(if shell { Kind::Protected } else { Kind::Foreground }, head, &[head], root_session, terminal);
        let sid = head.sid;
        let own: Vec<&Proc> =
            self.children.get(&head.pid).into_iter().flatten().filter(|c| c.sid == sid).copied().collect();
        for child in own {
            if terminal && i64::from(child.pgrp) == head.tpgid {
                self.make(Kind::Foreground, child, &[child], root_session, terminal);
                let below: Vec<&Proc> =
                    self.children.get(&child.pid).into_iter().flatten().filter(|c| c.sid == sid).copied().collect();
                for grandchild in below {
                    self.make(Kind::Subtree, grandchild, &self.subtree(grandchild), root_session, terminal);
                }
            } else {
                self.make(Kind::Subtree, child, &self.subtree(child), root_session, terminal);
            }
        }
        let inside = |pid: u32| self.by_pid.get(&pid).is_some_and(|p| p.sid == sid);
        let orphans: Vec<&Proc> =
            self.procs.iter().filter(|p| p.sid == sid && p.pid != head.pid && !inside(p.ppid)).collect();
        for orphan in orphans {
            self.make(Kind::Subtree, orphan, &self.subtree(orphan), root_session, terminal);
        }
    }
}

/// Splits one cgroup into units (docs/system-health.md §4.4). A unit holding a Wayland client or a window's process
/// is protected: a frozen client stops reading its socket and the compositor drops it once its buffer fills. When the
/// focused window's process is the cgroup's main process, its helpers are protected too. Without a current answer from
/// the compositor (`None`), only units under a terminal can be paused.
pub fn group(cgroup: &str, procs: &[Proc], windows: Option<&Windows>) -> Vec<Job> {
    let by_pid: HashMap<u32, &Proc> = procs.iter().map(|p| (p.pid, p)).collect();
    let Some(root) = procs.iter().filter(|p| !by_pid.contains_key(&p.ppid)).min_by_key(|p| (p.start, p.pid)) else {
        return Vec::new();
    };
    let mut children: HashMap<u32, Vec<&Proc>> = HashMap::new();
    for p in procs {
        children.entry(p.ppid).or_default().push(p);
    }
    let mut split = Split { cgroup, procs, by_pid, children, parts: Vec::new() };
    let in_terminal = root.tty != 0;

    let mut sessions: HashMap<u32, Vec<&Proc>> = HashMap::new();
    for p in procs.iter().filter(|p| p.sid != root.sid) {
        sessions.entry(p.sid).or_default().push(p);
    }
    for members in sessions.into_values() {
        let Some(head) = members.iter().min_by_key(|p| (p.start, p.pid)).copied() else { continue };
        // A tab's shell in a terminal that keeps every tab in its own cgroup (kitty, foot --server): split like a tab.
        if head.tty != 0 && head.pid == head.sid {
            split.session(head, false, true);
        } else {
            split.make(Kind::ForeignSession, head, &members, false, in_terminal);
        }
    }
    split.session(root, true, in_terminal);

    let focused = windows.map_or(0, |w| w.focused);
    let focused_app = focused != 0 && root.pid == focused;
    split
        .parts
        .into_iter()
        .map(|part| {
            let mut job = part.job;
            let client =
                |pid: &u32| windows.is_some_and(|w| w.clients.contains(pid)) || (*pid == focused && focused != 0);
            let helper = focused_app && part.root_session && job.unit.kind != Kind::Protected;
            let unknown = windows.is_none() && !part.terminal;
            if helper || unknown || job.pids.iter().any(|(pid, _)| client(pid)) {
                job.unit.kind = Kind::Protected;
            }
            job
        })
        .collect()
}

/// `/proc/<pid>/stat` fields after the comm: state 0, ppid 1, pgrp 2, session 3, `tty_nr` 4, tpgid 5, starttime 19.
fn parse(pid: u32, stat: &str, status: &str) -> Option<Proc> {
    let open = stat.find('(')?;
    let close = stat.rfind(')')?;
    let comm = stat.get(open + 1..close)?.to_owned();
    let rest: Vec<&str> = stat.get(close + 1..)?.split_whitespace().collect();
    let num = |i: usize| rest.get(i)?.parse::<u32>().ok();
    let kb = |key: &str| status.lines().find(|l| l.starts_with(key))?.split_whitespace().nth(1)?.parse::<u64>().ok();
    Some(Proc {
        pid,
        ppid: num(1)?,
        pgrp: num(2)?,
        sid: num(3)?,
        tty: num(4)?,
        tpgid: rest.get(5)?.parse().ok()?,
        start: rest.get(19)?.parse().ok()?,
        comm,
        bytes: (kb("RssAnon:").unwrap_or(0) + kb("VmSwap:").unwrap_or(0)) * 1024,
    })
}

fn read_proc(pid: u32) -> Option<Proc> {
    let stat = fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    // Kernel threads have no status memory lines; they never sit in app.slice anyway.
    let status = fs::read_to_string(format!("/proc/{pid}/status")).unwrap_or_default();
    parse(pid, &stat, &status)
}

/// The user manager's `app.slice` directory, from this process's own cgroup (it runs under the same manager).
pub fn app_slice() -> Option<PathBuf> {
    let own = fs::read_to_string("/proc/self/cgroup").ok()?;
    let path = own.lines().find_map(|l| l.strip_prefix("0::"))?;
    let end = path.find(".service/").or_else(|| path.ends_with(".service").then(|| path.len() - ".service".len()))?;
    let manager = &path[..end + ".service".len()];
    manager.rsplit('/').next().filter(|m| m.starts_with("user@"))?;
    Some(Path::new("/sys/fs/cgroup").join(manager.trim_start_matches('/')).join("app.slice"))
}

/// The frozen child cgroup that holds a paused job inside the job's own cgroup. A freeze, unlike SIGSTOP, is not
/// reported to the parent: a shell keeps its foreground job and the terminal stays with it. No `.scope` or
/// `.service` suffix, so the compositor still maps the processes to their app.
const PAUSED: &str = "andromeda-guard";

fn pids_of(dir: &Path) -> Vec<u32> {
    fs::read_to_string(dir.join("cgroup.procs"))
        .map(|list| list.lines().filter_map(|l| l.trim().parse().ok()).collect())
        .unwrap_or_default()
}

/// The units of `app.slice`, or of its one cgroup `within`, with the processes of a paused job counted in their own
/// cgroup, and the paused cgroups seen.
pub fn scan(app_slice: &Path, within: Option<&str>, windows: Option<&Windows>) -> (Vec<Job>, Vec<String>) {
    let mut jobs = Vec::new();
    let mut paused = Vec::new();
    let mut dirs = vec![app_slice.join(within.unwrap_or_default())];
    while let Some(dir) = dirs.pop() {
        if within.is_none() {
            let Ok(entries) = fs::read_dir(&dir) else { continue };
            let children = entries.flatten().filter(|e| e.file_type().is_ok_and(|t| t.is_dir())).map(|e| e.path());
            dirs.extend(children.filter(|d| !d.ends_with(PAUSED)));
        }
        let cgroup = dir.strip_prefix(app_slice).map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
        let mut pids = pids_of(&dir);
        if dir.join(PAUSED).is_dir() {
            pids.extend(pids_of(&dir.join(PAUSED)));
            paused.push(cgroup.clone());
        }
        let procs: Vec<Proc> = pids.into_iter().filter_map(read_proc).collect();
        if !procs.is_empty() {
            let stalled = stall(&dir) >= STALL_WATCH_LINE;
            jobs.extend(group(&cgroup, &procs, windows).into_iter().map(|mut job| {
                job.unit.stalled = stalled;
                job
            }));
        }
    }
    (jobs, paused)
}

/// `full avg10` of a cgroup, the number systemd-oomd compares with its pressure limit; 0 when it cannot be read.
pub fn stall(cgroup: &Path) -> f64 {
    parse_psi(&fs::read_to_string(cgroup.join("memory.pressure")).unwrap_or_default()).1
}

/// Pages read back after memory dropped them, and KiB read from disks, since the start; `None` when not known.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reads {
    again: u64,
    kib: u64,
}

fn reads(vmstat: &str) -> Option<Reads> {
    let value =
        |key: &str| vmstat.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(' ')?.trim().parse::<u64>().ok());
    Some(Reads { again: value("workingset_refault_file")?, kib: value("pgpgin")? })
}

/// The share of RAM the zram swap devices take (`/proc/swaps`; `mem_used_total`, the third field of `mm_stat`).
fn packed(swaps: &str, meminfo: &str, mm_stat: impl Fn(&str) -> Option<String>) -> f64 {
    let devices = swaps.lines().filter_map(|l| l.split_whitespace().next()?.strip_prefix("/dev/zram"));
    let bytes: u64 = devices
        .filter_map(|n| mm_stat(&format!("/sys/block/zram{n}/mm_stat"))?.split_whitespace().nth(2)?.parse::<u64>().ok())
        .sum();
    #[allow(clippy::cast_precision_loss)] // a share of the total
    meminfo_kb(meminfo, "MemTotal:").filter(|t| *t > 0).map_or(0.0, |total| bytes as f64 / 1024.0 / total as f64)
}

/// Whether at least an eighth of what was read between two looks was in memory shortly before. The kernel counts only
/// some of those pages (not the ones read around them, nor another app's), so a computer that stands still shows a
/// fifth to a half; a copy or a first start reads new files and shows next to none.
fn again_and_again(before: Reads, now: Reads) -> bool {
    let again_kib = now.again.saturating_sub(before.again) * 4;
    again_kib >= 256 && again_kib * 8 >= now.kib.saturating_sub(before.kib)
}

/// How long the apps wait for files that memory just dropped, as `Pressure::reread` has it.
fn reread(app_slice: &Path, before: Option<Reads>, now: Option<Reads>) -> f64 {
    let (Some(before), Some(now)) = (before, now) else { return 0.0 };
    if !again_and_again(before, now) {
        return 0.0;
    }
    parse_psi(&fs::read_to_string(app_slice.join("io.pressure")).unwrap_or_default()).1
}

/// What one look at the apps' waiting gives: see `Pressure`. `reads` is `before` of a later look.
#[derive(Debug, Default)]
pub struct Waits {
    pub stall: f64,
    pub reread: f64,
    pub packed: f64,
    pub reads: Option<Reads>,
}

pub fn waits(app_slice: &Path, before: Option<Reads>, meminfo: &str) -> Waits {
    let read = |path: &str| fs::read_to_string(path).unwrap_or_default();
    let reads = reads(&read("/proc/vmstat"));
    Waits {
        stall: stall(app_slice),
        reread: reread(app_slice, before, reads),
        packed: packed(&read("/proc/swaps"), meminfo, |path| fs::read_to_string(path).ok()),
        reads,
    }
}

/// Freezes the job's processes in `<cgroup>/andromeda-guard`; again on each tick, it moves the ones that started since.
/// A pid whose start time changed belongs to another process and stays where it is.
pub fn pause(app_slice: &Path, job: &Job) -> std::io::Result<()> {
    let dir = app_slice.join(&job.unit.key.cgroup).join(PAUSED);
    match fs::create_dir(&dir) {
        Err(e) if e.kind() != std::io::ErrorKind::AlreadyExists => return Err(e),
        _ => {}
    }
    fs::write(dir.join("cgroup.freeze"), "1")?;
    let inside = pids_of(&dir);
    for &(pid, start) in &job.pids {
        if inside.contains(&pid) || read_proc(pid).is_none_or(|p| p.start != start) {
            continue;
        }
        if let Err(e) = fs::write(dir.join("cgroup.procs"), pid.to_string()) {
            // ESRCH: it exited since the scan.
            log::debug!("guard: move {pid}: {e}");
        }
    }
    Ok(())
}

/// Thaws a paused cgroup and moves its processes back to their own cgroup, then removes it.
pub fn resume(app_slice: &Path, cgroup: &str) -> std::io::Result<()> {
    let parent = app_slice.join(cgroup);
    let dir = parent.join(PAUSED);
    fs::write(dir.join("cgroup.freeze"), "0")?;
    for pid in pids_of(&dir) {
        if let Err(e) = fs::write(parent.join("cgroup.procs"), pid.to_string()) {
            log::debug!("guard: move back {pid}: {e}");
        }
    }
    fs::remove_dir(&dir)
}

/// Kills every process of a paused cgroup; `resume` removes the empty cgroup on a later tick.
pub fn stop(app_slice: &Path, cgroup: &str) -> std::io::Result<()> {
    fs::write(app_slice.join(cgroup).join(PAUSED).join("cgroup.kill"), "1")
}

/// A process the guard ended because everything was full.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ended {
    pub pid: u32,
    pub start: u64,
    pub comm: String,
    /// Its cgroup in the slice.
    pub cgroup: String,
}

/// From this `oom_score_adj` on a process is one its app can lose: a page of a browser.
const PAGE_ADJ: i32 = 300;

/// Ends the process of `app_slice` that the kernel would choose, the one with the highest `oom_score`. A page goes at
/// once; an app is asked first, so that it can save, and `before` names the one asked the last time.
pub fn end_one(app_slice: &Path, before: Option<&Ended>) -> Option<Ended> {
    let number =
        |pid: u32, file: &str| fs::read_to_string(format!("/proc/{pid}/{file}")).ok()?.trim().parse::<i32>().ok();
    let mut dirs = vec![app_slice.to_owned()];
    let mut first: Option<(i32, u32, PathBuf)> = None;
    while let Some(dir) = dirs.pop() {
        let entries = fs::read_dir(&dir).into_iter().flatten().flatten();
        dirs.extend(entries.filter(|e| e.file_type().is_ok_and(|t| t.is_dir())).map(|e| e.path()));
        for pid in pids_of(&dir) {
            if let Some(score) = number(pid, "oom_score")
                && first.as_ref().is_none_or(|(best, ..)| score > *best)
            {
                first = Some((score, pid, dir.clone()));
            }
        }
    }
    let (_, pid, dir) = first?;
    // The handle comes first: what is read after it is about the process it holds, not about a later one with this pid.
    let raw = rustix::process::Pid::from_raw(i32::try_from(pid).ok()?)?;
    let handle = rustix::process::pidfd_open(raw, rustix::process::PidfdFlags::empty()).ok()?;
    let proc = read_proc(pid)?;
    if !pids_of(&dir).contains(&pid) {
        return None;
    }
    let cgroup = dir.strip_prefix(app_slice).ok()?.to_string_lossy().into_owned();
    let ended = Ended { pid, start: proc.start, comm: proc.comm, cgroup };
    let at_once = before == Some(&ended) || number(pid, "oom_score_adj").is_some_and(|adj| adj >= PAGE_ADJ);
    let signal = if at_once { rustix::process::Signal::KILL } else { rustix::process::Signal::TERM };
    rustix::process::pidfd_send_signal(&handle, signal).ok()?;
    Some(ended)
}

pub fn meminfo_kb(text: &str, key: &str) -> Option<u64> {
    text.lines().find(|l| l.starts_with(key))?.split_whitespace().nth(1)?.parse().ok()
}

/// RAM and swap use as systemd-oomd counts them (oomd-util.c: `MemTotal - MemAvailable`, `SwapTotal - SwapFree`).
/// Without swap, swap counts as full, so RAM alone decides.
pub fn pressure(meminfo: &str, critical: bool, stall: f64) -> Option<Pressure> {
    let total = meminfo_kb(meminfo, "MemTotal:")?;
    let available = meminfo_kb(meminfo, "MemAvailable:")?;
    let swap_total = meminfo_kb(meminfo, "SwapTotal:").unwrap_or(0);
    let swap_free = meminfo_kb(meminfo, "SwapFree:").unwrap_or(0);
    #[allow(clippy::cast_precision_loss)] // shares of totals
    let share = |used: u64, total: u64| if total == 0 { 1.0 } else { used as f64 / total as f64 };
    Some(Pressure {
        ram_used: share(total.saturating_sub(available), total),
        swap_used: share(swap_total.saturating_sub(swap_free), swap_total),
        critical,
        stall,
        reread: 0.0,
        packed: 0.0,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const MB: u64 = 1 << 20;

    fn p(pid: u32, parent: u32, pgrp: u32, sid: u32, comm: &str, mb: u64) -> Proc {
        Proc {
            pid,
            ppid: parent,
            pgrp,
            sid,
            tty: 0,
            tpgid: -1,
            start: u64::from(pid),
            comm: comm.to_owned(),
            bytes: mb * MB,
        }
    }

    fn tty(mut proc: Proc, tpgid: u32) -> Proc {
        proc.tty = 34820;
        proc.tpgid = i64::from(tpgid);
        proc
    }

    fn kinds(jobs: &[Job]) -> Vec<(u32, Kind, u64, usize)> {
        let mut out: Vec<_> =
            jobs.iter().map(|j| (j.unit.key.pid, j.unit.kind, j.unit.bytes / MB, j.pids.len())).collect();
        out.sort_by_key(|t| t.0);
        out
    }

    /// The tab measured on 2026-12-12: fish leads the tab's session, claude is in the foreground with clangd in its
    /// group, an agent tool runs a headless session in its own session, and that session's portals were reparented
    /// to the user manager (pid 995, outside the cgroup).
    #[test]
    fn a_tab_splits_into_shell_agent_tools_and_leaked_sessions() {
        let procs = [
            tty(p(10, 3444, 10, 10, "fish", 3), 20),
            tty(p(20, 10, 20, 10, "claude", 230), 20),
            tty(p(30, 20, 20, 10, "clangd.main", 2900), 20),
            p(40, 20, 40, 40, "bash", 4),
            p(41, 40, 41, 40, "bash", 4),
            p(42, 41, 41, 40, "andromeda", 125),
            p(43, 41, 41, 40, "andromeda-files", 155),
            p(44, 995, 41, 40, "xdg-desktop-portal", 20),
        ];
        assert_eq!(
            kinds(&group("tab.scope", &procs, None)),
            vec![
                (10, Kind::Protected, 3, 1),
                (20, Kind::Foreground, 230, 1),
                (30, Kind::Subtree, 2900, 1),
                (40, Kind::ForeignSession, 308, 5),
            ]
        );
    }

    /// A job started from a tab in a scope of its own (tools/scope.sh: a headless compositor) keeps the tab's terminal
    /// but not its session's lead: it is pausable, not a shell.
    #[test]
    fn a_scoped_job_from_a_tab_is_not_a_shell() {
        let procs = [tty(p(50, 10, 50, 10, "andromeda", 6000), 50), tty(p(51, 50, 50, 10, "Xwayland", 80), 50)];
        assert_eq!(
            kinds(&group("dev-headless-1a2b.scope", &procs, Some(&Windows::default()))),
            vec![(50, Kind::Foreground, 6000, 1), (51, Kind::Foreground, 80, 1)]
        );
    }

    /// A human's build in the foreground: make is the foreground unit, each compiler its own subtree; a background
    /// job of the shell is a subtree too.
    #[test]
    fn a_typed_build_and_a_background_job() {
        let procs = [
            tty(p(10, 1, 10, 10, "fish", 3), 20),
            tty(p(20, 10, 20, 10, "make", 5), 20),
            tty(p(21, 20, 20, 10, "cc1plus", 800), 20),
            tty(p(22, 20, 20, 10, "cc1plus", 900), 20),
            tty(p(30, 10, 30, 10, "python3", 4000), 20),
        ];
        assert_eq!(
            kinds(&group("tab.scope", &procs, Some(&Windows::default()))),
            vec![
                (10, Kind::Protected, 3, 1),
                (20, Kind::Foreground, 5, 1),
                (21, Kind::Subtree, 800, 1),
                (22, Kind::Subtree, 900, 1),
                (30, Kind::Subtree, 4000, 1),
            ]
        );
    }

    fn windows(focused: u32, clients: &[u32]) -> Windows {
        Windows { focused, clients: clients.to_vec() }
    }

    /// An app without a terminal: a Wayland client is always protected; its helpers (renderers) only while its
    /// window is focused. Not a client, both are units like any other; with no answer from the compositor, neither.
    #[test]
    fn a_wayland_client_and_a_focused_apps_helpers_are_protected() {
        let procs = [p(10, 1, 10, 10, "browser", 900), p(11, 10, 10, 10, "renderer", 1500)];
        let headless = kinds(&group("app.scope", &procs, Some(&Windows::default())));
        assert_eq!(headless, vec![(10, Kind::Foreground, 900, 1), (11, Kind::Subtree, 1500, 1)]);
        let unfocused = kinds(&group("app.scope", &procs, Some(&windows(99, &[10, 99]))));
        assert_eq!(unfocused, vec![(10, Kind::Protected, 900, 1), (11, Kind::Subtree, 1500, 1)]);
        let focused = kinds(&group("app.scope", &procs, Some(&windows(10, &[10]))));
        assert_eq!(focused, vec![(10, Kind::Protected, 900, 1), (11, Kind::Protected, 1500, 1)]);
        let unknown = kinds(&group("app.scope", &procs, None));
        assert_eq!(unknown, vec![(10, Kind::Protected, 900, 1), (11, Kind::Protected, 1500, 1)]);
    }

    /// A terminal that keeps every tab in its own cgroup (kitty): each tab's shell leads a session with a terminal and
    /// is split like a tab, so a build stops alone and the shell stays; with no answer from the compositor, the tabs'
    /// jobs can still be paused, the terminal itself not.
    #[test]
    fn tabs_of_a_terminal_in_one_cgroup_keep_their_shells() {
        let procs = [
            p(10, 1, 10, 10, "kitty", 200),
            tty(p(20, 10, 20, 20, "fish", 3), 30),
            tty(p(30, 20, 30, 20, "make", 5), 30),
            tty(p(31, 30, 30, 20, "cc1plus", 4000), 30),
            tty(p(40, 10, 40, 40, "fish", 3), 40),
        ];
        let tabs = vec![
            (10, Kind::Protected, 200, 1),
            (20, Kind::Protected, 3, 1),
            (30, Kind::Foreground, 5, 1),
            (31, Kind::Subtree, 4000, 1),
            (40, Kind::Protected, 3, 1),
        ];
        assert_eq!(kinds(&group("kitty.scope", &procs, Some(&windows(10, &[10])))), tabs);
        assert_eq!(kinds(&group("kitty.scope", &procs, None)), tabs);
    }

    /// Seen live: Firefox opened from a terminal runs inside the Terminal app's scope. With its window focused, its
    /// whole subtree is protected; the rest of the scope is not.
    #[test]
    fn a_focused_window_inside_another_apps_scope_is_protected() {
        let procs = [
            p(10, 1, 10, 10, "andromeda-terminal", 300),
            p(20, 10, 20, 10, "firefox", 600),
            p(21, 20, 20, 10, "Isolated Web Co", 900),
            p(30, 10, 30, 10, "clangd", 2000),
        ];
        assert_eq!(
            kinds(&group("app.scope", &procs, Some(&windows(20, &[10, 20])))),
            vec![(10, Kind::Protected, 300, 1), (20, Kind::Protected, 1500, 2), (30, Kind::Subtree, 2000, 1)]
        );
    }

    /// On a scope of its own: a paused subtree is frozen and its root keeps running; resume thaws it and removes the
    /// cgroup; stop kills only the subtree. `cargo test -p andromeda-system freezes_ -- --ignored`.
    #[test]
    #[ignore = "starts a scope under the user manager"]
    fn freezes_resumes_and_stops_one_subtree_of_a_real_scope() {
        let slice = app_slice().expect("runs under a user manager");
        let unit = format!("guard-io-test-{}.scope", std::process::id());
        let mut root = std::process::Command::new("systemd-run")
            .args(["--user", "--scope", "--quiet", "--collect", &format!("--unit={unit}"), "sh", "-c"])
            .arg("sh -c 'sleep 300 & sleep 300' & exec sleep 300")
            .spawn()
            .expect("systemd-run");
        let job = || {
            for _ in 0..100 {
                let (jobs, _) = scan(&slice, None, Some(&Windows::default()));
                let found = jobs.into_iter().find(|j| j.unit.key.cgroup == unit && j.unit.kind == Kind::Subtree);
                if let Some(job) = found.filter(|j| j.pids.len() == 3) {
                    return job;
                }
                std::thread::sleep(std::time::Duration::from_millis(50));
            }
            panic!("no subtree of three in {unit}");
        };
        let state = |pid: u32| {
            fs::read_to_string(format!("/proc/{pid}/stat")).ok().map(|s| s.contains(") S ") || s.contains(") R "))
        };
        let events = || fs::read_to_string(slice.join(&unit).join(PAUSED).join("cgroup.events")).unwrap_or_default();
        let paused = job();
        pause(&slice, &paused).expect("pause");
        for _ in 0..100 {
            if events().contains("frozen 1") {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        assert!(events().contains("frozen 1"), "not frozen: {}", events());
        assert_eq!(pids_of(&slice.join(&unit).join(PAUSED)).len(), 3);
        let windows = Windows::default();
        let (all, frozen) = scan(&slice, None, Some(&windows));
        assert_eq!(frozen, vec![unit.clone()], "the paused cgroup is reported");
        let of_unit: Vec<Job> = all.into_iter().filter(|j| j.unit.key.cgroup == unit).collect();
        assert_eq!(scan(&slice, Some(&unit), Some(&windows)), (of_unit, frozen), "a scan of one cgroup sees the same");
        let again = job();
        assert_eq!(again.unit.key, paused.unit.key, "the frozen job keeps its key in its own cgroup");

        resume(&slice, &unit).expect("resume");
        assert!(!slice.join(&unit).join(PAUSED).exists());
        assert!(paused.pids.iter().all(|(pid, _)| state(*pid) == Some(true)), "every process runs again");

        pause(&slice, &job()).expect("pause again");
        stop(&slice, &unit).expect("stop");
        for _ in 0..100 {
            if pids_of(&slice.join(&unit).join(PAUSED)).is_empty() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        assert!(pids_of(&slice.join(&unit).join(PAUSED)).is_empty(), "the stopped job is gone");
        assert!(root.try_wait().ok().flatten().is_none(), "the scope's root survives the stop");
        resume(&slice, &unit).expect("an empty paused cgroup is removed");
        let _ = root.kill();
        let _ = root.wait();
    }

    /// Prints the live units, largest first: `cargo test -p andromeda-system live_units -- --ignored --nocapture`.
    #[test]
    #[ignore = "reads the running session"]
    fn live_units() {
        let Some(slice) = app_slice() else { return };
        let (mut jobs, _) = scan(&slice, None, None);
        jobs.sort_by_key(|j| std::cmp::Reverse(j.unit.bytes));
        for j in jobs.iter().take(15) {
            println!("{:>6} MB {:?} {} [{}]", j.unit.bytes / MB, j.unit.kind, j.label, j.unit.key.cgroup);
        }
    }

    #[test]
    fn pressure_matches_oomd_and_treats_no_swap_as_full() {
        let info = "MemTotal: 1000 kB\nMemFree: 50 kB\nMemAvailable: 100 kB\nSwapTotal: 2000 kB\nSwapFree: 200 kB\n";
        let none = Pressure { ram_used: 0.0, swap_used: 0.0, critical: true, stall: 0.0, reread: 0.0, packed: 0.0 };
        let got = pressure(info, false, 0.0).unwrap_or(none);
        assert!((got.ram_used - 0.9).abs() < 1e-9 && (got.swap_used - 0.9).abs() < 1e-9, "{got:?}");
        let no_swap = "MemTotal: 1000 kB\nMemAvailable: 100 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n";
        assert!(pressure(no_swap, false, 0.0).is_some_and(|p| (p.swap_used - 1.0).abs() < 1e-9));
    }

    #[test]
    fn zram_swap_counts_with_the_ram_it_takes() {
        let swaps =
            "Filename Type Size Used Priority\n/dev/zram0 partition 2000 1500 100\n/dev/sda2 partition 9 0 -2\n";
        let stat =
            |path: &str| (path == "/sys/block/zram0/mm_stat").then(|| "2657000 800000 512000 0 512000 6".to_owned());
        assert!((packed(swaps, "MemTotal: 1000 kB\n", stat) - 0.5).abs() < 1e-9);
        assert!(packed("Filename Type\n/dev/sda2 partition 9 0 -2\n", "MemTotal: 1000 kB\n", stat) < 1e-9);
    }

    #[test]
    fn files_read_again_are_told_from_new_ones() {
        let look = |again: u64, kib: u64| {
            reads(&format!("pgpgin {kib}\nworkingset_refault_anon 9\nworkingset_refault_file {again}\n"))
        };
        let (Some(before), Some(again), Some(copy)) = (look(100, 5_000), look(1_100, 9_000), look(200, 90_000)) else {
            panic!("vmstat not read");
        };
        assert!(again_and_again(before, again));
        assert!(!again_and_again(before, copy));
        assert!(!again_and_again(before, before));
        assert_eq!(reads("pgpgin 7\n"), None);
    }

    #[test]
    fn stat_with_spaces_in_comm_parses() {
        let stat = "42 (Web Content) S 10 41 40 0 -1 4194560 0 0 0 0 1 2 0 0 20 0 9 0 777 0 0";
        let status = "Name:\tWeb Content\nRssAnon:\t   100 kB\nVmSwap:\t    28 kB\n";
        let proc = parse(42, stat, status);
        assert_eq!(
            proc,
            Some(Proc {
                pid: 42,
                ppid: 10,
                pgrp: 41,
                sid: 40,
                tty: 0,
                tpgid: -1,
                start: 777,
                comm: "Web Content".to_owned(),
                bytes: 128 * 1024,
            })
        );
    }

    #[test]
    fn a_page_goes_first_and_at_once_an_app_is_asked_first() {
        use std::os::unix::process::ExitStatusExt as _;
        use std::process::{Child, Command};
        let root = std::env::temp_dir().join(format!("end-one-{}", std::process::id()));
        // `trap ''`: an app that does not end when asked.
        let start = |unit: &str, adj: i32, script: &str| -> Child {
            let child = Command::new("sh").args(["-c", script]).spawn().unwrap();
            fs::write(format!("/proc/{}/oom_score_adj", child.id()), adj.to_string()).unwrap();
            fs::create_dir_all(root.join(unit)).unwrap();
            fs::write(root.join(unit).join("cgroup.procs"), format!("{}\n", child.id())).unwrap();
            child
        };
        let wait = "while :; do sleep 0.05; done";
        let mut page = start("app-browser.scope", 700, wait);
        let mut app = start("app-x.slice/app-editor.scope", 299, &format!("trap '' TERM; {wait}"));
        std::thread::sleep(std::time::Duration::from_millis(200));
        let ended = end_one(&root, None).unwrap();
        assert_eq!((ended.pid, ended.cgroup.as_str()), (page.id(), "app-browser.scope"));
        assert_eq!(page.wait().unwrap().signal(), Some(9));
        fs::write(root.join("app-browser.scope/cgroup.procs"), "").unwrap();
        let ended = end_one(&root, Some(&ended)).unwrap();
        assert_eq!((ended.pid, ended.cgroup.as_str()), (app.id(), "app-x.slice/app-editor.scope"));
        std::thread::sleep(std::time::Duration::from_millis(200));
        assert!(app.try_wait().unwrap().is_none());
        assert_eq!(end_one(&root, Some(&ended)), Some(ended));
        assert_eq!(app.wait().unwrap().signal(), Some(9));
        fs::write(root.join("app-x.slice/app-editor.scope/cgroup.procs"), "").unwrap();
        assert_eq!(end_one(&root, None), None);
        fs::remove_dir_all(&root).unwrap();
    }
}
