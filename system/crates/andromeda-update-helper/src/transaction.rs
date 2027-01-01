//! The system upgrade on libalpm, the equivalent of `pacman -Syu` without `--noconfirm`: any question libalpm asks
//! (a replacement, a conflict, a provider, a key) gets the safe answer, is recorded, and stops the transaction, so the
//! page can show it instead of a default answer being taken (docs/system.md §1). Blocking: runs on its own thread.

use std::cell::{Cell, RefCell};
use std::path::Path;
use std::rc::Rc;

use alpm::{Alpm, EventType, PackageReason, PrepareData, Progress, Question, TransFlag, Usage};
use andromeda_rt::proxy::Relay;
use anyhow::{Context, Result, anyhow, bail};

use crate::apps::{Report, Stop};
use crate::databases::{self, Databases};
use crate::fetch::{Fetch, Listener};
use crate::guard::Journal;

pub enum Event {
    /// (stage, percent 0-100, package)
    Progress(String, i32, String),
    /// Added names that no sync database holds.
    NotFound(Vec<String>),
}

pub const INSTALLS: bool = true;

/// Ends the journal line of a new package that only came in as a dependency.
const DEPENDENCY: &str = " dependency";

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

fn ignored(name: &str) -> String {
    format!("install {name} although IgnorePkg lists it")
}

/// A question whose text is in `accepted` gets "yes"; any other gets the safe answer.
fn record_questions(alpm: &Alpm, asked: &Rc<RefCell<Vec<String>>>, accepted: &[String]) {
    let asked = asked.clone();
    let accepted = accepted.to_vec();
    alpm.set_question_cb((), move |question, ()| {
        let yes = |text: &String| crate::helper::accepts(&accepted, text);
        let text = match question.question() {
            Question::InstallIgnorepkg(mut q) => {
                let text = ignored(q.pkg().name());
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

/// Adds each name that is a package of a sync database and not installed; returns the names no database holds.
fn add_requested(
    alpm: &Alpm,
    names: &[String],
    accepted: &[String],
    asked: &RefCell<Vec<String>>,
) -> Result<Vec<String>> {
    let mut not_found = Vec::new();
    for name in names {
        if alpm.localdb().pkg(name.as_str()).is_ok() || alpm.trans_add().iter().any(|p| p.name() == name) {
            continue;
        }
        let mut found = None;
        for db in alpm.syncdbs() {
            if db.usage().context("database usage")?.contains(Usage::INSTALL)
                && let Ok(pkg) = db.pkg(name.as_str())
            {
                found = Some(pkg);
                break;
            }
        }
        let Some(pkg) = found else {
            if !not_found.contains(name) {
                not_found.push(name.clone());
            }
            continue;
        };
        // libalpm asks this only for a dependency; pacman asks it for a named package too.
        if pkg.should_ignore() {
            let question = ignored(pkg.name());
            log::warn!("question: {question}");
            let yes = crate::helper::accepts(accepted, &question);
            asked.borrow_mut().push(question);
            if !yes {
                continue;
            }
        }
        alpm.trans_add_pkg(pkg).map_err(|e| anyhow!("add {name}: {e}"))?;
    }
    Ok(not_found)
}

/// Adds the targets of an interrupted commit (its journal lines), at the version the databases have now. A dependency
/// that is not here yet comes in again with the package that needs it.
fn add_interrupted(alpm: &Alpm, lines: &[String]) -> Result<()> {
    for line in lines {
        let name = line.split_once(' ').map_or(line.as_str(), |(name, _)| name);
        let here = alpm.localdb().pkg(name);
        if here.is_err() && line.ends_with(DEPENDENCY) {
            continue;
        }
        let Some(pkg) = alpm.syncdbs().iter().find_map(|db| db.pkg(name).ok()) else { continue };
        // Never a downgrade.
        if here.is_ok_and(|here| here.version() > pkg.version()) {
            continue;
        }
        alpm.trans_add_pkg(pkg).map_err(|e| anyhow!("add {name}: {e}"))?;
    }
    Ok(())
}

/// Runs `start` (the journal's) at the first event after which the system may be changed: the hooks before the
/// transaction, or its start. The download and the checks (signatures, file conflicts, free space) all come before these.
/// The returned flag is set at the transaction's start, from where on packages change.
fn start_with_commit(alpm: &Alpm, start: impl FnOnce() -> Result<()> + 'static) -> Rc<Cell<bool>> {
    let changing = Rc::new(Cell::new(false));
    alpm.set_event_cb((Some(start), changing.clone()), |event, (start, changing)| {
        if matches!(event.event_type(), EventType::TransactionStart) {
            changing.set(true);
        }
        if matches!(event.event_type(), EventType::HookStart | EventType::TransactionStart)
            && let Some(start) = start.take()
            && let Err(e) = start()
        {
            // libalpm cannot be told to stop here, and without the journal a cut-off commit would not be repaired.
            // Nothing is changed yet; `recover` removes the lock.
            log::error!("the update cannot start: {e:#}");
            std::process::abort();
        }
    });
    changing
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
/// The message start the page shows for a commit that failed part way.
const PARTLY_UPDATED: &str = "some packages may already be updated";

/// `dry_run`: prepares against the databases as they are (no sync: a sync without the upgrade would leave a partial
/// upgrade state) and lists the targets. Otherwise syncs, prepares and commits.
/// libalpm set up as pacman sets it up from pacman.conf.
fn open() -> Result<(pacmanconf::Config, Alpm)> {
    open_at(None)
}

pub fn package_lock() -> Result<Alpm> {
    lock_database(open()?.1)
}

fn lock_database(alpm: Alpm) -> Result<Alpm> {
    alpm.trans_init(TransFlag::NONE).context("start transaction")?;
    Ok(alpm)
}

/// With the databases of the folder `db` instead of the system's.
fn open_at(db: Option<&Path>) -> Result<(pacmanconf::Config, Alpm)> {
    let mut conf = pacmanconf::Config::new().context("pacman-conf")?;
    if let Some(db) = db {
        db.to_str().context("DBPath")?.clone_into(&mut conf.db_path);
    }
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
/// filled. An "update-first" error: only a full update can finish them. It asks nothing.
pub fn repair(
    targets: &[String],
    journal_time: std::time::SystemTime,
    _accepted: &[String],
    relay: Option<&Relay>,
) -> Result<Vec<String>> {
    let (conf, mut alpm) = open()?;
    let fetch = relay.map(Fetch::new).transpose()?;
    if let Some(fetch) = &fetch {
        fetch.attach(&conf, &mut alpm)?;
    }
    // The commit had started, so the databases it took stay.
    databases::discard(Path::new(alpm.dbpath()))?;
    repair_on(alpm, fetch.as_ref(), targets, journal_time).map(|()| Vec::new())
}

/// Undoes a commit that was cut off before its first change: the system's old databases, no copy and no lock.
pub fn unlock(journal_time: std::time::SystemTime) -> Result<()> {
    unlock_on(&open()?.1, journal_time)
}

fn unlock_on(alpm: &Alpm, since: std::time::SystemTime) -> Result<()> {
    let dbpath = Path::new(alpm.dbpath());
    databases::put_back(dbpath)?;
    remove_stale_lock(alpm, since)?;
    databases::discard(dbpath)
}

/// Removes the lock and the databases of an update that was cut off while it synced or asked, before it had a journal.
pub fn clear_cut_off() -> Result<()> {
    clear(&open()?.1)
}

fn clear(alpm: &Alpm) -> Result<()> {
    let Some(since) = databases::since(Path::new(alpm.dbpath())) else { return Ok(()) };
    unlock_on(alpm, since)
}

/// A lock older than the journal is the cut-off commit's own; a newer one belongs to a live pacman run.
fn remove_stale_lock(alpm: &Alpm, journal_time: std::time::SystemTime) -> Result<()> {
    let lock = Path::new(alpm.lockfile());
    if std::fs::metadata(lock).and_then(|m| m.modified()).is_ok_and(|t| t <= journal_time) {
        std::fs::remove_file(lock).context("stale database lock")?;
    }
    Ok(())
}

fn repair_on(
    mut alpm: Alpm,
    fetch: Option<&Fetch>,
    targets: &[String],
    journal_time: std::time::SystemTime,
) -> Result<()> {
    remove_stale_lock(&alpm, journal_time)?;
    alpm.trans_init(TransFlag::NONE).context("start transaction")?;
    let result = (|| -> Result<()> {
        for line in targets.iter().filter(|t| !t.starts_with('-')) {
            let mut words = line.split(' ');
            let (name, version) = (words.next().unwrap_or_default(), words.next());
            if let Some(pkg) = alpm.syncdbs().find_satisfier(name) {
                // Databases synced since then: newer versions of these packages alone would be a partial upgrade.
                let planned = version == Some(pkg.version().as_str());
                let here = alpm.localdb().pkg(pkg.name()).is_ok_and(|p| p.version() == pkg.version());
                if !planned && !here {
                    bail!("{name} {} is newer than the interrupted update", pkg.version());
                }
                alpm.trans_add_pkg(pkg).map_err(|e| anyhow!("{name}: {e}"))?;
            }
        }
        alpm.trans_prepare().map_err(|e| anyhow!("prepare: {e}"))?;
        if let Some(fetch) = fetch {
            fetch.expect(&alpm);
        }
        let done = alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"));
        done.map_err(|e| because(fetch, e, alpm.last_error()))?;
        // A package the cut-off commit never reached is installed as explicit by the add above.
        for line in targets.iter().filter_map(|t| t.strip_suffix(DEPENDENCY)) {
            let name = line.split_once(' ').map_or(line, |(name, _)| name);
            if let Ok(pkg) = alpm.localdb().pkg(name) {
                pkg.set_reason(PackageReason::Depend).map_err(|e| anyhow!("{name}: {e}"))?;
            }
        }
        Ok(())
    })();
    let _ = alpm.trans_release();
    result.map_err(|e| Stop::error("update-first", format!("{e:#}")))
}

/// Installs one package with what it needs, from the databases as they are: a sync without an upgrade would leave a
/// partial upgrade, and so would a new package that brings newer ones for what is here.
pub fn install(
    package: &str,
    relay: Option<&Relay>,
    report: &Report,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<()> {
    let (conf, mut alpm) = open()?;
    let fetch = relay.map(Fetch::new).transpose()?;
    if let Some(fetch) = &fetch {
        fetch.attach(&conf, &mut alpm)?;
    }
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
        let journal = before_commit(&targets)?;
        start_with_commit(&alpm, move || journal.start());
        report(0, total);
        let report = report.clone();
        let done = RefCell::new(std::collections::HashMap::<String, u64>::new());
        let count: Listener = Rc::new(move |file: &str, bytes| {
            // A signature counts for nothing in the size of a package.
            if Path::new(file).extension().is_none_or(|end| end != "sig") {
                let mut done = done.borrow_mut();
                done.insert(file.to_owned(), bytes);
                report(done.values().sum::<u64>().min(total), total);
            }
        });
        if let Some(fetch) = &fetch {
            fetch.expect(&alpm);
            fetch.watch(count.clone());
        }
        alpm.set_dl_cb((), move |file, event, ()| {
            let bytes = match event.event() {
                alpm::DownloadEvent::Progress(p) => p.downloaded,
                alpm::DownloadEvent::Completed(c) => c.total,
                _ => return,
            };
            count(file, u64::try_from(bytes).unwrap_or(0));
        });
        let answer = alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"));
        refuse_questions(&asked)?;
        answer.map_err(|e| why_not(&because(fetch.as_ref(), e, alpm.last_error()), &alpm))
    })();
    let _ = alpm.trans_release();
    drop(conf);
    result
}

/// Removes one package and what only it needed (`pacman -Rs`).
pub fn remove(package: &str, before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>) -> Result<()> {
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
        let journal = before_commit(&targets)?;
        start_with_commit(&alpm, move || journal.start());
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
            let written = std::fs::metadata(Path::new(alpm.dbpath()).join("sync")).and_then(|m| m.modified());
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
/// `add`: packages installed by the same transaction, for `Scope::All` only; the journal lines ("name version") among
/// them are the targets of an interrupted commit. `before_commit` gets the journal lines of this one.
/// With a `relay` every download goes through it, else libalpm downloads by itself.
pub fn upgrade(
    scope: Scope,
    add: &[String],
    dry_run: bool,
    accepted: &[String],
    relay: Option<&Relay>,
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<Outcome> {
    let fetch = relay.map(Fetch::new).transpose()?;
    let libalpm = Libalpm { open_at: &open_at, fetch: fetch.as_ref() };
    upgrade_on(&libalpm, scope, add, dry_run, accepted, events, before_commit)
}

/// Opens libalpm on the system's databases (`None`) or on those of a folder.
type Open<'a> = &'a dyn Fn(Option<&Path>) -> Result<(pacmanconf::Config, Alpm)>;

/// Pacman's lock, held from before the sync, and the update's copy of the databases. The copy is dropped first.
fn own_databases(open_at: Open) -> Result<(Alpm, Databases)> {
    let system = lock_database(open_at(None)?.1)?;
    let copy = Databases::copy_of(Path::new(system.dbpath()))?;
    Ok((system, copy))
}

/// libalpm as the system or a test sets it up, and the downloads through a proxy relay when there is one.
struct Libalpm<'a> {
    open_at: Open<'a>,
    fetch: Option<&'a Fetch>,
}

impl Libalpm<'_> {
    fn open(&self, db: Option<&Path>) -> Result<(pacmanconf::Config, Alpm)> {
        let (conf, mut alpm) = (self.open_at)(db)?;
        self.attach(&conf, &mut alpm)?;
        Ok((conf, alpm))
    }

    fn attach(&self, conf: &pacmanconf::Config, alpm: &mut Alpm) -> Result<()> {
        self.fetch.map_or(Ok(()), |fetch| fetch.attach(conf, alpm))
    }

    fn expect(&self, alpm: &Alpm) {
        if let Some(fetch) = self.fetch {
            fetch.expect(alpm);
        }
    }

    fn refresh(&self, alpm: &mut Alpm) -> Result<()> {
        let answer = alpm.syncdbs_mut().update(false).map(drop);
        answer.map_err(|e| because(self.fetch, anyhow::Error::new(e).context("sync databases"), e))
    }
}

/// `error` with why the relay's download failed, when it did.
fn because(fetch: Option<&Fetch>, error: anyhow::Error, last: alpm::Error) -> anyhow::Error {
    match fetch {
        Some(fetch) => fetch.because(error, last),
        None => error,
    }
}

fn sync(libalpm: &Libalpm, conf: &pacmanconf::Config, alpm: &mut Alpm, scope: Scope) -> Result<()> {
    match scope {
        Scope::All => libalpm.refresh(alpm)?,
        // Only our database: the others stay at the state the installed system came from, so dependencies
        // resolve against it, never against newer Arch packages.
        Scope::Andromeda => {
            let mut only = conf.clone();
            only.repos.retain(|r| r.name == andromeda_update::repo::PACMAN_REPO);
            if only.repos.is_empty() {
                bail!("no [andromeda] repository in pacman.conf");
            }
            let mut ours = alpm_utils::alpm_with_conf(&only).context("libalpm")?;
            libalpm.attach(&only, &mut ours)?;
            libalpm.refresh(&mut ours)?;
        }
    }
    Ok(())
}

fn upgrade_on(
    libalpm: &Libalpm,
    scope: Scope,
    add: &[String],
    dry_run: bool,
    accepted: &[String],
    events: &tokio::sync::mpsc::UnboundedSender<Event>,
    before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
) -> Result<Outcome> {
    let run = Run { libalpm, scope, add, accepted, events, asked: Rc::default() };
    let result = if dry_run { run.preview() } else { run.update(before_commit) };
    // A safe answer often makes libalpm fail (a conflict not removed, a key not imported): the question is the cause.
    let questions = run.asked.borrow().clone();
    // libalpm asks to drop a package whose dependencies the installed system's databases cannot meet.
    if scope == Scope::Andromeda && questions.iter().any(|q| q.ends_with(UNMET)) {
        return Err(anyhow!("{NEEDS_SYSTEM}: {}", questions.join("; ")));
    }
    match result {
        Err(_) if !crate::helper::consented(&questions, accepted) => {
            Ok(Outcome { targets: Vec::new(), questions, committed: false })
        }
        other => other,
    }
}

/// One run of `upgrade_on`.
struct Run<'a> {
    libalpm: &'a Libalpm<'a>,
    scope: Scope,
    add: &'a [String],
    accepted: &'a [String],
    events: &'a tokio::sync::mpsc::UnboundedSender<Event>,
    asked: Rc<RefCell<Vec<String>>>,
}

impl Run<'_> {
    /// libalpm on the databases of `db`, or on the system's; its questions and its progress come here.
    fn open(&self, db: Option<&Path>) -> Result<(pacmanconf::Config, Alpm)> {
        let (conf, alpm) = self.libalpm.open(db)?;
        self.asked.borrow_mut().clear();
        record_questions(&alpm, &self.asked, self.accepted);
        alpm.set_progress_cb(self.events.clone(), |p: Progress, pkg: &str, percent: i32, _: usize, _: usize, tx| {
            let _ = tx.send(Event::Progress(stage(p).to_owned(), percent, pkg.to_owned()));
        });
        Ok((conf, alpm))
    }

    /// Reads the system's databases and takes no lock, so it never blocks a pacman run.
    fn preview(&self) -> Result<Outcome> {
        let (_, mut alpm) = self.open(None)?;
        alpm.trans_init(TransFlag::NO_LOCK).context("start transaction")?;
        let plan = self.plan(&mut alpm);
        let _ = alpm.trans_release();
        Ok(self.outcome(self.told(plan?), false))
    }

    /// Plans and downloads with a copy of the databases. Then the system takes them over, and the same plan commits.
    fn update(&self, before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>) -> Result<Outcome> {
        let (mut system, copy) = own_databases(self.libalpm.open_at)?;
        let (targets, journal) = self.download(&copy, before_commit)?;
        let Some(journal) = journal else { return Ok(self.outcome(targets, false)) };
        copy.take()?;
        let (_, mut alpm) = self.open(None)?;
        // libalpm commits only with a lock that it took for this transaction.
        system.trans_release().context("the package databases")?;
        alpm.trans_init(TransFlag::NONE).context("start transaction")?;
        let done = (|| -> Result<()> {
            journal.locked()?;
            if self.plan(&mut alpm)?.0 != targets {
                bail!("the plan changed while the packages were downloaded");
            }
            let dbpath = Path::new(alpm.dbpath()).to_owned();
            let changing = start_with_commit(&alpm, move || {
                journal.start()?;
                databases::started(&dbpath)
            });
            alpm.trans_commit().map_err(|e| {
                let e = anyhow!("commit: {e}");
                if changing.get() { e.context(PARTLY_UPDATED) } else { e }
            })
        })();
        // Still under the lock: an update that did not start gives the old databases back.
        drop(copy);
        let _ = alpm.trans_release();
        done.map(|()| self.outcome(targets, true))
    }

    /// The targets, and the journal once their files are here with good signatures. Without a journal the run ends: it
    /// asks something, or there is nothing to do.
    fn download(
        &self,
        copy: &Databases,
        before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
    ) -> Result<(Vec<String>, Option<Journal>)> {
        let (conf, mut alpm) = self.open(Some(&copy.path()))?;
        sync(self.libalpm, &conf, &mut alpm, self.scope)?;
        // The lock it takes is the copy's own.
        alpm.trans_init(TransFlag::DOWNLOAD_ONLY).context("start transaction")?;
        let result = (|| {
            let targets = self.told(self.plan(&mut alpm)?);
            if !crate::helper::consented(&self.asked.borrow(), self.accepted) {
                return Ok((targets, None));
            }
            if targets.is_empty() {
                // The installed packages are what these databases have, so an install may use them.
                copy.take()?;
                copy.keep()?;
                return Ok((targets, None));
            }
            let mut lines = targets.clone();
            for (line, pkg) in lines.iter_mut().zip(alpm.trans_add().iter()) {
                if pkg.reason() == PackageReason::Depend && alpm.localdb().pkg(pkg.name()).is_err() {
                    line.push_str(DEPENDENCY);
                }
            }
            let journal = before_commit(&lines)?;
            // Without a package to download libalpm would go on to the removals.
            if !alpm.trans_add().is_empty() {
                self.libalpm.expect(&alpm);
                let done = alpm.trans_commit().map_err(|e| anyhow!("commit: {e}"));
                done.map_err(|e| because(self.libalpm.fetch, e, alpm.last_error()))?;
            }
            Ok((targets, Some(journal)))
        })();
        let _ = alpm.trans_release();
        result
    }

    /// Prepares the transaction: the targets ("name version", then "-name" for the removals) and the added names that no
    /// database holds.
    fn plan(&self, alpm: &mut Alpm) -> Result<(Vec<String>, Vec<String>)> {
        let mut not_found = Vec::new();
        match self.scope {
            Scope::All => {
                let (interrupted, add): (Vec<String>, Vec<String>) =
                    self.add.iter().cloned().partition(|line| line.contains(' '));
                add_interrupted(alpm, &interrupted)?;
                // Named packages first, as pacman does: the system upgrade then leaves them alone.
                not_found = add_requested(alpm, &add, self.accepted, &self.asked)?;
                alpm.sync_sysupgrade(false).context("system upgrade")?;
            }
            Scope::Andromeda if !self.add.is_empty() => bail!("packages are only added to a full system upgrade"),
            Scope::Andromeda => add_andromeda(alpm)?,
        }
        alpm.trans_prepare().map_err(|e| match (self.scope, e.data()) {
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
        if self.scope == Scope::Andromeda {
            refuse_system_upgrades(alpm)?;
        }
        let mut targets: Vec<String> =
            alpm.trans_add().iter().map(|p| format!("{} {}", p.name(), p.version())).collect();
        targets.extend(alpm.trans_remove().iter().map(|p| format!("-{}", p.name())));
        Ok((targets, not_found))
    }

    /// Tells the names that no database holds; the targets are left.
    fn told(&self, (targets, not_found): (Vec<String>, Vec<String>)) -> Vec<String> {
        if !not_found.is_empty() {
            let _ = self.events.send(Event::NotFound(not_found));
        }
        targets
    }

    fn outcome(&self, targets: Vec<String>, committed: bool) -> Outcome {
        Outcome { targets, questions: self.asked.borrow().clone(), committed }
    }
}

/// Debian packages have no place on this system.
pub mod file {
    use std::fs::File;
    use std::path::Path;
    use std::sync::atomic::AtomicBool;

    use andromeda_rt::proxy::Relay;
    use anyhow::Result;

    use crate::apps::{Report, Stop, Wanted};
    use crate::guard::Journal;

    pub fn install(
        _file: File,
        _wanted: &Wanted,
        _state_dir: &Path,
        _stop: &AtomicBool,
        _relay: Option<&Relay>,
        _report: &Report,
        _before_commit: &mut dyn FnMut(&[String]) -> Result<Journal>,
    ) -> Result<()> {
        Err(Stop::error("distribution", "Debian packages are not for this system"))
    }

    pub fn remove(_: &str, _: &Path, _: Option<&Relay>, _: &mut dyn FnMut(&[String]) -> Result<Journal>) -> Result<()> {
        Err(Stop::error("distribution", "Debian packages are not for this system"))
    }
}

#[cfg(test)]
mod tests {
    use std::fmt::Write as _;
    use std::path::PathBuf;
    use std::process::Command;
    use std::time::{Duration, SystemTime};

    use alpm::SigLevel;

    use super::*;
    use crate::fetch::fake::{self, Server};
    use crate::guard;

    /// A private root, database and `file://` repository; nothing outside the temporary folder is used.
    struct Machine {
        dir: tempfile::TempDir,
        published: Vec<String>,
        /// The mirrors of the repository; empty: its folder.
        servers: Vec<String>,
        /// Downloads go through a proxy relay.
        fetch: Option<Fetch>,
        signatures: SigLevel,
    }

    struct Ran {
        outcome: Outcome,
        not_found: Vec<String>,
        journal: Vec<String>,
    }

    impl Machine {
        fn new() -> Self {
            let dir = tempfile::tempdir().unwrap();
            for sub in ["root", "db/local", "cache", "repo", "hooks", "pkg", "sync", "state"] {
                std::fs::create_dir_all(dir.path().join(sub)).unwrap();
            }
            std::fs::write(dir.path().join("db/local/ALPM_DB_VERSION"), "9\n").unwrap();
            Self { dir, published: Vec::new(), servers: Vec::new(), fetch: None, signatures: SigLevel::NONE }
        }

        fn path(&self, sub: &str) -> PathBuf {
            self.dir.path().join(sub)
        }

        fn installed(&self, name: &str, version: &str) {
            let entry = self.path("db/local").join(format!("{name}-{version}"));
            std::fs::create_dir_all(&entry).unwrap();
            let desc = format!("%NAME%\n{name}\n\n%VERSION%\n{version}\n\n%ARCH%\nany\n\n");
            std::fs::write(entry.join("desc"), desc).unwrap();
            std::fs::write(entry.join("files"), "").unwrap();
        }

        /// Puts a package into the repository; `fields` are `(.PKGINFO key, desc section, value)`.
        fn publish(&mut self, name: &str, version: &str, fields: &[(&str, &str, &str)]) {
            let stage = self.path("pkg").join(format!("{name}-{version}"));
            std::fs::create_dir_all(stage.join("usr/share")).unwrap();
            std::fs::write(stage.join("usr/share").join(name), version).unwrap();
            let mut info = format!("pkgname = {name}\npkgver = {version}\narch = any\nsize = 1\n");
            for (key, _, value) in fields {
                writeln!(info, "{key} = {value}").unwrap();
            }
            std::fs::write(stage.join(".PKGINFO"), info).unwrap();
            // Every real package has one: libalpm reads the file list from it and unpacks it into the database folder.
            let mtree = format!("#mtree\n./usr type=dir\n./usr/share type=dir\n./usr/share/{name} type=file\n");
            std::fs::write(stage.join(".MTREE"), mtree).unwrap();
            let file = format!("{name}-{version}-any.pkg.tar");
            let package = self.path("repo").join(&file);
            tar(&package, &stage, &[".PKGINFO", ".MTREE", "usr"]);

            let entry = format!("{name}-{version}");
            let size = std::fs::metadata(&package).unwrap().len();
            let mut desc = format!(
                "%FILENAME%\n{file}\n\n%NAME%\n{name}\n\n%VERSION%\n{version}\n\n%CSIZE%\n{size}\n\n\
                 %ISIZE%\n1\n\n%ARCH%\nany\n\n"
            );
            for (_, section, value) in fields {
                write!(desc, "%{section}%\n{value}\n\n").unwrap();
            }
            std::fs::create_dir_all(self.path("sync").join(&entry)).unwrap();
            std::fs::write(self.path("sync").join(&entry).join("desc"), desc).unwrap();
            self.published.retain(|e| e.rsplitn(3, '-').nth(2) != Some(name));
            self.published.push(entry);
            let entries: Vec<&str> = self.published.iter().map(String::as_str).collect();
            let db = self.path("repo/test.db");
            // A sync skips a database that is not newer than its copy, by whole seconds.
            let time = std::fs::metadata(&db)
                .and_then(|m| m.modified())
                .map_or_else(|_| SystemTime::now(), |last| last + Duration::from_secs(60));
            tar(&db, &self.path("sync"), &entries);
            std::fs::File::options().write(true).open(&db).unwrap().set_modified(time).unwrap();
        }

        /// The mirror and the cache no longer have the file of this version.
        fn drop_file(&self, name: &str, version: &str) {
            for dir in ["repo", "cache"] {
                let _ = std::fs::remove_file(self.path(dir).join(format!("{name}-{version}-any.pkg.tar")));
            }
        }

        /// A full update as the helper runs it, with its journal.
        fn update(&self, add: &[String]) -> Result<Outcome> {
            let (events, _received) = tokio::sync::mpsc::unbounded_channel();
            let state = self.path("state");
            let open_at = |db: Option<&Path>| Ok((pacmanconf::Config::default(), self.alpm_at(db, &[])));
            let outcome = upgrade_on(
                &Libalpm { open_at: &open_at, fetch: self.fetch.as_ref() },
                Scope::All,
                add,
                false,
                &[],
                &events,
                &mut |lines| guard::begin(&state, lines),
            );
            guard::settle(&state, outcome.as_ref().is_ok_and(|o| o.committed));
            outcome
        }

        /// Files in the journal's folder.
        fn journals(&self) -> usize {
            std::fs::read_dir(self.path("state")).unwrap().count()
        }

        fn version(&self, name: &str) -> Option<String> {
            self.local(name).map(|(version, _)| version)
        }

        /// The version the system's databases have, which an app install would take.
        fn offered(&self, name: &str) -> Option<String> {
            let alpm = self.alpm(&[]);
            alpm.syncdbs().iter().find_map(|db| db.pkg(name).ok()).map(|p| p.version().to_string())
        }

        /// What is in the database folder.
        fn in_db(&self) -> Vec<String> {
            let entries = std::fs::read_dir(self.path("db")).unwrap();
            sorted(entries.map(|e| e.unwrap().file_name().into_string().unwrap()).collect())
        }

        /// An install of `app` that stops after its dependency `lib` went in: libalpm cannot make the database entry of
        /// `app` where a file has its name.
        fn cut_off(&mut self) -> Vec<String> {
            self.publish("app", "1-1", &[("depend", "DEPENDS", "lib")]);
            self.publish("lib", "1-1", &[]);
            let blocker = self.path("db/local/app-1-1");
            std::fs::write(&blocker, "").unwrap();
            let error = self.update(&["app".to_owned()]).err().unwrap();
            assert!(format!("{error:#}").starts_with(PARTLY_UPDATED), "{error:#}");
            std::fs::remove_file(&blocker).unwrap();
            assert_eq!(self.version("lib").as_deref(), Some("1-1"));
            assert_eq!(self.version("app"), None);
            guard::targets(&self.path("state")).unwrap()
        }

        fn alpm(&self, ignored: &[&str]) -> Alpm {
            self.alpm_at(None, ignored)
        }

        fn alpm_at(&self, db: Option<&Path>, ignored: &[&str]) -> Alpm {
            let text = |sub: &str| self.path(sub).to_str().unwrap().to_owned();
            let db = db.map_or_else(|| text("db"), |db| db.to_str().unwrap().to_owned());
            let mut alpm = Alpm::new(text("root"), db).unwrap();
            alpm.set_hookdirs([text("hooks")].iter()).unwrap();
            alpm.add_cachedir(text("cache")).unwrap();
            alpm.set_ignorepkgs(ignored.iter()).unwrap();
            alpm.set_gpgdir(text("gnupg")).unwrap();
            let db = alpm.register_syncdb_mut("test", self.signatures).unwrap();
            if self.servers.is_empty() {
                db.add_server(format!("file://{}", text("repo"))).unwrap();
            }
            for server in &self.servers {
                db.add_server(server.clone()).unwrap();
            }
            db.set_usage(Usage::ALL).unwrap();
            alpm
        }

        /// `commit` false stops the run where the snapshot would be taken.
        fn install(&self, add: &[&str], dry_run: bool, accepted: &[&str], ignored: &[&str], commit: bool) -> Ran {
            let add: Vec<String> = add.iter().map(|s| (*s).to_owned()).collect();
            let accepted: Vec<String> = accepted.iter().map(|s| (*s).to_owned()).collect();
            let (events, mut received) = tokio::sync::mpsc::unbounded_channel();
            let mut journal = Vec::new();
            let open_at = |db: Option<&Path>| Ok((pacmanconf::Config::default(), self.alpm_at(db, ignored)));
            let result = upgrade_on(
                &Libalpm { open_at: &open_at, fetch: self.fetch.as_ref() },
                Scope::All,
                &add,
                dry_run,
                &accepted,
                &events,
                &mut |lines| {
                    journal = lines.to_vec();
                    if commit { guard::begin(&self.path("state"), lines) } else { Err(anyhow!("cut off")) }
                },
            );
            let outcome = match result {
                Ok(outcome) => outcome,
                Err(_) if !commit => Outcome { targets: Vec::new(), questions: Vec::new(), committed: false },
                Err(e) => panic!("{e:#}"),
            };
            let mut not_found = Vec::new();
            while let Ok(event) = received.try_recv() {
                if let Event::NotFound(names) = event {
                    not_found.extend(names);
                }
            }
            Ran { outcome, not_found, journal }
        }

        /// Version and reason of an installed package.
        fn local(&self, name: &str) -> Option<(String, PackageReason)> {
            let alpm = self.alpm(&[]);
            alpm.localdb().pkg(name).ok().map(|p| (p.version().to_string(), p.reason()))
        }
    }

    fn tar(target: &Path, from: &Path, entries: &[&str]) {
        let uid = rustix::process::getuid().as_raw().to_string();
        let gid = rustix::process::getgid().as_raw().to_string();
        let status = Command::new("bsdtar")
            .args(["--uid", &uid, "--gid", &gid, "-cf"])
            .arg(target)
            .arg("-C")
            .arg(from)
            .args(entries)
            .status()
            .unwrap();
        assert!(status.success(), "bsdtar {}", target.display());
    }

    fn sorted(mut items: Vec<String>) -> Vec<String> {
        items.sort();
        items
    }

    #[test]
    fn named_packages_are_installed_with_the_upgrade() {
        let mut machine = Machine::new();
        machine.installed("old", "1-1");
        machine.installed("have", "1-1");
        machine.publish("old", "2-1", &[]);
        machine.publish("have", "1-1", &[]);
        machine.publish("app", "1-1", &[("depend", "DEPENDS", "lib")]);
        machine.publish("lib", "1-1", &[]);
        machine.publish("prov", "1-1", &[("provides", "PROVIDES", "virt"), ("group", "GROUPS", "grp")]);
        let run = machine.install(&["app", "have", "virt", "grp", "nosuch", "app", "nosuch"], false, &[], &[], true);
        assert!(run.outcome.committed);
        assert_eq!(sorted(run.outcome.targets), ["app 1-1", "lib 1-1", "old 2-1"]);
        assert_eq!(run.not_found, ["virt", "grp", "nosuch"]);
        assert_eq!(sorted(run.journal), ["app 1-1", "lib 1-1 dependency", "old 2-1"]);
        assert_eq!(machine.local("app"), Some(("1-1".to_owned(), PackageReason::Explicit)));
        assert_eq!(machine.local("lib"), Some(("1-1".to_owned(), PackageReason::Depend)));
        assert_eq!(machine.local("old").map(|p| p.0), Some("2-1".to_owned()));
        assert_eq!(machine.local("prov"), None);
        assert!(machine.path("root/usr/share/app").exists());
    }

    #[test]
    fn a_preview_takes_no_lock_and_syncs_and_installs_nothing() {
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[]);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        machine.publish("later", "1-1", &[]);
        std::fs::write(machine.path("db/db.lck"), "").unwrap();
        let run = machine.install(&["app", "later"], true, &[], &[], true);
        assert!(!run.outcome.committed);
        assert_eq!(run.outcome.targets, ["app 1-1"]);
        assert_eq!(run.not_found, ["later"]);
        assert!(run.journal.is_empty());
        assert_eq!(machine.local("app"), None);
        assert!(machine.path("db/db.lck").exists());
    }

    #[test]
    fn an_ignored_package_is_installed_only_after_a_yes() {
        let question = "install app although IgnorePkg lists it";
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[]);
        let first = machine.install(&["app"], false, &[], &["app"], true);
        assert!(!first.outcome.committed);
        assert_eq!(first.outcome.questions, [question]);
        assert_eq!(machine.local("app"), None);
        let second = machine.install(&["app"], false, &[question], &["app"], true);
        assert!(second.outcome.committed);
        assert_eq!(machine.local("app").map(|p| p.1), Some(PackageReason::Explicit));
    }

    #[test]
    fn the_repair_of_a_cut_off_install_keeps_dependencies_as_dependencies() {
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[("depend", "DEPENDS", "lib")]);
        machine.publish("lib", "1-1", &[]);
        let run = machine.install(&["app"], false, &[], &[], false);
        assert_eq!(machine.local("app"), None);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        repair_on(machine.alpm(&[]), None, &run.journal, std::time::SystemTime::now()).unwrap();
        assert_eq!(machine.local("app").map(|p| p.1), Some(PackageReason::Explicit));
        assert_eq!(machine.local("lib").map(|p| p.1), Some(PackageReason::Depend));
    }

    #[test]
    fn a_failed_download_does_not_stop_the_next_update() {
        let mut machine = Machine::new();
        machine.installed("old", "1-1");
        machine.publish("old", "2-1", &[]);
        machine.drop_file("old", "2-1");
        assert!(machine.update(&[]).is_err());
        assert_eq!(machine.journals(), 0);
        assert_eq!(machine.version("old").as_deref(), Some("1-1"));
        machine.publish("old", "3-1", &[]);
        assert!(machine.update(&[]).unwrap().committed);
        assert_eq!(machine.journals(), 0);
        assert_eq!(machine.version("old").as_deref(), Some("3-1"));
    }

    #[test]
    fn an_update_that_changes_nothing_leaves_the_databases() {
        let question = "install app although IgnorePkg lists it";
        let mut machine = Machine::new();
        machine.installed("old", "1-1");
        machine.publish("old", "1-1", &[]);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        machine.publish("old", "2-1", &[]);
        machine.publish("app", "1-1", &[]);

        let asked = machine.install(&["app"], false, &[], &["app"], true);
        assert_eq!(asked.outcome.questions, [question]);
        assert_eq!(machine.offered("old").as_deref(), Some("1-1"), "a question");
        let _ = machine.install(&[], false, &[], &[], false);
        assert_eq!(machine.offered("old").as_deref(), Some("1-1"), "no snapshot");
        machine.drop_file("old", "2-1");
        assert!(machine.update(&[]).is_err());
        assert_eq!(machine.offered("old").as_deref(), Some("1-1"), "no download");
        assert_eq!(machine.offered("app"), None);
        assert_eq!(machine.in_db(), ["local", "sync"], "no lock and no copy stay");
        assert_eq!(machine.version("old").as_deref(), Some("1-1"));

        machine.publish("old", "2-1", &[]);
        assert!(machine.install(&["app"], false, &[question], &["app"], true).outcome.committed);
        assert_eq!(machine.offered("old").as_deref(), Some("2-1"));
        assert_eq!(machine.version("old").as_deref(), Some("2-1"));
        assert_eq!(machine.in_db(), ["local", "sync"]);
    }

    #[test]
    fn an_andromeda_update_refreshes_only_its_own_database() {
        let (mut arch, mut ours) = (Machine::new(), Machine::new());
        arch.installed("lib", "1-1");
        arch.installed("shell", "1-1");
        std::os::unix::fs::symlink("test.db", ours.path("repo/andromeda.db")).unwrap();
        arch.publish("lib", "1-1", &[]);
        ours.publish("shell", "1-1", &[]);
        let text = |sub: &str| arch.path(sub).to_str().unwrap().to_owned();
        let repo = |name: &str, from: &Machine| {
            let mut repo = pacmanconf::Repository::default();
            repo.name = name.into();
            repo.servers = vec![format!("file://{}", from.path("repo").display())];
            repo.sig_level = vec!["PackageNever".into(), "DatabaseNever".into()];
            repo.usage = vec!["All".into()];
            repo
        };
        let mut conf = pacmanconf::Config::default();
        conf.root_dir = text("root");
        conf.db_path = text("db");
        conf.cache_dir = vec![text("cache")];
        conf.hook_dir = vec![text("hooks")];
        conf.gpg_dir = text("gnupg");
        conf.log_file = text("log");
        conf.disable_sandbox = true;
        conf.repos = vec![repo("andromeda", &ours), repo("test", &arch)];
        alpm_utils::alpm_with_conf(&conf).unwrap().syncdbs_mut().update(false).unwrap();
        arch.publish("lib", "2-1", &[]);
        ours.publish("shell", "2-1", &[]);
        let (events, _received) = tokio::sync::mpsc::unbounded_channel();
        let open_at = |db: Option<&Path>| {
            let mut conf = conf.clone();
            if let Some(db) = db {
                conf.db_path = db.to_str().unwrap().to_owned();
            }
            let alpm = alpm_utils::alpm_with_conf(&conf)?;
            Ok((conf, alpm))
        };
        let outcome = upgrade_on(
            &Libalpm { open_at: &open_at, fetch: None },
            Scope::Andromeda,
            &[],
            false,
            &[],
            &events,
            &mut |lines| guard::begin(&arch.path("state"), lines),
        )
        .unwrap();
        assert!(outcome.committed);
        assert_eq!(arch.version("shell").as_deref(), Some("2-1"));
        assert_eq!(arch.version("lib").as_deref(), Some("1-1"));
        assert_eq!(arch.offered("lib").as_deref(), Some("1-1"));
        let alpm = alpm_utils::alpm_with_conf(&conf).unwrap();
        assert_eq!(alpm.syncdbs().first().unwrap().pkg("shell").unwrap().version().as_str(), "2-1");
    }

    #[test]
    fn an_update_with_nothing_to_do_refreshes_the_databases() {
        let mut machine = Machine::new();
        machine.installed("old", "1-1");
        machine.publish("old", "1-1", &[]);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        machine.publish("app", "2-1", &[]);
        assert!(machine.update(&[]).unwrap().targets.is_empty());
        assert_eq!(machine.offered("app").as_deref(), Some("2-1"));
    }

    /// The power goes in an update from `app` 1-1 to 2-1, with the new databases in the system's folder.
    fn cut_off_with_new_databases() -> Machine {
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[]);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        machine.publish("app", "2-1", &[]);
        machine.publish("later", "1-1", &[]);
        let db = machine.path("db");
        let copy = Databases::copy_of(&db).unwrap();
        machine.alpm_at(Some(&copy.path()), &[]).syncdbs_mut().update(false).unwrap();
        assert_eq!(machine.offered("app").as_deref(), Some("1-1"));
        copy.take().unwrap();
        // Nothing cleans up.
        std::mem::forget(copy);
        std::fs::write(db.join("db.lck"), "").unwrap();
        assert_eq!(machine.offered("app").as_deref(), Some("2-1"));
        machine
    }

    #[test]
    fn an_update_that_was_cut_off_before_its_first_change_gives_the_databases_back() {
        let machine = cut_off_with_new_databases();
        unlock_on(&machine.alpm(&[]), SystemTime::now()).unwrap();
        assert_eq!(machine.offered("app").as_deref(), Some("1-1"));
        assert_eq!(machine.offered("later"), None);
        assert_eq!(machine.in_db(), ["local", "sync"]);
        // Once it has started the new ones stay.
        let machine = cut_off_with_new_databases();
        databases::started(&machine.path("db")).unwrap();
        unlock_on(&machine.alpm(&[]), SystemTime::now()).unwrap();
        assert_eq!(machine.offered("app").as_deref(), Some("2-1"));
        assert_eq!(machine.in_db(), ["local", "sync"]);
    }

    #[test]
    fn a_later_sync_of_somebody_else_stays() {
        let mut machine = cut_off_with_new_databases();
        machine.publish("app", "3-1", &[]);
        std::fs::remove_file(machine.path("db/db.lck")).unwrap();
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        unlock_on(&machine.alpm(&[]), SystemTime::now()).unwrap();
        assert_eq!(machine.offered("app").as_deref(), Some("3-1"));
    }

    #[test]
    fn the_records_of_every_package_are_in_the_system() {
        let mut machine = Machine::new();
        for name in ["a", "b", "c"] {
            machine.installed(name, "1-1");
            machine.publish(name, "2-1", &[]);
        }
        assert!(machine.update(&[]).unwrap().committed);
        let entries = std::fs::read_dir(machine.path("db/local")).unwrap();
        let entries = sorted(entries.map(|e| e.unwrap().file_name().into_string().unwrap()).collect());
        assert_eq!(entries, ["ALPM_DB_VERSION", "a-2-1", "b-2-1", "c-2-1"]);
        for name in ["a", "b", "c"] {
            for file in ["desc", "files", "mtree"] {
                assert!(machine.path("db/local").join(format!("{name}-2-1")).join(file).exists(), "{name} {file}");
            }
        }
    }

    #[test]
    fn an_update_that_was_cut_off_before_its_journal_leaves_no_lock() {
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[]);
        machine.installed("old", "1-1");
        let lock = machine.path("db/db.lck");
        // The power goes during the sync.
        std::fs::write(&lock, "").unwrap();
        std::mem::forget(Databases::copy_of(&machine.path("db")).unwrap());
        assert!(machine.update(&["app".to_owned()]).is_err());
        clear(&machine.alpm(&[])).unwrap();
        assert_eq!(machine.in_db(), ["local"]);
        assert_eq!(machine.version("old").as_deref(), Some("1-1"));
        assert!(machine.update(&["app".to_owned()]).unwrap().committed);

        // A pacman that runs now took its lock later.
        std::mem::forget(Databases::copy_of(&machine.path("db")).unwrap());
        std::fs::write(&lock, "").unwrap();
        std::fs::File::options()
            .write(true)
            .open(&lock)
            .unwrap()
            .set_modified(SystemTime::now() + Duration::from_secs(1))
            .unwrap();
        clear(&machine.alpm(&[])).unwrap();
        assert!(lock.exists());
        // Without a copy the lock is somebody else's, whatever its age.
        clear(&machine.alpm(&[])).unwrap();
        assert!(lock.exists());
    }

    #[test]
    fn a_file_conflict_does_not_stop_the_next_update() {
        let mut machine = Machine::new();
        machine.publish("app", "1-1", &[]);
        let file = machine.path("root/usr/share/app");
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(&file, "mine").unwrap();
        let error = machine.update(&["app".to_owned()]).err().unwrap();
        assert!(!format!("{error:#}").starts_with(PARTLY_UPDATED), "{error:#}");
        assert_eq!(machine.journals(), 0);
        assert_eq!(machine.offered("app"), None);
        assert_eq!(machine.in_db(), ["local", "sync"]);
        assert_eq!(std::fs::read_to_string(&file).unwrap(), "mine");
        std::fs::remove_file(&file).unwrap();
        assert!(machine.update(&["app".to_owned()]).unwrap().committed);
    }

    #[test]
    fn an_install_that_was_cut_off_is_repaired() {
        let mut machine = Machine::new();
        let journal = machine.cut_off();
        assert_eq!(sorted(journal.clone()), ["app 1-1", "lib 1-1 dependency"]);
        // The packages are in the cache: no network at boot.
        std::fs::remove_dir_all(machine.path("repo")).unwrap();
        repair_on(machine.alpm(&[]), None, &journal, SystemTime::now()).unwrap();
        assert_eq!(machine.local("app"), Some(("1-1".to_owned(), PackageReason::Explicit)));
        assert_eq!(machine.local("lib"), Some(("1-1".to_owned(), PackageReason::Depend)));
    }

    #[test]
    fn a_full_update_finishes_what_cannot_be_repaired() {
        let mut machine = Machine::new();
        let journal = machine.cut_off();
        machine.drop_file("app", "1-1");
        let gone = repair_on(machine.alpm(&[]), None, &journal, SystemTime::now()).unwrap_err();
        assert_eq!(crate::apps::reason_of(&gone), "update-first");
        // A full update that fails before its first change keeps the journal of the one to repair.
        machine.publish("app", "2-1", &[("depend", "DEPENDS", "lib")]);
        machine.drop_file("app", "2-1");
        assert!(machine.update(&journal).is_err());
        assert_eq!(guard::targets(&machine.path("state")).unwrap(), journal);
        // A later sync does not turn the repair into a partial upgrade.
        machine.publish("app", "2-1", &[("depend", "DEPENDS", "lib")]);
        machine.alpm(&[]).syncdbs_mut().update(false).unwrap();
        let newer = repair_on(machine.alpm(&[]), None, &journal, SystemTime::now()).unwrap_err();
        assert_eq!(crate::apps::reason_of(&newer), "update-first");
        assert_eq!(machine.version("app"), None);
        assert!(machine.update(&journal).unwrap().committed);
        assert_eq!(machine.journals(), 0);
        assert_eq!(machine.local("app"), Some(("2-1".to_owned(), PackageReason::Explicit)));
        assert_eq!(machine.local("lib"), Some(("1-1".to_owned(), PackageReason::Depend)));
    }

    #[test]
    fn only_a_lock_older_than_the_journal_is_removed() {
        let machine = Machine::new();
        let lock = machine.path("db/db.lck");
        std::fs::write(&lock, "").unwrap();
        let written = std::fs::metadata(&lock).unwrap().modified().unwrap();
        remove_stale_lock(&machine.alpm(&[]), written - Duration::from_secs(1)).unwrap();
        assert!(lock.exists());
        remove_stale_lock(&machine.alpm(&[]), written).unwrap();
        assert!(!lock.exists());
    }

    /// The repository behind a proxy relay: nothing can reach its address but through it.
    fn behind_relay(machine: &mut Machine) -> Server {
        let relay = Server::new("127.0.0.1", machine.path("repo"));
        machine.servers = vec![format!("http://{}/repo", fake::HOST)];
        machine.fetch = Some(Fetch::new(&relay.relay()).unwrap());
        relay
    }

    #[test]
    fn an_update_downloads_through_the_relay_and_asks_for_the_database_by_its_time() {
        let mut machine = Machine::new();
        let relay = behind_relay(&mut machine);
        let heard = Rc::new(RefCell::new(Vec::new()));
        let hear = heard.clone();
        let listener = move |file: &str, bytes| hear.borrow_mut().push((file.to_owned(), bytes));
        machine.fetch.as_ref().unwrap().watch(Rc::new(listener));
        machine.installed("old", "1-1");
        machine.publish("old", "2-1", &[]);
        let package = "old-2-1-any.pkg.tar";
        let size = std::fs::metadata(machine.path("repo").join(package)).unwrap().len();
        assert!(machine.update(&[]).unwrap().committed);
        assert_eq!(machine.version("old").as_deref(), Some("2-1"));
        assert!(relay.asked("test.db")[0].starts_with("GET http://repo.invalid/repo/test.db HTTP/1.1\r\n"));
        assert_eq!(relay.asked(package).len(), 1);
        assert_eq!(heard.borrow().last(), Some(&(package.to_owned(), size)));

        relay.forget();
        assert!(machine.update(&[]).unwrap().targets.is_empty());
        assert!(relay.asked("test.db")[0].contains("\nif-modified-since:"));
        assert_eq!(relay.requests().len(), 1);
        machine.publish("old", "3-1", &[]);
        assert!(machine.update(&[]).unwrap().committed);
        assert_eq!(machine.version("old").as_deref(), Some("3-1"));
    }

    #[test]
    fn the_next_mirror_is_asked_through_the_relay() {
        let mut machine = Machine::new();
        let relay = behind_relay(&mut machine);
        machine.servers.insert(0, "http://other.invalid/repo".into());
        machine.publish("app", "1-1", &[]);
        assert!(machine.update(&["app".to_owned()]).unwrap().committed);
        // The database and the package were each asked of the first mirror, then came from the second.
        let requests = relay.requests();
        assert_eq!(requests.iter().filter(|request| request.contains("other.invalid")).count(), 2, "{requests:?}");
        for name in ["test.db", "app-1-1-any.pkg.tar"] {
            assert!(relay.asked(name).last().is_some_and(|asked| asked.contains(fake::HOST)), "{name}");
        }
    }

    #[test]
    fn a_missing_package_or_database_signature_is_as_without_a_relay() {
        let mut machine = Machine::new();
        let relay = behind_relay(&mut machine);
        machine.signatures = SigLevel::DATABASE | SigLevel::DATABASE_OPTIONAL;
        machine.installed("old", "1-1");
        machine.publish("old", "2-1", &[]);
        machine.drop_file("old", "2-1");
        let failed = format!("{:#}", machine.update(&[]).err().unwrap());
        let why = "old-2-1-any.pkg.tar from repo.invalid: the server answered 404";
        assert!(failed.contains(why), "{failed}");
        assert_eq!(relay.asked("test.db.sig").len(), 1);
        assert_eq!(machine.version("old").as_deref(), Some("1-1"));
        assert_eq!(machine.journals(), 0);
        machine.publish("old", "3-1", &[]);
        assert!(machine.update(&[]).unwrap().committed);
    }

    #[test]
    fn a_broken_connection_leaves_a_part_that_the_next_update_resumes() {
        let mut machine = Machine::new();
        let relay = behind_relay(&mut machine);
        machine.installed("old", "1-1");
        machine.publish("old", "2-1", &[]);
        relay.cut(Some("test.db"));
        assert!(machine.update(&[]).is_err());
        assert_eq!(machine.offered("old"), None);

        let package = "old-2-1-any.pkg.tar";
        relay.cut(Some(package));
        assert!(machine.update(&[]).is_err());
        assert_eq!(machine.version("old").as_deref(), Some("1-1"));
        let half = std::fs::metadata(machine.path("repo").join(package)).unwrap().len() / 2;
        let part = machine.path("cache").join(format!("{package}.part"));
        assert_eq!(std::fs::metadata(&part).unwrap().len(), half);
        assert!(!machine.path("cache").join(package).exists());

        relay.cut(None);
        relay.forget();
        assert!(machine.update(&[]).unwrap().committed);
        assert!(relay.asked(package)[0].contains(&format!("\nrange: bytes={half}-")));
        assert_eq!(std::fs::read(machine.path("root/usr/share/old")).unwrap(), b"2-1");
        assert!(!part.exists());
    }

    #[test]
    fn a_part_that_is_longer_than_the_file_starts_over() {
        let mut machine = Machine::new();
        let relay = behind_relay(&mut machine);
        machine.publish("app", "1-1", &[]);
        let package = "app-1-1-any.pkg.tar";
        let size = std::fs::metadata(machine.path("repo").join(package)).unwrap().len();
        let part = machine.path("cache").join(format!("{package}.part"));
        std::fs::write(&part, vec![0; usize::try_from(size).unwrap()]).unwrap();
        assert!(machine.update(&["app".to_owned()]).unwrap().committed);
        assert_eq!(relay.asked(package).len(), 2);
        assert_eq!(std::fs::read(machine.path("root/usr/share/app")).unwrap(), b"1-1");
    }

    #[test]
    fn a_package_larger_than_the_database_says_is_refused() {
        let mut machine = Machine::new();
        let _relay = behind_relay(&mut machine);
        machine.publish("app", "1-1", &[]);
        let package = machine.path("repo/app-1-1-any.pkg.tar");
        let mut content = std::fs::read(&package).unwrap();
        content.push(0);
        std::fs::write(&package, content).unwrap();
        let failed = format!("{:#}", machine.update(&["app".to_owned()]).err().unwrap());
        assert!(failed.contains("larger than expected"), "{failed}");
        assert_eq!(std::fs::read_dir(machine.path("cache")).unwrap().count(), 0);
    }

    #[test]
    fn a_relay_that_does_not_answer_fails_the_update_and_nothing_goes_direct() {
        let mut machine = Machine::new();
        // Loopback too, but not one of the addresses that go direct.
        let origin = Server::new("127.0.0.2", machine.path("repo"));
        machine.servers = vec![format!("http://{}/repo", origin.at)];
        let (_held, relay) = fake::dead();
        machine.fetch = Some(Fetch::new(&relay).unwrap());
        machine.publish("app", "1-1", &[]);
        let failed = format!("{:#}", machine.update(&["app".to_owned()]).err().unwrap());
        assert!(failed.contains("test.db from 127.0.0.2"), "{failed}");
        assert!(origin.requests().is_empty());
        assert_eq!(machine.offered("app"), None);
    }

    #[test]
    fn without_a_relay_libalpm_downloads_by_itself() {
        let mut machine = Machine::new();
        let origin = Server::new("127.0.0.1", machine.path("repo"));
        machine.servers = vec![format!("http://{}/repo", origin.at)];
        machine.publish("app", "1-1", &[]);
        assert!(machine.update(&["app".to_owned()]).unwrap().committed);
        let asked = origin.asked("test.db");
        assert!(asked[0].starts_with("GET /repo/test.db ") && !asked[0].contains("ureq"), "{asked:?}");
    }
}
