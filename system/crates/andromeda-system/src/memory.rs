//! `/org/andromeda/System1/Memory`: pressure level from PSI triggers (no timer while the level is normal and the area
//! is not watched), plus avg10 and available memory.

use std::os::fd::OwnedFd;
use std::time::Duration;

use anyhow::{Context, Result};
use rustix::event::{PollFd, PollFlags};
use rustix::fs::{Mode, OFlags};
use tokio::sync::mpsc;
use tokio::time::Instant;
use zbus::fdo::{RequestNameFlags, RequestNameReply};
use zbus::object_server::{InterfaceRef, SignalEmitter};
use zbus::{Connection, interface};

use crate::{guard, jobs, manager};
use andromeda_rt::logged::Logged;

pub const PATH: &str = "/org/andromeda/System1/Memory";
pub const AREA: &str = "memory";
const PSI: &str = "/proc/pressure/memory";
/// Stall per 1 s window: medium 70 ms, critical 150 ms (docs/system-health.md §3.2).
const MEDIUM_US: u64 = 70_000;
const CRITICAL_US: u64 = 150_000;
const STALL_RAM_LINE: f64 = guard::WATCH_LINE;

#[derive(Clone, PartialEq)]
pub struct MemoryData {
    pub level: String,
    pub some_avg10: f64,
    pub full_avg10: f64,
    pub available_bytes: u64,
}

impl Default for MemoryData {
    fn default() -> Self {
        Self { level: "normal".to_owned(), some_avg10: 0.0, full_avg10: 0.0, available_bytes: 0 }
    }
}

#[derive(Default)]
pub struct Memory {
    data: MemoryData,
}

#[interface(name = "org.andromeda.System1.Memory")]
impl Memory {
    /// normal, medium (some stall >= 70 ms per 1 s) or critical (>= 150 ms per 1 s), each only while RAM is 80 % used.
    #[zbus(property)]
    fn level(&self) -> String {
        self.data.level.clone()
    }
    /// PSI `some` avg10 in percent.
    #[zbus(property)]
    fn some_avg10(&self) -> f64 {
        self.data.some_avg10
    }
    /// PSI `full` avg10 in percent.
    #[zbus(property)]
    fn full_avg10(&self) -> f64 {
        self.data.full_avg10
    }
    /// `MemAvailable` from /proc/meminfo.
    #[zbus(property)]
    fn available_bytes(&self) -> u64 {
        self.data.available_bytes
    }
}

/// low-memory-monitor's bus name: `GLib`'s `GMemoryMonitor` (and through it the portal) listens to its owner.
pub const LMM_NAME: &str = "org.freedesktop.LowMemoryMonitor";
const LMM_PATH: &str = "/org/freedesktop/LowMemoryMonitor";
const LMM_ACTIVATABLE: &str = "/usr/share/dbus-1/system-services/org.freedesktop.LowMemoryMonitor.service";

pub struct LowMemoryMonitor;

#[interface(name = "org.freedesktop.LowMemoryMonitor")]
impl LowMemoryMonitor {
    /// `GLib` `GMemoryMonitorWarningLevel`: 50 low, 100 medium, 255 critical.
    #[zbus(signal)]
    async fn low_memory_warning(emitter: &SignalEmitter<'_>, state: u8) -> zbus::Result<()>;
}

/// Takes low-memory-monitor's name when that service is not installed (docs/system-health.md §9).
pub async fn serve_low_memory_monitor(conn: &Connection) -> zbus::Result<bool> {
    if tokio::fs::try_exists(LMM_ACTIVATABLE).await.unwrap_or(false) {
        return Ok(false);
    }
    if conn.request_name_with_flags(LMM_NAME, RequestNameFlags::DO_NOT_QUEUE).await? != RequestNameReply::PrimaryOwner {
        return Ok(false);
    }
    conn.object_server().at(LMM_PATH, LowMemoryMonitor).await?;
    Ok(true)
}

fn warning_byte(level: &str) -> u8 {
    match level {
        "critical" => 255,
        "medium" => 100,
        _ => 0,
    }
}

#[allow(clippy::float_cmp)] // exact change detection: any new value is published
async fn update(conn: &Connection, data: MemoryData) -> zbus::Result<()> {
    let iface: InterfaceRef<Memory> = conn.object_server().interface(PATH).await?;
    let old = std::mem::replace(&mut iface.get_mut().await.data, data.clone());
    let memory = iface.get().await;
    let e = iface.signal_emitter();
    if old.level != data.level {
        memory.level_changed(e).await?;
        if warning_byte(&data.level) > warning_byte(&old.level)
            && let Ok(lmm) = conn.object_server().interface::<_, LowMemoryMonitor>(LMM_PATH).await
        {
            LowMemoryMonitor::low_memory_warning(lmm.signal_emitter(), warning_byte(&data.level)).await?;
        }
    }
    if old.some_avg10 != data.some_avg10 {
        memory.some_avg10_changed(e).await?;
    }
    if old.full_avg10 != data.full_avg10 {
        memory.full_avg10_changed(e).await?;
    }
    if old.available_bytes != data.available_bytes {
        memory.available_bytes_changed(e).await?;
    }
    Ok(())
}

/// (some avg10, full avg10) from the text of a /proc/pressure file.
pub fn parse_psi(text: &str) -> (f64, f64) {
    let avg10 = |kind: &str| {
        text.lines()
            .find(|l| l.starts_with(kind))
            .and_then(|l| l.split_ascii_whitespace().find_map(|f| f.strip_prefix("avg10=")))
            .and_then(|v| v.parse().ok())
            .unwrap_or(0.0)
    };
    (avg10("some "), avg10("full "))
}

/// (`MemAvailable` in bytes, used share of RAM) from /proc/meminfo; unreadable counts as full, so PSI alone decides.
fn ram(meminfo: &str) -> (u64, f64) {
    let available = jobs::meminfo_kb(meminfo, "MemAvailable:").map_or(0, |kb| kb * 1024);
    let used = jobs::pressure(meminfo, false, 0.0).map_or(1.0, |p| p.ram_used);
    (available, used)
}

/// A stall counts only while RAM is short: a cgroup's own `memory.high` stalls its tasks, and PSI counts that
/// system-wide, with RAM to spare (.agent/memory-guard/2-level-gate.md).
fn level(stalled_critical: bool, stalled_medium: bool, ram_used: f64) -> &'static str {
    if ram_used < STALL_RAM_LINE {
        "normal"
    } else if stalled_critical {
        "critical"
    } else if stalled_medium {
        "medium"
    } else {
        "normal"
    }
}

/// A PSI trigger fd that becomes ready (POLLPRI) at most once per window while the stall exceeds `stall_us`.
/// Root (`CAP_SYS_RESOURCE`) may use a 1 s window; others need a multiple of 2 s, so the stall scales with it.
fn trigger(stall_us: u64) -> Result<(OwnedFd, Duration)> {
    for window_s in [1, 2] {
        let fd = rustix::fs::open(PSI, OFlags::RDWR | OFlags::NONBLOCK | OFlags::CLOEXEC, Mode::empty())
            .with_context(|| format!("open {PSI}"))?;
        let spec = format!("some {} {}\0", stall_us * window_s, window_s * 1_000_000);
        if rustix::io::write(&fd, spec.as_bytes()).is_ok() {
            return Ok((fd, Duration::from_secs(window_s)));
        }
    }
    anyhow::bail!("{PSI}: the kernel refused the trigger")
}

#[derive(Clone, Copy)]
enum Fired {
    Medium,
    Critical,
}

/// A thread blocks in poll(2) on both triggers, so a normal level costs no wakeup; it ends on POLLERR.
fn watch_triggers(medium: OwnedFd, critical: OwnedFd) -> Result<mpsc::UnboundedReceiver<Fired>> {
    let (tx, rx) = mpsc::unbounded_channel();
    std::thread::Builder::new().name("psi-triggers".into()).spawn(move || {
        loop {
            let mut fds = [PollFd::new(&medium, PollFlags::PRI), PollFd::new(&critical, PollFlags::PRI)];
            if rustix::event::poll(&mut fds, None).is_err() {
                continue;
            }
            for (fd, kind) in fds.iter().zip([Fired::Medium, Fired::Critical]) {
                let events = fd.revents();
                if events.intersects(PollFlags::ERR | PollFlags::NVAL) {
                    log::warn!("memory: PSI trigger closed by the kernel");
                    return;
                }
                if events.contains(PollFlags::PRI) && tx.send(kind).is_err() {
                    return;
                }
            }
        }
    })?;
    Ok(rx)
}

pub async fn run(conn: Connection) {
    if let Err(e) = follow(&conn).await {
        log::warn!("memory: {e:#}");
        manager::set_area(&conn, AREA, false, &format!("{e:#}")).await.logged("mark memory area off");
    }
}

async fn follow(conn: &Connection) -> Result<()> {
    let (medium, window) = trigger(MEDIUM_US)?;
    let (critical, _) = trigger(CRITICAL_US)?;
    let mut fired = watch_triggers(medium, critical)?;
    // A trigger fires at most once per window; with no event for 1.5 windows the stall is below its threshold.
    let quiet = window + window / 2;
    let mut watched = manager::watched();
    let (mut last_medium, mut last_critical): (Option<Instant>, Option<Instant>) = (None, None);
    let period = Duration::from_secs(1).min(window);
    manager::set_area(conn, AREA, true, "").await?;
    loop {
        let now = Instant::now();
        let recent = |t: Option<Instant>| t.is_some_and(|t| now - t < quiet);
        let (stalled_critical, stalled_medium) = (recent(last_critical), recent(last_medium));
        let (available_bytes, ram_used) = ram(&tokio::fs::read_to_string("/proc/meminfo").await.unwrap_or_default());
        let level = level(stalled_critical, stalled_medium, ram_used);
        // While a stall lasts the timer runs, so RAM crossing the line is seen between trigger events.
        let next = manager::next_sample(&mut watched, AREA, period, stalled_critical || stalled_medium);
        let (some_avg10, full_avg10) = parse_psi(&tokio::fs::read_to_string(PSI).await.unwrap_or_default());
        update(conn, MemoryData { level: level.to_owned(), some_avg10, full_avg10, available_bytes }).await?;
        tokio::select! {
            event = fired.recv() => match event {
                Some(Fired::Medium) => last_medium = Some(Instant::now()),
                Some(Fired::Critical) => last_critical = Some(Instant::now()),
                None => anyhow::bail!("PSI triggers ended"),
            },
            r = next => r?,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::{level, parse_psi, ram};

    #[test]
    fn a_stall_with_ram_to_spare_is_normal() {
        let spare = ram("MemTotal: 1000 kB\nMemAvailable: 500 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n").1;
        let short = ram("MemTotal: 1000 kB\nMemAvailable: 150 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n").1;
        assert_eq!(level(true, true, spare), "normal");
        assert_eq!(level(true, true, short), "critical");
        assert_eq!(level(false, true, short), "medium");
        assert_eq!(level(false, false, short), "normal");
        assert_eq!(level(true, false, ram("").1), "critical");
    }

    #[test]
    fn psi_avg10_of_both_lines() {
        let text = "some avg10=1.25 avg60=0.40 avg300=0.10 total=123\nfull avg10=0.50 avg60=0.00 avg300=0.00 total=9\n";
        assert_eq!(parse_psi(text), (1.25, 0.5));
    }
}
