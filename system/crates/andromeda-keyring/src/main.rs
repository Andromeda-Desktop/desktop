//! andromeda-keyring: started with the session, it brings KWallet's passwords over and ends. No root, no name on the bus.

use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

use andromeda_keyring::import::{self, Answer, Collections, Shared};
use andromeda_keyring::state::{self, Event, Import};
use andromeda_keyring::{bus, item, kwallet, notice};
use andromeda_rt::Shutdown;
use andromeda_rt::logged::Logged as _;
use andromeda_rt::secrets::{Error, SHARED, SecretService};
use anyhow::{Context, Result, bail};
use zbus::Connection;
use zbus::fdo::DBusProxy;

const BLOCKING_THREADS: usize = 1;
/// The folder start-andromeda puts first, with the setting that keeps KWallet off the shared name.
const SESSION_CONFIG: &str = "andromeda/session-config";
const WALLET_START: Duration = Duration::from_secs(10);

fn main() -> ExitCode {
    andromeda_rt::crash::init("andromeda-keyring");
    let done = andromeda_rt::run(BLOCKING_THREADS, |shutdown| async move { end_with(shutdown).await });
    match done {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            log::error!("{e:#}");
            ExitCode::FAILURE
        }
    }
}

async fn end_with(shutdown: Shutdown) -> Result<()> {
    tokio::select! {
        () = shutdown.cancelled() => Ok(()),
        done = session() => done,
    }
}

fn directory(variable: &str) -> Option<PathBuf> {
    std::env::var_os(variable).map(PathBuf::from).filter(|p| p.is_absolute())
}

async fn session() -> Result<()> {
    let home = directory("HOME").context("no HOME")?;
    let state = directory("XDG_STATE_HOME").unwrap_or_else(|| home.join(".local/state")).join("andromeda/keyring");
    let wallets = directory("XDG_DATA_HOME").unwrap_or_else(|| home.join(".local/share")).join("kwalletd");
    tokio::fs::create_dir_all(&state).await.with_context(|| state.display().to_string())?;
    let bus = Connection::session().await.context("the session bus")?;
    match state::load(&state).context("how far the import is")? {
        Import::Pending => {
            if kwallet::has_wallet(&wallets)? {
                bring(&bus, &state).await?;
            }
        }
        Import::Declined => return Ok(()),
        Import::Copied => {}
    }
    settle(&bus).await
}

/// The wallet KDE's login opened, without a question.
async fn release_wallet(bus: &Connection) {
    let Some(socket) = std::env::var_os("PAM_KWALLET5_LOGIN") else { return };
    let environment =
        kwallet::lines(std::env::vars_os().filter_map(|(k, v)| Some((k.into_string().ok()?, v.into_string().ok()?))));
    match kwallet::release(Path::new(&socket), &environment).await {
        // A call before it has its name would start a second KWallet, which has no key.
        Ok(true) => match tokio::time::timeout(WALLET_START, bus::owned(bus, kwallet::NAME)).await {
            Ok(owned) => _ = owned.logged("wait for the wallet opened at login"),
            Err(_) => log::warn!("the wallet opened at login did not start"),
        },
        Ok(false) => {}
        Err(e) => log::warn!("the wallet opened at login: {e}"),
    }
}

/// The open default collection of the shared keyring, or `None` when it is locked or there is none.
async fn open_default(shared: &SecretService) -> Result<Option<Shared>, Error> {
    let Some(collection) = shared.default_collection().await? else { return Ok(None) };
    if shared.locked(&collection).await? {
        return Ok(None);
    }
    Ok(Some(Shared::new(shared.clone(), collection)))
}

async fn bring(bus: &Connection, state: &Path) -> Result<()> {
    if !std::env::var("XDG_CONFIG_DIRS").is_ok_and(|dirs| dirs.split(':').any(|d| d.ends_with(SESSION_CONFIG))) {
        log::info!("this session has no setting that keeps KWallet off the shared name, so it is not started");
        return Ok(());
    }
    let daemon = DBusProxy::new(bus).await?;
    if !daemon.list_activatable_names().await?.iter().any(|n| n.as_str() == kwallet::NAME) {
        log::info!("wallet files are here, but KWallet is not installed");
        return Ok(());
    }
    let shared = SecretService::new(bus.clone(), SHARED);
    let collection = shared.default_collection().await?;
    release_wallet(bus).await;
    let kde = SecretService::new(bus.clone(), kwallet::NAME);
    let paths = match kde.collections().await {
        Ok(paths) if paths.is_empty() => return Ok(()),
        Ok(paths) => paths,
        Err(e) => {
            log::info!("KWallet is turned off or does not answer: {e}");
            return Ok(());
        }
    };
    if daemon.get_name_owner(SHARED.try_into()?).await? == daemon.get_name_owner(kwallet::NAME.try_into()?).await? {
        bail!("KWallet keeps the apps' passwords in this session");
    }

    let mut locked = Vec::new();
    for path in &paths {
        if kde.locked(path).await? {
            locked.push((&kde, path));
        }
    }
    if let Some(collection) = &collection
        && shared.locked(collection).await?
    {
        locked.push((&shared, collection));
    }
    let asked = !locked.is_empty() || collection.is_none();
    if asked {
        let pressed = notice::ask(
            bus,
            "Bring your passwords from KDE?",
            "Keeps your apps signed in. KDE may ask for its wallet password.",
            &["bring", "Bring them over", "never", "Don't ask again"],
        );
        match pressed.await?.as_deref() {
            Some("bring") => {}
            Some("never") => {
                state::advance(state, Event::Decline)?;
                return Ok(());
            }
            _ => return Ok(()),
        }
        for (service, path) in locked {
            match service.unlock(path).await {
                Ok(()) => {}
                Err(Error::Dismissed) => return Ok(()),
                Err(e) => return Err(e.into()),
            }
        }
    }

    let collection = match collection {
        Some(collection) => collection,
        // A login without a password makes none. The name matters: gnome-keyring's portal looks for "login".
        None => match shared.create_default("login").await {
            Ok(collection) => collection,
            Err(Error::Dismissed) => return Ok(()),
            Err(e) => return Err(e.into()),
        },
    };

    let from = Collections { service: kde, paths };
    let report = import::copy(&from, &Shared::new(shared, collection)).await?;
    state::advance(state, Event::Finish)?;
    log::info!("passwords from KWallet: {report:?}");
    if asked && report.added > 0 {
        notice::tell(bus, "Your KDE passwords are here", "Restart apps that are open, so they find them.").await?;
    }
    Ok(())
}

/// Asks about the apps that have more than one key.
async fn settle(bus: &Connection) -> Result<()> {
    let Some(ring) = open_default(&SecretService::new(bus.clone(), SHARED)).await? else { return Ok(()) };
    let open = import::questions(&ring).await?;
    if open.is_empty() {
        return Ok(());
    }
    let mut names: Vec<_> = open.iter().map(|(i, aside)| item::name(&aside.place, &i.about.label)).collect();
    names.sort();
    names.dedup();
    let names = names.join(", ");
    // A notice shows two lines until it is opened, so the advice comes before the names.
    let body = format!("Keep current if these work now. KDE's differ for: {names}. Neither is deleted.");
    let pressed = notice::ask(
        bus,
        "Which saved sign-ins should apps use?",
        &body,
        &["keep", "Keep current", "other", "Use the others"],
    );
    let answer = match pressed.await?.as_deref() {
        Some("keep") => Answer::KeepCurrent,
        Some("other") => Answer::UseOther,
        _ => return Ok(()),
    };
    import::answer(&ring, &open, answer).await?;
    if answer == Answer::UseOther {
        notice::tell(bus, "Restart these apps", &format!("They use the other sign-ins from then on: {names}.")).await?;
    }
    Ok(())
}
