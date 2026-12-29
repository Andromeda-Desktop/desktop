//! Battery drain and hardware sleep residency across each system sleep. The systemd sleep hook
//! (`andromeda-system --sleep-hook pre|post`, run by systemd-sleep around each phase, as root) appends one
//! [`Sample`] line to [`PHASES`]; the daemon reads and removes the file on logind's `PrepareForSleep(false)`, which
//! logind sends after the post hooks ended. Suspend-then-hibernate gives two phases, each with its own pair.

use std::fmt::Write as _;
use std::io::Write as _;
use std::path::Path;

/// In the daemon's `RuntimeDirectory=`; the hook runs outside the unit, so it knows only this default.
const PHASES: &str = "/run/andromeda-system/sleep-phases";
const STATS: &str = "/sys/power/suspend_stats";
/// Intel's counter of time in S0ix (ACPI LPIT), in microseconds; it wraps after days. `intel_pmc_core` cuts each sleep
/// to 32 bits of microseconds before it adds it to `total_hw_sleep`, so there a sleep past 71.6 min counts too little.
const INTEL_RESIDENCY: &str = "/sys/devices/system/cpu/cpuidle/low_power_idle_system_residency_us";
/// Shorter sleeps give no rate: a few minutes of resume work would dominate it.
const MIN_SLEEP_S: f64 = 300.0;

/// One hook run.
#[derive(Clone, Debug, PartialEq)]
pub struct Sample {
    pub post: bool,
    /// `SYSTEMD_SLEEP_ACTION`: suspend, hibernate or suspend-after-failed-hibernate.
    pub action: String,
    /// The selected word of `/sys/power/mem_sleep`: s2idle, shallow or deep.
    pub mode: String,
    pub boot_ns: u64,
    pub mono_ns: u64,
    /// [`INTEL_RESIDENCY`], else `total_hw_sleep`; only S0ix platforms have them.
    pub hw_sleep_us: Option<u64>,
    /// Sum over the system's batteries.
    pub energy_uwh: Option<u64>,
    pub on_battery: bool,
}

/// One sleep, from the first pre hook to the last post hook.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Record {
    /// Time the machine was asleep, all phases.
    pub slept_s: f64,
    /// Battery drain over the whole sleep, when it ran on battery for at least [`MIN_SLEEP_S`].
    pub drain_w: Option<f64>,
    /// Share of suspend-to-idle time in hardware sleep, when the sleep ran on battery, every suspend phase was s2idle
    /// and the platform counts it.
    pub hw_sleep_pct: Option<f64>,
}

impl Sample {
    fn line(&self) -> String {
        let opt = |v: Option<u64>| v.map_or_else(|| "-".to_owned(), |v| v.to_string());
        format!(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
            if self.post { "post" } else { "pre" },
            self.action,
            self.mode,
            self.boot_ns,
            self.mono_ns,
            opt(self.hw_sleep_us),
            opt(self.energy_uwh),
            u8::from(self.on_battery)
        )
    }

    fn parse(line: &str) -> Option<Self> {
        let f: Vec<&str> = line.split('\t').collect();
        let [phase, action, mode, boot, mono, hw, energy, battery] = f.as_slice() else { return None };
        let opt = |s: &str| if s == "-" { Some(None) } else { s.parse().ok().map(Some) };
        Some(Self {
            post: match *phase {
                "pre" => false,
                "post" => true,
                _ => return None,
            },
            action: (*action).to_owned(),
            mode: (*mode).to_owned(),
            boot_ns: boot.parse().ok()?,
            mono_ns: mono.parse().ok()?,
            hw_sleep_us: opt(hw)?,
            energy_uwh: opt(energy)?,
            on_battery: match *battery {
                "0" => false,
                "1" => true,
                _ => return None,
            },
        })
    }
}

/// Builds the record of one sleep from its hook lines; `max_hw_sleep_us` is the longest sleep the platform counts
/// right. None when no pre line has its post line.
pub fn record(text: &str, max_hw_sleep_us: Option<u64>) -> Option<Record> {
    let samples: Vec<Sample> = text.lines().filter_map(Sample::parse).collect();
    let phases: Vec<(&Sample, &Sample)> = samples
        .windows(2)
        .filter_map(|w| (!w[0].post && w[1].post && w[0].action == w[1].action).then_some((&w[0], &w[1])))
        .collect();
    let (first, last) = (phases.first()?.0, phases.last()?.1);
    #[allow(clippy::cast_precision_loss)] // nanoseconds of one sleep
    let asleep = |pre: &Sample, post: &Sample| {
        (post.boot_ns.saturating_sub(pre.boot_ns)).saturating_sub(post.mono_ns.saturating_sub(pre.mono_ns)) as f64 / 1e9
    };
    let slept_s: f64 = phases.iter().map(|(a, b)| asleep(a, b)).sum();
    #[allow(clippy::cast_precision_loss)]
    let wall_s = last.boot_ns.saturating_sub(first.boot_ns) as f64 / 1e9;
    let drain_w = match (first.energy_uwh, last.energy_uwh) {
        (Some(e0), Some(e1)) if first.on_battery && last.on_battery && slept_s >= MIN_SLEEP_S && wall_s > 0.0 => {
            #[allow(clippy::cast_precision_loss)]
            let drained_wh = (i128::from(e0) - i128::from(e1)) as f64 / 1e6;
            Some(drained_wh / (wall_s / 3600.0))
        }
        _ => None,
    };
    // SYSTEMD_SLEEP_ACTION names the phase; a hibernate phase never counts as suspend-to-idle.
    let suspends: Vec<&(&Sample, &Sample)> = phases
        .iter()
        .filter(|(a, _)| matches!(a.action.as_str(), "suspend" | "suspend-after-failed-hibernate"))
        .collect();
    let hw_sleep_pct = (|| {
        if !(first.on_battery && last.on_battery) {
            return None;
        }
        let (mut hw_s, mut s2idle_s) = (0.0, 0.0);
        for (pre, post) in &suspends {
            if pre.mode != "s2idle" {
                return None;
            }
            let us = post.hw_sleep_us?.checked_sub(pre.hw_sleep_us?)?;
            let s = asleep(pre, post);
            #[allow(clippy::cast_precision_loss)]
            if max_hw_sleep_us.is_some_and(|max| s * 1e6 > max as f64) {
                return None;
            }
            #[allow(clippy::cast_precision_loss)]
            {
                hw_s += us as f64 / 1e6;
            }
            s2idle_s += s;
        }
        let pct = 100.0 * hw_s / s2idle_s;
        // The counters and the clocks come from different sources; a share above 105 % is a broken reading.
        (s2idle_s >= MIN_SLEEP_S && pct <= 105.0).then_some(pct.min(100.0))
    })();
    Some(Record { slept_s, drain_w, hw_sleep_pct })
}

/// The daemon's copy of [`PHASES`]: in the one of `RUNTIME_DIRECTORY` that is the daemon's own (tests point it at a temp dir).
pub fn phases_path() -> std::path::PathBuf {
    let dirs = std::env::var_os("RUNTIME_DIRECTORY").unwrap_or_default();
    std::env::split_paths(&dirs)
        .filter(|dir| dir.is_absolute() && !dir.ends_with("faillock"))
        .map(|dir| dir.join("sleep-phases"))
        .next()
        .unwrap_or_else(|| PHASES.into())
}

/// Takes the hook lines left since the last call and returns the sleep they describe.
pub fn take(path: &Path) -> Option<Record> {
    let text = std::fs::read_to_string(path).ok()?;
    if let Err(e) = std::fs::remove_file(path) {
        log::warn!("{}: {e}", path.display());
    }
    record(&text, read_u64(format!("{STATS}/max_hw_sleep")))
}

/// Drops lines from sleeps the daemon did not see end (it was stopped).
pub fn forget(path: &Path) {
    match std::fs::remove_file(path) {
        Ok(()) => log::info!("{}: dropped lines of an earlier sleep", path.display()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => log::warn!("{}: {e}", path.display()),
    }
}

/// The hook: appends this phase's sample. `phase` is systemd-sleep's first argument, `action` its
/// `SYSTEMD_SLEEP_ACTION`.
pub fn hook(phase: &str, action: &str) -> anyhow::Result<()> {
    let post = match phase {
        "pre" => false,
        "post" => true,
        _ => anyhow::bail!("phase {phase:?} is not pre or post"),
    };
    let ns = |id| {
        let t = rustix::time::clock_gettime(id);
        u64::try_from(t.tv_sec).unwrap_or(0) * 1_000_000_000 + u64::try_from(t.tv_nsec).unwrap_or(0)
    };
    let mode = std::fs::read_to_string("/sys/power/mem_sleep").ok().and_then(|s| selected(&s)).unwrap_or_default();
    let (energy_uwh, on_battery) = supplies(Path::new("/sys/class/power_supply"));
    let sample = Sample {
        post,
        action: action.to_owned(),
        mode,
        boot_ns: ns(rustix::time::ClockId::Boottime),
        mono_ns: ns(rustix::time::ClockId::Monotonic),
        hw_sleep_us: hw_sleep_us(Path::new(INTEL_RESIDENCY), &Path::new(STATS).join("total_hw_sleep")),
        energy_uwh,
        on_battery,
    };
    let dir = Path::new(PHASES).parent().unwrap_or(Path::new("/run"));
    std::fs::create_dir_all(dir)?;
    let mut file = std::fs::OpenOptions::new().create(true).append(true).open(PHASES)?;
    file.write_all(sample.line().as_bytes())?;
    Ok(())
}

/// The bracketed word of `/sys/power/mem_sleep`.
pub fn selected(mem_sleep: &str) -> Option<String> {
    let start = mem_sleep.find('[')? + 1;
    let len = mem_sleep[start..].find(']')?;
    Some(mem_sleep[start..start + len].to_owned())
}

/// Energy summed over the system's batteries (µWh), and whether no external supply is online.
fn supplies(root: &Path) -> (Option<u64>, bool) {
    let read = |dir: &Path, name: &str| std::fs::read_to_string(dir.join(name)).ok().map(|s| s.trim().to_owned());
    let num = |dir: &Path, name: &str| read(dir, name).and_then(|s| s.parse::<u64>().ok());
    let (mut energy, mut batteries, mut online) = (Some(0_u64), 0, false);
    let Ok(entries) = std::fs::read_dir(root) else { return (None, false) };
    for dir in entries.flatten().map(|e| e.path()) {
        if read(&dir, "type").as_deref() != Some("Battery") {
            online |= num(&dir, "online") == Some(1);
            continue;
        }
        // A mouse or headset battery has scope Device.
        if read(&dir, "scope").as_deref() == Some("Device") {
            continue;
        }
        let uwh = num(&dir, "energy_now").or_else(|| {
            let (uah, uv) = (num(&dir, "charge_now")?, num(&dir, "voltage_min_design")?);
            Some(uah.checked_mul(uv)? / 1_000_000)
        });
        energy = energy.zip(uwh).map(|(a, b)| a + b);
        batteries += 1;
    }
    (energy.filter(|_| batteries > 0), batteries > 0 && !online)
}

/// Time spent in hardware sleep since boot or longer: only the difference across a sleep means something.
fn hw_sleep_us(intel: &Path, total: &Path) -> Option<u64> {
    read_u64(intel).or_else(|| read_u64(total))
}

fn read_u64(path: impl AsRef<Path>) -> Option<u64> {
    std::fs::read_to_string(path).ok()?.trim().parse().ok()
}

/// One journal line per sleep.
pub fn describe(r: &Record) -> String {
    let mut s = format!("slept {:.0} s", r.slept_s);
    if let Some(w) = r.drain_w {
        let _ = write!(s, ", drained {w:.2} W");
    }
    if let Some(p) = r.hw_sleep_pct {
        let _ = write!(s, ", hardware sleep {p:.0} %");
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample(post: bool, action: &str, boot_s: u64, mono_s: u64, hw_s: Option<u64>, wh: u64) -> String {
        Sample {
            post,
            action: action.into(),
            mode: "s2idle".into(),
            boot_ns: boot_s * 1_000_000_000,
            mono_ns: mono_s * 1_000_000_000,
            hw_sleep_us: hw_s.map(|s| s * 1_000_000),
            energy_uwh: Some(wh * 1_000_000),
            on_battery: true,
        }
        .line()
    }

    #[test]
    fn one_suspend_gives_drain_and_residency() {
        // Asleep 3600 s (boottime moved 3610, monotonic 10), 1800 s of it in hardware sleep, 2 Wh gone.
        let text =
            sample(false, "suspend", 100, 100, Some(50), 50) + &sample(true, "suspend", 3710, 110, Some(1850), 48);
        let r = record(&text, None).unwrap();
        assert!((r.slept_s - 3600.0).abs() < 1e-6);
        assert!((r.hw_sleep_pct.unwrap() - 50.0).abs() < 1e-6);
        assert!((r.drain_w.unwrap() - 2.0 / (3610.0 / 3600.0)).abs() < 1e-6);
    }

    #[test]
    fn suspend_then_hibernate_judges_residency_on_the_suspend_phase_only() {
        // 1000 s of s2idle at full residency, then 7200 s hibernated with no hardware-sleep counter change.
        let text = sample(false, "suspend", 0, 0, Some(0), 50)
            + &sample(true, "suspend", 1000, 0, Some(1000), 49)
            + &sample(false, "hibernate", 1001, 1, Some(1000), 49)
            + &sample(true, "hibernate", 8201, 1, Some(1000), 48);
        let r = record(&text, None).unwrap();
        assert!((r.hw_sleep_pct.unwrap() - 100.0).abs() < 1e-6);
        assert!((r.slept_s - 8200.0).abs() < 1e-6);
        // Without SYSTEMD_SLEEP_ACTION both phases would carry the whole operation's name: no residency.
        let named = text
            .replace("\tsuspend\t", "\tsuspend-then-hibernate\t")
            .replace("\thibernate\t", "\tsuspend-then-hibernate\t");
        assert_eq!(record(&named, None).unwrap().hw_sleep_pct, None);
    }

    #[test]
    fn deep_sleep_or_a_long_sleep_past_the_counter_range_has_no_residency() {
        let deep = sample(false, "suspend", 0, 0, Some(0), 50).replace("s2idle", "deep")
            + &sample(true, "suspend", 1000, 0, Some(0), 49).replace("s2idle", "deep");
        assert_eq!(record(&deep, None).unwrap().hw_sleep_pct, None);
        let text = sample(false, "suspend", 0, 0, Some(0), 50) + &sample(true, "suspend", 1000, 0, Some(1000), 49);
        assert_eq!(record(&text, Some(500_000_000)).unwrap().hw_sleep_pct, None);
        assert!(record(&text, Some(2_000_000_000)).unwrap().hw_sleep_pct.is_some());
    }

    #[test]
    fn intel_residency_goes_before_the_total_that_wraps() {
        let root = std::env::temp_dir().join(format!("hw-sleep-{}", std::process::id()));
        std::fs::create_dir_all(&root).unwrap();
        let (intel, total) = (root.join("intel"), root.join("total"));
        assert_eq!(hw_sleep_us(&intel, &total), None);
        std::fs::write(&total, "7\n").unwrap();
        assert_eq!(hw_sleep_us(&intel, &total), Some(7));
        std::fs::write(&intel, "5000000000\n").unwrap();
        assert_eq!(hw_sleep_us(&intel, &total), Some(5_000_000_000));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_short_sleep_or_one_on_ac_gives_no_rate() {
        let short = sample(false, "suspend", 0, 0, Some(0), 50) + &sample(true, "suspend", 299, 0, Some(299), 49);
        let r = record(&short, None).unwrap();
        assert_eq!((r.drain_w, r.hw_sleep_pct), (None, None));
        let ac = sample(false, "suspend", 0, 0, Some(0), 50).replace("\t1\n", "\t0\n")
            + &sample(true, "suspend", 1000, 0, Some(0), 50);
        assert_eq!((record(&ac, None).unwrap().drain_w, record(&ac, None).unwrap().hw_sleep_pct), (None, None));
    }

    #[test]
    fn a_pre_without_its_post_is_no_sleep() {
        assert_eq!(record(&sample(false, "suspend", 0, 0, None, 50), None), None);
        assert_eq!(record("garbage\n", None), None);
    }

    #[test]
    fn supplies_sum_system_batteries_and_skip_device_ones() {
        let root = std::env::temp_dir().join(format!("sleep-stats-{}", std::process::id()));
        let put = |dev: &str, name: &str, v: &str| {
            std::fs::create_dir_all(root.join(dev)).unwrap();
            std::fs::write(root.join(dev).join(name), v).unwrap();
        };
        put("BAT0", "type", "Battery\n");
        put("BAT0", "energy_now", "40000000\n");
        put("BAT1", "type", "Battery\n");
        put("BAT1", "charge_now", "2000000\n");
        put("BAT1", "voltage_min_design", "11000000\n");
        put("hidpp_battery_0", "type", "Battery\n");
        put("hidpp_battery_0", "scope", "Device\n");
        put("hidpp_battery_0", "energy_now", "999\n");
        put("AC", "type", "Mains\n");
        put("AC", "online", "0\n");
        assert_eq!(supplies(&root), (Some(62_000_000), true));
        put("AC", "online", "1\n");
        assert_eq!(supplies(&root), (Some(62_000_000), false));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn selected_mode() {
        assert_eq!(selected("[s2idle] deep\n").as_deref(), Some("s2idle"));
        assert_eq!(selected("s2idle [deep]\n").as_deref(), Some("deep"));
    }
}
