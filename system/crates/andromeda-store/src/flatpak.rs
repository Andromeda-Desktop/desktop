//! Flathub through libflatpak: the catalogue file, what an app would get, install and remove. Everything here blocks,
//! so it runs off the runtime thread; each call opens the installation anew, so nothing is shared between threads.

use std::cell::Cell;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use andromeda_rt::proxy;
use anyhow::{Context, Result, bail};
use libflatpak::gio::{self, Cancellable, prelude::*};
use libflatpak::glib::{self, KeyFile, KeyFileFlags};
use libflatpak::prelude::*;
use libflatpak::{
    Installation, Ref, RefKind, Remote, Transaction, TransactionErrorDetails, TransactionOperation,
    TransactionOperationType,
};

use crate::web;

pub const REMOTE: &str = "flathub";
const URL: &str = "https://dl.flathub.org/repo/";
/// Flathub's own set-up file: the address and the key its builds are signed with.
const REPO_FILE: &str = "https://dl.flathub.org/repo/flathub.flatpakrepo";
const MAX_REPO_FILE: u64 = 64 * 1024;
const FETCH_TIMEOUT: Duration = Duration::from_secs(30);
/// How often libflatpak reports progress, in ms.
const PROGRESS_INTERVAL: u32 = 100;

/// Where Flathub is. The tests put a local repository in its place (`ANDROMEDA_STORE_REPO_FILE`).
struct Flathub {
    file: String,
    /// `None` in the tests: a remote under any address then counts as Flathub, also one without a key.
    url: Option<&'static str>,
}

impl Flathub {
    fn new() -> Self {
        match std::env::var("ANDROMEDA_STORE_REPO_FILE") {
            Ok(file) => Self { file, url: None },
            Err(_) => Self { file: REPO_FILE.to_owned(), url: Some(URL) },
        }
    }

    /// A remote named "flathub" can point anywhere. Only the real one, with its signatures checked, is Flathub.
    fn is(&self, remote: &Remote) -> bool {
        let Some(url) = self.url else { return true };
        remote.is_gpg_verify()
            && remote.url().is_some_and(|found| found.trim_end_matches('/') == url.trim_end_matches('/'))
    }

    fn fetch(&self) -> Result<Vec<u8>> {
        let get = proxy::follow(web::agent(FETCH_TIMEOUT, 10).get(&self.file));
        let mut answer = get.and_then(ureq::RequestBuilder::call).with_context(|| self.file.clone())?;
        answer.body_mut().with_config().limit(MAX_REPO_FILE).read_to_vec().with_context(|| self.file.clone())
    }
}

/// Why something failed, as a word a window turns into a sentence.
pub fn reason(error: &anyhow::Error) -> &'static str {
    for cause in error.chain() {
        if let Some(e) = cause.downcast_ref::<Failure>() {
            return e.reason;
        }
        if let Some(e) = cause.downcast_ref::<glib::Error>() {
            return glib_reason(e);
        }
        if cause.downcast_ref::<std::io::Error>().is_some_and(|e| e.kind() == std::io::ErrorKind::StorageFull) {
            return "space";
        }
        if let Some(e) = cause.downcast_ref::<ureq::Error>() {
            return if matches!(e, ureq::Error::Timeout(_)) { "timeout" } else { "network" };
        }
    }
    "other"
}

fn glib_reason(e: &glib::Error) -> &'static str {
    use gio::IOErrorEnum as Io;
    use libflatpak::Error as Flatpak;
    match e.kind::<Flatpak>() {
        Some(Flatpak::OutOfSpace) => return "space",
        Some(Flatpak::Untrusted) => return "signature",
        Some(Flatpak::PermissionDenied | Flatpak::NotAuthorized | Flatpak::AuthenticationFailed) => return "denied",
        Some(Flatpak::RefNotFound | Flatpak::RuntimeNotFound | Flatpak::RemoteNotFound) => return "gone",
        Some(Flatpak::NeedNewFlatpak) => return "old",
        _ => {}
    }
    match e.kind::<Io>() {
        Some(Io::TimedOut) => return "timeout",
        Some(Io::NoSpace) => return "space",
        Some(
            Io::HostNotFound
            | Io::HostUnreachable
            | Io::NetworkUnreachable
            | Io::ConnectionRefused
            | Io::NotConnected
            | Io::BrokenPipe,
        ) => return "network",
        _ => {}
    }
    if e.kind::<gio::ResolverError>().is_some() || e.kind::<gio::TlsError>().is_some() {
        return "network";
    }
    // libostree reports these two as plain failures.
    let text = e.message();
    if text.contains("GPG") || text.contains("signature") {
        "signature"
    } else if ["resolve", "onnect", "While fetching"].iter().any(|word| text.contains(word)) {
        "network"
    } else {
        "other"
    }
}

/// The error of the step that failed: the transaction itself only says that it was aborted.
#[derive(Debug)]
pub struct Failure {
    reason: &'static str,
    message: String,
}

impl std::fmt::Display for Failure {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Failure {}

impl Failure {
    pub fn error(reason: &'static str, message: impl Into<String>) -> anyhow::Error {
        Self { reason, message: message.into() }.into()
    }
}

fn user() -> Result<Installation> {
    Installation::new_user(Cancellable::NONE).context("the user's Flatpak apps")
}

/// The user's own Flathub, set up on first use. It belongs to the user, so installs need no password.
fn user_flathub(installation: &Installation) -> Result<()> {
    let flathub = Flathub::new();
    if let Ok(remote) = installation.remote_by_name(REMOTE, Cancellable::NONE) {
        if !flathub.is(&remote) {
            bail!("the Flatpak source named flathub is not Flathub: {}", remote.url().unwrap_or_default());
        }
        if remote.is_disabled() {
            bail!("Flathub is switched off on this computer");
        }
        match signatures(installation)? {
            Signatures::Checked => {}
            Signatures::Partly => {
                remote.set_gpg_verify(true);
                installation.modify_remote(&remote, Cancellable::NONE).context("check Flathub's signatures")?;
                log::warn!("Flathub's list of apps was not checked for its signature; it is now");
            }
            Signatures::Off => bail!("the signature check for Flathub is switched off on this computer"),
        }
        return Ok(());
    }
    let remote = Remote::from_file(REMOTE, &glib::Bytes::from_owned(flathub.fetch()?)).context("Flathub's file")?;
    // The file brings the key, but only this writes both checks into the configuration: the apps and the list of them.
    remote.set_gpg_verify(true);
    if !flathub.is(&remote) {
        bail!("Flathub's file names another address: {}", remote.url().unwrap_or_default());
    }
    installation.add_remote(&remote, true, Cancellable::NONE).context("add Flathub")?;
    if signatures(installation)? != Signatures::Checked {
        bail!("Flathub was added without its signature check");
    }
    log::info!("added Flathub for this user");
    Ok(())
}

#[derive(Debug, PartialEq, Eq)]
enum Signatures {
    /// Every app and the list of apps.
    Checked,
    /// Not written down for both: ostree then checks the apps and trusts the list.
    Partly,
    Off,
}

/// What the configuration says itself. `Remote::is_gpg_verify` answers with a default when it says nothing.
fn signatures(installation: &Installation) -> Result<Signatures> {
    let config = installation.path().and_then(|p| p.path()).context("the installation has no folder")?;
    let file = KeyFile::new();
    file.load_from_file(config.join("repo/config"), KeyFileFlags::NONE).context("Flatpak's configuration")?;
    Ok(signature_checks(&file))
}

fn signature_checks(config: &KeyFile) -> Signatures {
    let group = format!("remote \"{REMOTE}\"");
    match ["gpg-verify", "gpg-verify-summary"].map(|key| config.boolean(&group, key).ok()) {
        [Some(true), Some(true)] => Signatures::Checked,
        [Some(false), _] | [_, Some(false)] => Signatures::Off,
        _ => Signatures::Partly,
    }
}

/// The catalogue on disk: its folder and when Flatpak last fetched it. The newer one of the user's and the system's.
pub fn catalogue_dir() -> Option<(PathBuf, i64)> {
    let flathub = Flathub::new();
    let installations = [Installation::new_user(Cancellable::NONE), Installation::new_system(Cancellable::NONE)];
    installations
        .into_iter()
        .flatten()
        .filter_map(|i| i.remote_by_name(REMOTE, Cancellable::NONE).ok())
        .filter(|remote| flathub.is(remote) && !remote.is_disabled())
        .filter_map(|remote| {
            let dir = remote.appstream_dir(None)?.path()?;
            let stamp = remote.appstream_timestamp(None)?.path()?;
            dir.join("appstream.xml.gz").is_file().then(|| (dir, modified(&stamp)))
        })
        .max_by_key(|(_, at)| *at)
}

fn modified(file: &Path) -> i64 {
    let at = file.metadata().and_then(|m| m.modified()).unwrap_or(SystemTime::UNIX_EPOCH);
    at.duration_since(UNIX_EPOCH).map_or(0, |d| i64::try_from(d.as_secs()).unwrap_or(i64::MAX))
}

/// Where Flatpak keeps what the user changed about apps.
pub fn overrides() -> Result<PathBuf> {
    let dir = user()?.path().and_then(|p| p.path()).context("the user's Flatpak folder")?;
    Ok(dir.join("overrides"))
}

/// Where apps are installed: the user's own place first, then the system's.
pub fn installations() -> Result<Vec<Installation>> {
    let system = Installation::new_system(Cancellable::NONE).inspect_err(|e| log::warn!("system Flatpak apps: {e}"));
    Ok([user()?].into_iter().chain(system.ok()).collect())
}

/// Fetches Flathub's current catalogue; only what changed is downloaded.
pub fn refresh(cancel: &Cancellable) -> Result<()> {
    let installation = user()?;
    user_flathub(&installation)?;
    let fetched = installation.update_appstream_sync(REMOTE, None, Some(cancel));
    fetched.map_err(|e| named(&installation, e.into(), cancel)).context("Flathub's catalogue")
}

/// Without a connection Flatpak only says "no such ref"; asking Flathub for its list names the real cause.
fn named(installation: &Installation, error: anyhow::Error, cancel: &Cancellable) -> anyhow::Error {
    if reason(&error) != "gone" {
        return error;
    }
    installation.list_remote_refs_sync(REMOTE, Some(cancel)).err().map_or(error, anyhow::Error::from)
}

/// (app id, name, version, scope: user | system, source, bytes on disk)
pub type Installed = (String, String, String, String, String, u64);

/// The apps on this computer, by name. An app installed twice is listed once: the user's copy is the one that starts.
pub fn installed() -> Result<Vec<Installed>> {
    let mut apps: Vec<Installed> = Vec::new();
    for installation in installations()? {
        let scope = if installation.is_user() { "user" } else { "system" };
        for app in installation.list_installed_refs_by_kind(RefKind::App, Cancellable::NONE)? {
            let id = app.name().unwrap_or_default().to_string();
            if apps.iter().any(|a| a.0 == id) {
                continue;
            }
            let name = app.appdata_name().map_or_else(|| id.clone(), |n| n.to_string());
            let version = app.appdata_version().unwrap_or_default().to_string();
            let origin = app.origin().unwrap_or_default().to_string();
            apps.push((id, name, version, scope.to_owned(), origin, app.installed_size()));
        }
    }
    apps.sort_by_cached_key(|a| a.1.to_lowercase());
    Ok(apps)
}

/// What an install would bring.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Offer {
    /// Everything that comes: the app and the runtimes and add-ons it needs that are not here yet.
    pub download: u64,
    pub installed: u64,
    /// The part of `download` that other apps use too.
    pub shared: u64,
    /// What the app may touch without asking; see `permissions`.
    pub permissions: Vec<String>,
}

/// Asks Flathub for the app's size and permissions.
pub fn offer(reference: &str) -> Result<Offer> {
    let installation = user()?;
    user_flathub(&installation)?;
    let parsed = Ref::parse(reference)?;
    let remote_ref = installation.fetch_remote_ref_sync(
        REMOTE,
        RefKind::App,
        &parsed.name().unwrap_or_default(),
        parsed.arch().as_deref(),
        parsed.branch().as_deref(),
        Cancellable::NONE,
    )?;
    let metadata = remote_ref.metadata().context("the app has no metadata")?;
    let file = KeyFile::new();
    file.load_from_bytes(&metadata, KeyFileFlags::NONE).context("the app's metadata")?;
    let own = Offer {
        download: remote_ref.download_size(),
        installed: remote_ref.installed_size(),
        shared: 0,
        permissions: permissions(&file),
    };
    Ok(match needed(&installation, reference)? {
        // It is here already.
        None => own,
        Some(steps) => Offer {
            download: steps.iter().map(|s| s.download).sum(),
            installed: steps.iter().map(|s| s.installed).sum(),
            shared: steps.iter().filter(|s| s.reference != reference).map(|s| s.download).sum(),
            ..own
        },
    })
}

/// One package that a transaction would bring.
struct Step {
    reference: String,
    download: u64,
    installed: u64,
    /// It is not here yet, in any version.
    fresh: bool,
}

/// What an install of `reference` would fetch; `None` when the app is here.
fn needed(installation: &Installation, reference: &str) -> Result<Option<Vec<Step>>> {
    let transaction = Transaction::for_installation(installation, Cancellable::NONE)?;
    match transaction.add_install(REMOTE, reference, &[]) {
        Err(e) if e.matches(libflatpak::Error::AlreadyInstalled) => return Ok(None),
        other => other?,
    }
    plan(&transaction).map(Some)
}

/// What several apps together would fetch and take on the disk, with each shared part once: (download, installed).
pub fn together(references: &[String]) -> Result<(u64, u64)> {
    let installation = user()?;
    user_flathub(&installation)?;
    let transaction = Transaction::for_installation(&installation, Cancellable::NONE)?;
    let mut any = false;
    for reference in references {
        match transaction.add_install(REMOTE, reference, &[]) {
            Err(e) if e.matches(libflatpak::Error::AlreadyInstalled) => {}
            other => {
                other?;
                any = true;
            }
        }
    }
    let steps = if any { plan(&transaction)? } else { Vec::new() };
    Ok((steps.iter().map(|s| s.download).sum(), steps.iter().map(|s| s.installed).sum()))
}

/// Bytes that the update of an installed app downloads, with what its new version needs and is not here yet. Shared
/// parts that are only old are not in it: they have an update of their own.
pub fn update_size(installation: &Installation, reference: &str) -> Result<u64> {
    let transaction = Transaction::for_installation(installation, Cancellable::NONE)?;
    transaction.add_update(reference, &[], None)?;
    let steps = plan(&transaction)?;
    Ok(steps.iter().filter(|s| s.fresh || s.reference == reference).map(|s| s.download).sum())
}

/// Flatpak plans the transaction, and stops before anything is fetched.
fn plan(transaction: &Transaction) -> Result<Vec<Step>> {
    transaction.add_default_dependency_sources();
    let plan: Rc<Cell<Option<Vec<Step>>>> = Rc::default();
    transaction.connect_ready({
        let plan = plan.clone();
        move |transaction| {
            let steps = transaction.operations().into_iter().map(|operation| Step {
                download: download_size(&operation),
                installed: if whole(&operation) { operation.installed_size() } else { 0 },
                reference: operation.get_ref().unwrap_or_default().into(),
                fresh: operation.operation_type() == TransactionOperationType::Install,
            });
            plan.set(Some(steps.collect()));
            false
        }
    });
    let answer = transaction.run(Cancellable::NONE);
    match (plan.take(), answer) {
        (Some(steps), _) => Ok(steps),
        (None, Err(e)) => Err(e.into()),
        (None, Ok(())) => bail!("Flatpak made no plan"),
    }
}

/// Translations come only in the user's languages, a small part of the size their package names.
fn whole(operation: &TransactionOperation) -> bool {
    operation.subpaths().is_empty()
}

/// Bytes a step of a transaction downloads. A part of a package counts as nothing: nobody tells its size.
fn download_size(operation: &TransactionOperation) -> u64 {
    let fetches = operation.operation_type() != TransactionOperationType::Uninstall;
    if fetches && whole(operation) { operation.download_size() } else { 0 }
}

/// The app's fixed permissions as words, the widest reach first:
/// - "files:host", "files:home", "files:xdg-download" and other folders, with ":ro" for reading only
/// - "network"
/// - "devices:all" (the camera is one), "devices:input", "devices:usb", "devices:kvm", "devices:shm"
/// - "sockets:pulseaudio" (sound, and the microphone with it), "sockets:x11", "sockets:ssh-auth", "sockets:gpg-agent",
///   "sockets:pcsc", "sockets:cups"
/// - "features:bluetooth"
/// - "bus:session" and "bus:system" for a whole bus, "talk:<name>" and "system:<name>" for one service on them; a name
///   can end in ".*"
///
/// What every app has (its own window, notifications, the portals that ask) is not among them, nor what an app has to
/// ask for (a file through the file chooser, the camera).
pub fn permissions(metadata: &KeyFile) -> Vec<String> {
    let list = |key: &str| -> Vec<String> {
        let values = metadata.string_list("Context", key);
        let values: Vec<String> = values.map(|v| v.iter().map(ToString::to_string).collect()).unwrap_or_default();
        // "!place" takes a permission back. "if:x11:!has-wayland" is one with a condition: it can hold.
        let plain =
            |v: String| v.strip_prefix("if:").and_then(|v| v.split(':').next()).map_or(v.clone(), str::to_owned);
        values.into_iter().filter(|v| !v.starts_with('!')).map(plain).collect()
    };
    let known = |key: &str, words: &[&str]| -> Vec<String> {
        let mut found: Vec<String> = list(key).into_iter().filter(|v| words.contains(&v.as_str())).collect();
        found.dedup();
        found.into_iter().map(|v| format!("{key}:{v}")).collect()
    };
    let mut out = Vec::new();
    for place in list("filesystems") {
        // ":create" and ":rw" are the default reach.
        out.push(match place.rsplit_once(':') {
            Some((place, "ro")) => format!("files:{place}:ro"),
            Some((place, "rw" | "create")) => format!("files:{place}"),
            _ => format!("files:{place}"),
        });
    }
    let reach = |word: &String| match word.as_str() {
        "files:host" => 0,
        "files:home" => 1,
        "files:host:ro" => 2,
        "files:home:ro" => 3,
        _ => 4,
    };
    out.sort_by_key(reach);
    if list("shared").iter().any(|s| s == "network") {
        out.push("network".to_owned());
    }
    out.extend(known("devices", &["all", "input", "usb", "kvm", "shm"]));
    let sockets = list("sockets");
    // "fallback-x11" gives X11 only where Wayland is missing, and wins over the "x11" beside it for old versions.
    let has = |socket: &str| sockets.iter().any(|s| s == socket);
    let x11 = if has("fallback-x11") { !has("wayland") } else { has("x11") };
    out.extend(known("sockets", &["pulseaudio", "ssh-auth", "gpg-agent", "pcsc", "cups"]));
    if x11 {
        out.push("sockets:x11".to_owned());
    }
    out.extend(known("features", &["bluetooth"]));
    if has("session-bus") {
        out.push("bus:session".to_owned());
    }
    if has("system-bus") {
        out.push("bus:system".to_owned());
    }
    let own = metadata.string("Application", "name").unwrap_or_default();
    for (group, word) in [("Session Bus Policy", "talk"), ("System Bus Policy", "system")] {
        let Ok(names) = metadata.keys(group) else { continue };
        for name in &names {
            let policy = metadata.string(group, name).unwrap_or_default();
            if (policy == "talk" || policy == "own") && !(word == "talk" && everyday(name, &own)) {
                out.push(format!("{word}:{name}"));
            }
        }
    }
    out
}

/// A name on the session bus that gives an app nothing of the user's: its own, the media keys, the bar's icons.
fn everyday(name: &str, own: &str) -> bool {
    const EVERYDAY: [&str; 12] = [
        "org.freedesktop.portal",
        "org.freedesktop.Notifications",
        "org.freedesktop.ScreenSaver",
        "org.freedesktop.PowerManagement",
        "org.gnome.SessionManager",
        "org.gnome.ScreenSaver",
        "org.mpris.MediaPlayer2",
        "org.kde.StatusNotifierWatcher",
        "org.kde.StatusNotifierItem",
        "org.kde.JobViewServer",
        "org.a11y.Bus",
        "com.canonical",
    ];
    let under = |of: &str| {
        let name = name.strip_suffix(".*").unwrap_or(name);
        !of.is_empty() && name.strip_prefix(of).is_some_and(|rest| rest.is_empty() || rest.starts_with(['.', '-']))
    };
    under(own) || EVERYDAY.iter().any(|of| under(of))
}

/// Bytes done and bytes in all.
pub type Progress = dyn Fn(u64, u64);

/// Installs `reference` from Flathub for this user, with the runtime it needs unless the system already has it. `shown`:
/// the permission words that the person saw, if any; a version that wants more, published since, fails as
/// "permissions".
pub fn install(
    reference: &str,
    shown: Option<Vec<String>>,
    cancel: &Cancellable,
    progress: impl Fn(u64, u64) + 'static,
) -> Result<()> {
    let installation = user()?;
    user_flathub(&installation)?;
    let transaction = Transaction::for_installation(&installation, Some(cancel))?;
    transaction.add_default_dependency_sources();
    match transaction.add_install(REMOTE, reference, &[]) {
        Err(e) if e.matches(libflatpak::Error::AlreadyInstalled) => return Ok(()),
        other => other?,
    }
    let beyond = shown.map(|shown| -> Box<Beyond> {
        Box::new(move |_: &[String], new: &[String]| crate::updates::wanted(&shown, new, &[]))
    });
    run(&transaction, cancel, beyond, Box::new(progress)).map_err(|e| named(&installation, e, cancel))
}

/// From the permission words of an app here and of the version that comes: those nobody said yes to.
pub type Beyond = dyn Fn(&[String], &[String]) -> Vec<String>;

/// Brings `references` to their newest version, or the one of them to `commit`, with what they need. With `beyond`, an
/// app's version that wants more fails as "permissions" before anything is fetched.
pub fn update(
    installation: &Installation,
    references: &[String],
    commit: Option<&str>,
    beyond: Option<Box<Beyond>>,
    cancel: &Cancellable,
    progress: Box<Progress>,
) -> Result<()> {
    if installation.is_user() {
        user_flathub(installation)?;
    }
    let transaction = Transaction::for_installation(installation, Some(cancel))?;
    transaction.add_default_dependency_sources();
    for reference in references {
        transaction.add_update(reference, &[], commit)?;
    }
    run(&transaction, cancel, beyond, progress).map_err(|e| named(installation, e, cancel))
}

/// Why the operation must not run, from the app's metadata it replaces, if one is here, and the one it brings.
fn refusal(operation: &TransactionOperation, beyond: &Beyond) -> Option<Failure> {
    let name = String::from(operation.get_ref().unwrap_or_default());
    if !name.starts_with("app/") || operation.operation_type() == TransactionOperationType::Uninstall {
        return None;
    }
    let old = operation.old_metadata().map(|old| permissions(&old));
    let first = operation.operation_type() == TransactionOperationType::Install;
    let (Some(old), Some(new)) = (old.or_else(|| first.then(Vec::new)), operation.metadata()) else {
        return Some(Failure { reason: "other", message: format!("{name} has no metadata") });
    };
    let wants = beyond(&old, &permissions(&new));
    (!wants.is_empty()).then(|| Failure { reason: "permissions", message: format!("{name} wants {wants:?} too") })
}

pub fn not_installed(id: &str) -> glib::Error {
    glib::Error::new(libflatpak::Error::NotInstalled, &format!("{id} is not installed"))
}

/// Removes the app `id` from where it is installed, with the runtimes only it used.
pub fn remove(id: &str, cancel: &Cancellable) -> Result<()> {
    for installation in installations()? {
        let Ok(app) = installation.current_installed_app(id, Some(cancel)) else { continue };
        let reference = app.format_ref().context("the app has no name")?;
        let unused = |installation: &Installation| -> Vec<String> {
            let refs = installation.list_unused_refs(None, Some(cancel)).unwrap_or_default();
            refs.iter().filter_map(RefExt::format_ref).map(Into::into).collect()
        };
        let before = unused(&installation);
        let transaction = Transaction::for_installation(&installation, Some(cancel))?;
        transaction.add_uninstall(&reference)?;
        run(&transaction, cancel, None, Box::new(|_, _| {}))?;
        installation.drop_caches(Some(cancel))?;
        // What was unused before is not this app's: another program may count on it.
        let left: Vec<String> = unused(&installation).into_iter().filter(|r| !before.contains(r)).collect();
        if !left.is_empty()
            && let Err(e) = remove_all(&installation, &left, cancel)
        {
            log::warn!("{id} is removed, its runtime stays: {e:#}");
        }
        return Ok(());
    }
    Err(not_installed(id).into())
}

fn remove_all(installation: &Installation, references: &[String], cancel: &Cancellable) -> Result<()> {
    let transaction = Transaction::for_installation(installation, Some(cancel))?;
    for reference in references {
        transaction.add_uninstall(reference)?;
    }
    run(&transaction, cancel, None, Box::new(|_, _| {}))
}

fn run(
    transaction: &Transaction,
    cancel: &Cancellable,
    beyond: Option<Box<Beyond>>,
    progress: Box<Progress>,
) -> Result<()> {
    let progress: Rc<Progress> = progress.into();
    let total = Rc::new(Cell::new(0u64));
    let finished = Rc::new(Cell::new(0u64));
    let failure: Rc<Cell<Option<Failure>>> = Rc::default();
    transaction.connect_ready({
        let (total, progress, failure) = (total.clone(), progress.clone(), failure.clone());
        move |transaction| {
            let sizes = transaction.operations();
            if let Some(beyond) = &beyond
                && let Some(refused) = sizes.iter().find_map(|operation| refusal(operation, beyond))
            {
                failure.set(Some(refused));
                return false;
            }
            total.set(sizes.iter().map(download_size).sum());
            progress(0, total.get());
            true
        }
    });
    // Not connect_operation_done: the binding takes its commit as a string, and a removal has none, which aborts. The
    // step before is done when the next one begins; the end of the last one is the end of the job.
    transaction.connect_new_operation({
        let step_size = Cell::new(0u64);
        move |_, operation, step| {
            finished.set(finished.get() + step_size.replace(download_size(operation)));
            let (size, total) = (step_size.get(), total.clone());
            let (finished, progress) = (finished.clone(), progress.clone());
            step.set_update_frequency(PROGRESS_INTERVAL);
            step.connect_changed(move |step| {
                let percent = u64::try_from(step.progress().clamp(0, 100)).unwrap_or(0);
                progress(finished.get() + size / 100 * percent, total.get());
            });
        }
    });
    transaction.connect_operation_error({
        let failure = failure.clone();
        move |_, operation, error, details| {
            // The binding cut "NON_" off the name: the flag marks an error that does not stop the transaction.
            if details.contains(TransactionErrorDetails::FATAL) {
                log::warn!("{}: {error}", operation.get_ref().unwrap_or_default());
                return true;
            }
            failure.set(Some(Failure { reason: glib_reason(error), message: error.message().to_owned() }));
            false
        }
    });
    match transaction.run(Some(cancel)) {
        Ok(()) => Ok(()),
        Err(e) => Err(failure.take().map_or_else(|| e.into(), anyhow::Error::from)),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(metadata: &str) -> Vec<String> {
        let file = KeyFile::new();
        file.load_from_data(metadata, KeyFileFlags::NONE).unwrap();
        permissions(&file)
    }

    #[test]
    fn permissions_name_what_an_app_can_reach() {
        let wide = "[Application]\nname=org.x.App\n[Context]\nshared=network;ipc;\nsockets=x11;wayland;session-bus;\n\
            devices=dri;all;\nfilesystems=xdg-config/x:create;home:ro;host;!xdg-music;\n\
            [Session Bus Policy]\norg.freedesktop.Flatpak=talk\norg.freedesktop.Notifications=talk\n";
        assert_eq!(
            words(wide),
            [
                "files:host",
                "files:home:ro",
                "files:xdg-config/x",
                "network",
                "devices:all",
                "sockets:x11",
                "bus:session",
                "talk:org.freedesktop.Flatpak"
            ]
        );
        // As many apps on Flathub have it: X11 only stands in where Wayland is missing.
        let common = "[Application]\nname=org.x.App\n[Context]\nsockets=x11;wayland;fallback-x11;pulseaudio;pcsc;\n\
            features=bluetooth;devel;\ndevices=dri;input;!kvm;\nfilesystems=xdg-run/pipewire-0;/media;\n\
            [Session Bus Policy]\norg.freedesktop.secrets=talk\norg.freedesktop.portal.Fcitx=talk\norg.kde.*=talk\n\
            org.x.App.*=own\norg.mpris.MediaPlayer2.x=own\norg.y=see\n\
            [System Bus Policy]\norg.freedesktop.UDisks2=talk\n";
        assert_eq!(
            words(common),
            [
                "files:xdg-run/pipewire-0",
                "files:/media",
                "devices:input",
                "sockets:pulseaudio",
                "sockets:pcsc",
                "features:bluetooth",
                "talk:org.freedesktop.secrets",
                "talk:org.kde.*",
                "system:org.freedesktop.UDisks2"
            ]
        );
        assert_eq!(words("[Context]\nsockets=fallback-x11;x11;\n"), ["sockets:x11"], "no Wayland to fall back from");
        assert_eq!(
            words("[Context]\nsockets=if:x11:!has-wayland;pulseaudio;\n"),
            ["sockets:pulseaudio", "sockets:x11"]
        );
        assert!(words("[Application]\nname=org.x.App\n[Context]\nsockets=wayland;\nshared=ipc;\n").is_empty());
        assert!(words("[Application]\nname=org.x.App\n").is_empty());
    }

    #[test]
    fn only_the_real_flathub_with_its_key_counts() {
        let flathub = Flathub { file: String::new(), url: Some(URL) };
        let remote = |url: &str, verify| {
            let remote = Remote::new(REMOTE);
            remote.set_url(url);
            remote.set_gpg_verify(verify);
            remote
        };
        assert!(flathub.is(&remote("https://dl.flathub.org/repo", true)));
        assert!(!flathub.is(&remote("https://dl.flathub.org/repo/", false)), "signatures off");
        assert!(!flathub.is(&remote("https://dl.flathub.org.example/repo/", true)));
        assert!(!flathub.is(&remote("http://dl.flathub.org/repo/", true)));
    }

    #[test]
    fn a_missing_signature_check_is_noticed() {
        let checks = |lines: &str| {
            let file = KeyFile::new();
            file.load_from_data(&format!("[remote \"flathub\"]\nurl=x\n{lines}"), KeyFileFlags::NONE).unwrap();
            signature_checks(&file)
        };
        assert_eq!(checks("gpg-verify=true\ngpg-verify-summary=true\n"), Signatures::Checked);
        assert_eq!(checks(""), Signatures::Partly);
        assert_eq!(checks("gpg-verify=true\n"), Signatures::Partly);
        assert_eq!(checks("gpg-verify=true\ngpg-verify-summary=false\n"), Signatures::Off);
    }

    #[test]
    fn failures_get_a_reason_a_person_can_act_on() {
        let io = |kind, text| anyhow::Error::from(glib::Error::new::<gio::IOErrorEnum>(kind, text));
        assert_eq!(reason(&io(gio::IOErrorEnum::HostNotFound, "x")), "network");
        assert_eq!(reason(&io(gio::IOErrorEnum::TimedOut, "x").context("Flathub's catalogue")), "timeout");
        assert_eq!(reason(&io(gio::IOErrorEnum::NoSpace, "x")), "space");
        assert_eq!(reason(&io(gio::IOErrorEnum::Failed, "While fetching https://x: [7] Couldn't connect")), "network");
        assert_eq!(
            reason(&io(gio::IOErrorEnum::Failed, "GPG verification enabled, but no signatures found")),
            "signature"
        );
        assert_eq!(reason(&glib::Error::new(libflatpak::Error::OutOfSpace, "x").into()), "space");
        let step = Failure { reason: "gone", message: "x".into() };
        assert_eq!(reason(&anyhow::Error::from(step)), "gone");
        assert_eq!(reason(&anyhow::anyhow!("x")), "other");
    }
}
