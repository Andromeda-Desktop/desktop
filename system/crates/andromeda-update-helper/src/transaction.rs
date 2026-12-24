//! The system upgrade on libalpm, the equivalent of `pacman -Syu` without `--noconfirm`: any question libalpm asks
//! (a replacement, a conflict, a provider, a key) gets the safe answer, is recorded, and stops the transaction, so the
//! page can show it instead of a default answer being taken (docs/system.md §1). Blocking: runs on its own thread.

use std::cell::RefCell;
use std::rc::Rc;

use alpm::{Alpm, PrepareData, Progress, Question, TransFlag};
use anyhow::{Context, Result, anyhow, bail};

use crate::apps::{Report, Stop};

pub enum Event {
    /// (stage, percent 0-100, package)
    Progress(String, i32, String),
}

/// What an upgrade covers.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Scope {
    /// The full system upgrade.
    All,
    /// Only the packages of the Andromeda repository; refused when they need a newer system package.
    Andromeda,
}

pub struct Outcome {
    /// Packages the transaction installs or upgrades ("name version"), then those it removes ("-name").
    pub targets: Vec<String>,
    /// Questions libalpm asked, at prepare and at commit; with `committed` false, the ones that stopped the run.
    pub questions: Vec<String>,
    pub committed: bool,
}

fn stage(progress: Progress) -> &'static str {
    match progress {
        Progress::AddStart | Progress::UpgradeStart | Progress::DowngradeStart | Progress::ReinstallStart => "install",
        Progress::RemoveStart => "remove",
        Progress::ConflictsStart => "conflicts",
        Progress::DiskspaceStart => "disk space",
        Progress::IntegrityStart => "integrity",
        Progress::LoadStart => "load",
        Progress::KeyringStart => "keyring",
    }
}

/// A question whose text is in `accepted` gets "yes"; any other gets the safe answer.
fn record_questions(alpm: &Alpm, asked: &Rc<RefCell<Vec<String>>>, accepted: &[String]) {
    let asked = asked.clone();
    let accepted = accepted.to_vec();
    alpm.set_question_cb((), move |question, ()| {
        let yes = |text: &String| crate::helper::accepts(&accepted, text);
        let text = match question.question() {
            Question::InstallIgnorepkg(mut q) => {
                let text = format!("install {} although IgnorePkg lists it", q.pkg().name());
                q.set_install(yes(&text));
                text
            }
            Question::Replace(q) => {
                let text = format!("replace {} with {}/{}", q.oldpkg().name(), q.newdb().name(), q.newpkg().name());
                q.set_replace(yes(&text));
                text
            }
            Question::Conflict(mut q) => {
                let conflict = q.conflict();
                let text = format!("{} conflicts with {}", conflict.package1().name(), conflict.package2().name());
                q.set_remove(yes(&text));
                text
            }
            Question::Corrupted(mut q) => {
                let text = format!("{} is corrupted", q.filepath());
                q.set_remove(yes(&text));
                text
            }
            // Skipping drops the packages from the upgrade either way; the consent is the commit itself.
            Question::RemovePkgs(mut q) => {
                q.set_skip(true);
                let names: Vec<&str> = q.packages().iter().map(|p| p.name()).collect();
                format!("remove {} {UNMET}", names.join(", "))
            }
            Question::SelectProvider(mut q) => {
                q.set_index(0);
                let names: Vec<&str> = q.providers().iter().map(|p| p.name()).collect();
                format!("{PROVIDER} {}: {}", q.depend(), names.join(", "))
            }
            Question::ImportKey(mut q) => {
                let text = format!("import PGP key {} ({})", q.fingerprint(), q.uid());
                q.set_import(yes(&text));
                text
            }
        };
        log::warn!("question: {text}");
        asked.borrow_mut().push(text);
    });
}

/// Adds each installed package that has a newer version in the Andromeda repository.
fn add_andromeda(alpm: &Alpm) -> Result<()> {
    let db = alpm.syncdbs().iter().find(|db| db.name() == andromeda_update::repo::PACMAN_REPO);
    let db = db.context("no [andromeda] repository in pacman.conf")?;
    for pkg in db.pkgs() {
        let Ok(local) = alpm.localdb().pkg(pkg.name()) else { continue };
        // IgnorePkg / IgnoreGroup: held, as the full upgrade keeps them.
        if pkg.should_ignore() {
            continue;
        }
        if pkg.version().vercmp(local.version()) == std::cmp::Ordering::Greater {
            alpm.trans_add_pkg(pkg).map_err(|e| anyhow!("add {}: {e}", pkg.name()))?;
        }
    }
    Ok(())
}

/// An Andromeda update that also upgrades an installed system package is a partial upgrade: refused.
fn refuse_system_upgrades(alpm: &Alpm) -> Result<()> {
    let system: Vec<&str> = alpm
        .trans_add()
        .iter()
        .filter(|p| p.db().is_some_and(|db| db.name() != andromeda_update::repo::PACMAN_REPO))
        .filter(|p| alpm.localdb().pkg(p.name()).is_ok())
        .map(|p| p.name())
        .collect();
    if system.is_empty() {
        return Ok(());
    }
    Err(anyhow!("{NEEDS_SYSTEM}: {}", system.join(", ")))
}

/// pacman's built-in `SYSHOOKDIR`, ahead of the configured `HookDir`s so those override it by name.
const SYSTEM_HOOK_DIR: &str = "/usr/share/libalpm/hooks/";
/// The start of the question text for several packages that do the same.
const PROVIDER: &str = "choose a provider for";
/// The end of the question text for a package libalpm would drop for unmet dependencies.
const UNMET: &str = "(their dependencies cannot be met)";

/// The message start the page shows as "update the system first".
pub const NEEDS_SYSTEM: &str = "needs a system update first";

/// `dry_run`: prepares against the databases as they are (no sync: a sync without the upgrade would leave a partial
/// upgrade state) and lists the targets. Otherwise syncs, prepares and commits.
/// libalpm set up as pacman sets it up from pacman.conf.
fn open() -> Result<(pacmanconf::Config, Alpm)> {
    let conf = pacmanconf::Config::new().context("pacman-conf")?;
    let mut alpm = alpm_utils::alpm_with_conf(&conf).context("libalpm")?;
    // alpm_with_conf sets IgnorePkg but not IgnoreGroup.
    alpm.set_ignoregroups(conf.ignore_group.iter()).context("IgnoreGroup")?;
    // pacman-conf omits the system hook dir that pacman adds itself; without it no kernel, initramfs or depmod hook runs.
    let hook_dirs: Vec<&str> =
        std::iter::once(SYSTEM_HOOK_DIR).chain(conf.hook_dir.iter().map(String::as_str)).collect();
    alpm.set_hookdirs(hook_dirs.iter()).context("HookDir")?;
    Ok((conf, alpm))
}

/// Reinstalls the journalled targets (`name version`; `-name` removals are skipped) from the synced databases, so
/// every package of a cut-off commit is complete and its hooks run. The packages come from the cache the commit
/// filled.
pub fn repair(targets: &[String], journal_time: std::time::SystemTime) -> Result<()> {
    let (_, mut alpm) = open()?;
    let lock = std::path::PathBuf::from(alpm.lockfile());
    // A lock older than the journal is the cut-off commit's own; a newer one belongs to a live pacman run.
    if std::fs::metadata(&lock).and_then(|m| m.modified()).is_ok_and(|t| t <= journal_time) {
        std::fs::remove_file(&lock).context("stale database lock")?;
    }
    alpm.trans_init(TransFlag::NONE).context("start transaction")?;
    let result = (|| -> Result<()> {
        for name in targets.iter().filter(|t| !t.starts_with('-')).filter_map(|t| t.split(' ').next()) {
            if let Some(pkg) = alpm.syncdbs().find_satisfier(name) {
                alpm.trans_add_pkg(pkg).map_err(|e| anyhow!("{name}: {e}"))?;
            }
        }
        alpm.trans_prepare().map_err(|e| anyhow!("prepare: {e}"))?;
        alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"))?;
        Ok(())
    })();
    let _ = alpm.trans_release();
    result
}

/// Installs one package with what it needs, from the databases as they are: a sync without an upgrade would leave a
/// partial upgrade, and so would a new package that brings newer ones for what is here.
pub fn install(package: &str, report: &Report, before_commit: &mut dyn FnMut(&[String]) -> Result<()>) -> Result<()> {
    let (conf, mut alpm) = open()?;
    let asked = Rc::new(RefCell::new(Vec::new()));
    // Of several packages that do the same the first one, as pacman offers; any other question stops the install.
    record_questions(&alpm, &asked, &[]);
    alpm.trans_init(TransFlag::NONE).map_err(why)?;
    let result = (|| -> Result<()> {
        let found = alpm.syncdbs().iter().find_map(|db| db.pkg(package).ok());
        let found = found.ok_or_else(|| Stop::error("gone", format!("no repository has {package}")))?;
        if alpm.localdb().pkg(package).is_ok() {
            return Ok(());
        }
        alpm.trans_add_pkg(found).map_err(|e| anyhow!("add {package}: {e}"))?;
        alpm.trans_prepare().map_err(|e| match e.data() {
            Some(PrepareData::UnsatisfiedDeps(missing)) => {
                let deps: Vec<String> = missing.iter().map(|m| m.depend().to_string()).collect();
                Stop::error("update-first", format!("{package} needs {}", deps.join(", ")))
            }
            Some(PrepareData::ConflictingDeps(_)) => Stop::error("conflict", format!("prepare: {e}")),
            _ => anyhow!("prepare: {e}"),
        })?;
        refuse_questions(&asked)?;
        let newer: Vec<&str> =
            alpm.trans_add().iter().map(|p| p.name()).filter(|name| alpm.localdb().pkg(*name).is_ok()).collect();
        if !newer.is_empty() {
            return Err(Stop::error("update-first", format!("{package} needs newer {}", newer.join(", "))));
        }
        if let Some(removed) = alpm.trans_remove().iter().next() {
            return Err(Stop::error("conflict", format!("{package} would remove {}", removed.name())));
        }
        let targets: Vec<String> = alpm.trans_add().iter().map(|p| format!("{} {}", p.name(), p.version())).collect();
        let total = alpm.trans_add().iter().map(|p| u64::try_from(p.download_size()).unwrap_or(0)).sum::<u64>();
        before_commit(&targets)?;
        report(0, total);
        let report = report.clone();
        let done = RefCell::new(std::collections::HashMap::<String, u64>::new());
        alpm.set_dl_cb((), move |file, event, ()| {
            let bytes = match event.event() {
                alpm::DownloadEvent::Progress(p) => p.downloaded,
                alpm::DownloadEvent::Completed(c) => c.total,
                _ => return,
            };
            // A signature counts for nothing in the size of a package.
            if std::path::Path::new(file).extension().is_none_or(|end| end != "sig") {
                let mut done = done.borrow_mut();
                done.insert(file.to_owned(), u64::try_from(bytes).unwrap_or(0));
                report(done.values().sum::<u64>().min(total), total);
            }
        });
        let answer = alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"));
        refuse_questions(&asked)?;
        answer.map_err(|e| why_not(&e, &alpm))
    })();
    let _ = alpm.trans_release();
    drop(conf);
    result
}

/// Removes one package and what only it needed (`pacman -Rs`).
pub fn remove(package: &str, before_commit: &mut dyn FnMut(&[String]) -> Result<()>) -> Result<()> {
    let (_, mut alpm) = open()?;
    let asked = Rc::new(RefCell::new(Vec::new()));
    record_questions(&alpm, &asked, &[]);
    alpm.trans_init(TransFlag::RECURSE).map_err(why)?;
    let result = (|| -> Result<()> {
        let Ok(here) = alpm.localdb().pkg(package) else { return Ok(()) };
        alpm.trans_remove_pkg(here).map_err(|e| anyhow!("remove {package}: {e}"))?;
        alpm.trans_prepare().map_err(|e| match e.data() {
            Some(PrepareData::UnsatisfiedDeps(missing)) => {
                let by: Vec<&str> = missing.iter().map(alpm::DepMissing::target).collect();
                Stop::error("needed", format!("{} needs {package}", by.join(", ")))
            }
            _ => anyhow!("prepare: {e}"),
        })?;
        refuse_questions(&asked)?;
        let targets: Vec<String> = alpm.trans_remove().iter().map(|p| format!("-{}", p.name())).collect();
        before_commit(&targets)?;
        alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"))
    })();
    let _ = alpm.trans_release();
    result
}

fn refuse_questions(asked: &Rc<RefCell<Vec<String>>>) -> Result<()> {
    let asked = asked.borrow();
    match asked.iter().find(|q| !q.starts_with(PROVIDER)) {
        Some(q) if q.starts_with("import PGP key") => Err(Stop::error("signature", q.clone())),
        Some(q) => Err(Stop::error("conflict", q.clone())),
        None => Ok(()),
    }
}

/// The databases are locked while pacman runs somewhere else.
fn why(e: alpm::Error) -> anyhow::Error {
    if e == alpm::Error::HandleLock { Stop::error("busy", e.to_string()) } else { anyhow!("start transaction: {e}") }
}

/// Arch's servers keep only the latest file of a package, so old databases ask for ones that are gone.
fn why_not(e: &anyhow::Error, alpm: &Alpm) -> anyhow::Error {
    const OLD: std::time::Duration = std::time::Duration::from_secs(2 * 24 * 3600);
    let text = format!("{e:#}");
    let reason = match alpm.last_error() {
        alpm::Error::DiskSpace => "space",
        alpm::Error::PkgInvalidSig | alpm::Error::PkgMissingSig | alpm::Error::PkgInvalidChecksum => "signature",
        alpm::Error::Retrieve | alpm::Error::ExternalDownload | alpm::Error::Libcurl => {
            let written =
                std::fs::metadata(std::path::Path::new(alpm.dbpath()).join("sync")).and_then(|m| m.modified());
            let old = written.is_ok_and(|t| t.elapsed().is_ok_and(|age| age > OLD));
            if old { "update-first" } else { "network" }
        }
        _ => "other",
    };
    Stop::error(reason, text)
}

/// `before_commit` runs once the commit is certain (the snapshot); its error stops the upgrade.
/// `accepted`: the questions the user answered "yes". The commit runs only when the user accepted every question the
/// prepare asked; a commit-time question that is not accepted gets the safe answer, and its failure ends the run with
/// the questions (nothing committed).
pub fn upgrade(
    scope: Scope,
    dry_run: bool,
    accepted: &[String],
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<()>,
) -> Result<Outcome> {
    let (conf, mut alpm) = open()?;
    let asked = Rc::new(RefCell::new(Vec::new()));
    record_questions(&alpm, &asked, accepted);
    if !dry_run {
        match scope {
            Scope::All => {
                alpm.syncdbs_mut().update(false).context("sync databases")?;
            }
            // Only our database: the others stay at the state the installed system came from, so dependencies
            // resolve against it, never against newer Arch packages.
            Scope::Andromeda => {
                let mut only = conf.clone();
                only.repos.retain(|r| r.name == andromeda_update::repo::PACMAN_REPO);
                if only.repos.is_empty() {
                    bail!("no [andromeda] repository in pacman.conf");
                }
                let mut ours = alpm_utils::alpm_with_conf(&only).context("libalpm")?;
                ours.syncdbs_mut().update(false).context("sync database")?;
            }
        }
    }
    // A preview takes no database lock, so it never blocks a pacman run.
    alpm.trans_init(if dry_run { TransFlag::NO_LOCK } else { TransFlag::NONE }).context("start transaction")?;
    let result = (|| -> Result<Outcome> {
        match scope {
            Scope::All => alpm.sync_sysupgrade(false).context("system upgrade")?,
            Scope::Andromeda => add_andromeda(&alpm)?,
        }
        alpm.trans_prepare().map_err(|e| match (scope, e.data()) {
            // Our packages need a newer system package than the installed system's databases offer.
            (Scope::Andromeda, Some(PrepareData::UnsatisfiedDeps(missing))) => {
                let deps: Vec<String> = missing.iter().map(|m| m.depend().to_string()).collect();
                anyhow!("{NEEDS_SYSTEM}: {}", deps.join(", "))
            }
            (_, Some(PrepareData::UnsatisfiedDeps(missing))) => {
                let deps: Vec<String> = missing
                    .iter()
                    .map(|m| match m.causing_pkg() {
                        Some(by) => format!("{by} breaks {} needed by {}", m.depend(), m.target()),
                        None => format!("{} needs {}", m.target(), m.depend()),
                    })
                    .collect();
                anyhow!("unmet dependencies: {}", deps.join("; "))
            }
            (_, Some(PrepareData::ConflictingDeps(conflicts))) => {
                let pairs: Vec<String> = conflicts
                    .iter()
                    .map(|c| format!("{} conflicts with {}", c.package1().name(), c.package2().name()))
                    .collect();
                anyhow!("conflicting packages: {}", pairs.join("; "))
            }
            _ => anyhow!("prepare: {e}"),
        })?;
        if scope == Scope::Andromeda {
            refuse_system_upgrades(&alpm)?;
        }
        let mut targets: Vec<String> =
            alpm.trans_add().iter().map(|p| format!("{} {}", p.name(), p.version())).collect();
        targets.extend(alpm.trans_remove().iter().map(|p| format!("-{}", p.name())));
        let questions = asked.borrow().clone();
        if dry_run || !crate::helper::consented(&questions, accepted) || targets.is_empty() {
            return Ok(Outcome { targets, questions, committed: false });
        }
        before_commit(&targets)?;
        alpm.set_progress_cb(events.clone(), |p: Progress, pkg: &str, percent: i32, _: usize, _: usize, tx| {
            let _ = tx.send(Event::Progress(stage(p).to_owned(), percent, pkg.to_owned()));
        });
        alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"))?;
        let questions = asked.borrow().clone();
        Ok(Outcome { targets, questions, committed: true })
    })();
    let _ = alpm.trans_release();
    // A safe answer often makes libalpm fail (a conflict not removed, a key not imported): the question is the cause.
    let questions = asked.borrow().clone();
    // libalpm asks to drop a package whose dependencies the installed system's databases cannot meet.
    if scope == Scope::Andromeda && questions.iter().any(|q| q.ends_with(UNMET)) {
        return Err(anyhow!("{NEEDS_SYSTEM}: {}", questions.join("; ")));
    }
    match result {
        Err(_) if !crate::helper::consented(&questions, accepted) => {
            Ok(Outcome { targets: Vec::new(), questions, committed: false })
        }
        Err(e) if !dry_run && scope == Scope::All => {
            Err(e.context("the package databases were refreshed, nothing was upgraded"))
        }
        other => other,
    }
}
