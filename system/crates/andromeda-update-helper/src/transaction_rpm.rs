use std::collections::HashSet;
use std::fs;
use std::io::ErrorKind;
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::SystemTime;

use andromeda_update::rpm::{OUR_REPO, Plan};
use anyhow::{Result, ensure};

use crate::apps::{Report, Stop};
use crate::guard::Journal;

#[path = "transaction_rpm_file.rs"]
pub mod file;
#[cfg(feature = "dnf")]
#[path = "transaction_dnf.rs"]
mod native;
#[cfg(feature = "zypper")]
#[path = "transaction_zypper.rs"]
mod native;

pub enum Event {
    Progress(String, i32, String),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Scope {
    All,
    Andromeda,
}

pub const INSTALLS: bool = false;
pub const NEEDS_SYSTEM: &str = "needs a system update first";

#[derive(Default)]
pub struct Outcome {
    pub targets: Vec<String>,
    pub questions: Vec<String>,
    pub committed: bool,
}

#[derive(Clone, Copy)]
enum Action<'a> {
    Upgrade(Scope),
    Install(&'a str),
    Local(&'a Path),
    Remove(&'a str),
}

type Gate<'a> = dyn FnMut(&Plan) -> Result<bool> + 'a;
type Commit<'a> = dyn FnMut(&Plan) -> Result<SystemTime> + 'a;
type Progress<'a> = dyn FnMut(&str, i32, &str, u64) + 'a;
type Begin<'a> = dyn FnMut(&[String]) -> Result<Journal> + 'a;

fn targets(plan: &Plan) -> Vec<String> {
    plan.incoming
        .iter()
        .map(|change| format!("{} {}", change.package.name, change.package.evr))
        .chain(plan.removed.iter().map(|package| format!("-{}", package.name)))
        .collect()
}

fn protected() -> Result<HashSet<String>> {
    let mut names = ["andromeda-system", "rpm", "glibc", "systemd", "dnf5", "zypper", "libzypp", "gpg-pubkey"]
        .into_iter()
        .map(str::to_owned)
        .collect::<HashSet<_>>();
    for dir in ["/etc/dnf/protected.d", "/etc/yum/protected.d", "/etc/andromeda/protected-packages.d"] {
        let files = match fs::read_dir(dir) {
            Ok(files) => files,
            Err(e) if e.kind() == ErrorKind::NotFound => continue,
            Err(e) => return Err(e.into()),
        };
        for entry in files {
            let path = entry?.path();
            if path.extension().is_some_and(|ext| ext == "conf") {
                let text = fs::read_to_string(path)?;
                names.extend(text.lines().filter_map(|line| {
                    let name = line.split('#').next()?.trim();
                    (!name.is_empty()).then(|| name.to_owned())
                }));
            }
        }
    }
    Ok(names)
}

fn check_removals(plan: &Plan, protected: &HashSet<String>) -> Result<()> {
    for package in &plan.removed {
        if protected.contains(&package.name) {
            return Err(Stop::error("conflict", format!("cannot remove protected package {}", package.name)));
        }
    }
    Ok(())
}

fn removal_questions(plan: &Plan) -> Vec<String> {
    let mut questions: Vec<_> = plan.removed.iter().map(|package| format!("remove {}", package.name)).collect();
    questions.sort_unstable();
    questions.dedup();
    questions
}

fn only_ours(plan: &Plan) -> Result<()> {
    if !plan.removed.is_empty() || plan.incoming.iter().any(|change| change.repo != OUR_REPO) {
        return Err(Stop::error("update-first", format!("{NEEDS_SYSTEM}: additional packages would change")));
    }
    Ok(())
}

fn restart_needed(plan: &Plan) -> bool {
    plan.incoming.iter().any(|change| {
        matches!(
            change.package.name.as_str(),
            "kernel-core"
                | "kernel-default"
                | "kernel-longterm"
                | "kernel-vanilla"
                | "microcode_ctl"
                | "ucode-intel"
                | "ucode-amd"
        )
    })
}

pub fn upgrade(
    scope: Scope,
    add: &[String],
    dry_run: bool,
    accepted: &[String],
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut Begin<'_>,
) -> Result<Outcome> {
    ensure!(add.is_empty(), "installing apps with a system upgrade is unavailable on RPM systems");
    let protected = protected()?;
    let mut outcome = Outcome::default();
    let mut reboot = false;
    let approval = &mut |plan: &Plan| {
        check_removals(plan, &protected)?;
        if scope == Scope::Andromeda {
            only_ours(plan)?;
        }
        outcome.targets = targets(plan);
        outcome.questions = removal_questions(plan);
        reboot = restart_needed(plan);
        Ok(!dry_run && !outcome.targets.is_empty() && crate::helper::consented(&outcome.questions, accepted))
    };
    outcome.committed = native::run(
        Action::Upgrade(scope),
        dry_run,
        None,
        approval,
        &mut |plan| before_commit(&targets(plan))?.start_time(),
        &mut |stage, percent, name, _| {
            let _ = events.send(Event::Progress(stage.to_owned(), percent, name.to_owned()));
        },
    )?;
    if outcome.committed
        && reboot
        && let Err(e) = fs::OpenOptions::new().append(true).create(true).open("/run/reboot-required")
    {
        log::warn!("could not record the need to reboot: {e}");
    }
    Ok(outcome)
}

pub fn install(package: &str, report: &Report, before_commit: &mut Begin<'_>) -> Result<()> {
    ensure!(andromeda_update::rpm::package_name(package), "invalid package name");
    let protected = protected()?;
    native::run(
        Action::Install(package),
        false,
        None,
        &mut |plan| {
            check_removals(plan, &protected)?;
            if !plan.removed.is_empty() {
                return Err(Stop::error("conflict", removal_questions(plan).join(", ")));
            }
            ensure!(
                plan.incoming.is_empty() || plan.incoming.iter().any(|row| row.package.name == package),
                "the transaction plan does not contain {package}"
            );
            Ok(!plan.incoming.is_empty())
        },
        &mut |plan| before_commit(&targets(plan))?.start_time(),
        &mut |_, percent, _, total| report(total.saturating_mul(percent as u64) / 100, total),
    )?;
    Ok(())
}

pub fn remove(package: &str, before_commit: &mut Begin<'_>) -> Result<()> {
    ensure!(andromeda_update::rpm::package_name(package), "invalid package name");
    let protected = protected()?;
    native::run(
        Action::Remove(package),
        false,
        None,
        &mut |plan| {
            check_removals(plan, &protected)?;
            if !plan.incoming.is_empty() || plan.removed.iter().any(|item| item.name != package) {
                return Err(Stop::error("needed", format!("other packages depend on {package}")));
            }
            Ok(!plan.removed.is_empty())
        },
        &mut |plan| before_commit(&targets(plan))?.start_time(),
        &mut |_, _, _, _| {},
    )?;
    Ok(())
}

fn cancelled(stop: Option<&AtomicBool>) -> Result<()> {
    if stop.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
        return Err(Stop::error("cancelled", "cancelled"));
    }
    Ok(())
}

pub fn rejected_before_commit(_error: &anyhow::Error) -> bool {
    #[cfg(feature = "dnf")]
    return native::rejected_before_commit(_error);
    #[cfg(feature = "zypper")]
    false
}

pub fn repair(targets: &[String], since: SystemTime, _accepted: &[String]) -> Result<Vec<String>> {
    #[cfg(feature = "dnf")]
    match native::completed(since) {
        Ok(true) => return Ok(Vec::new()),
        Ok(false) => {}
        Err(e) => log::warn!("could not read the DNF transaction log: {e:#}"),
    }
    #[cfg(feature = "zypper")]
    let _ = since;
    let installed = andromeda_update::rpm::installed()?;
    Err(interrupted(&pending(targets, &installed)))
}

fn pending<'a>(targets: &'a [String], installed: &andromeda_update::rpm::Installed) -> Vec<&'a str> {
    let pending: Vec<_> = targets
        .iter()
        .filter(|line| {
            if let Some(name) = line.strip_prefix('-') {
                installed.keys().any(|(here, _)| here == name)
            } else if let Some((name, version)) = line.split_once(' ') {
                !installed.iter().any(|((here, _), evr)| here == name && evr == version)
            } else {
                true
            }
        })
        .map(String::as_str)
        .collect();
    pending
}

fn interrupted(pending: &[&str]) -> anyhow::Error {
    let details = if pending.is_empty() {
        "the installed versions match the plan, but completion of package scripts is unconfirmed".to_owned()
    } else {
        format!("the RPM database still differs from the plan for {}", pending.join(", "))
    };
    Stop::error("half", format!("interrupted RPM transaction: {details}. See {}.", native::HISTORY))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::apps::reason_of;

    #[test]
    fn protected_removal_is_refused_even_when_the_removal_was_accepted() -> Result<()> {
        let protected = HashSet::from(["andromeda-system".to_owned()]);
        let mut plan = Plan::default();
        #[cfg(feature = "zypper")]
        andromeda_update::rpm::zypper::read(
            include_bytes!("../fixtures/zypper-protected-removal.xml").as_slice(),
            |event| {
                if let andromeda_update::rpm::zypper::Output::Summary(parsed) = event {
                    plan = parsed;
                }
                Ok(())
            },
        )?;
        #[cfg(feature = "dnf")]
        plan.removed.push(andromeda_update::rpm::package("andromeda-system", "x86_64", "2026.12.30-1")?);
        assert_eq!(removal_questions(&plan), ["remove andromeda-system"]);
        let refused = check_removals(&plan, &protected).err().ok_or_else(|| anyhow::anyhow!("removal was allowed"))?;
        assert_eq!(reason_of(&refused), "conflict");
        Ok(())
    }

    #[test]
    fn an_interruption_is_reported_even_when_the_package_database_matches() {
        let targets: Vec<_> = include_str!("../fixtures/rpm-interrupted.targets").lines().map(str::to_owned).collect();
        let mut installed = andromeda_update::rpm::Installed::from([(
            ("curl".to_owned(), "x86_64".to_owned()),
            "8.18.0-2.1".to_owned(),
        )]);
        assert!(pending(&targets, &installed).is_empty());
        assert_eq!(reason_of(&interrupted(&[])), "half");
        installed.insert(("obsolete-tool".into(), "x86_64".into()), "1-1".into());
        assert_eq!(pending(&targets, &installed), ["-obsolete-tool"]);
    }
}
