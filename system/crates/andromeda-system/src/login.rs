//! `/org/andromeda/System1/Login`: the shell's door to logind for power actions, inhibitors, the session list and
//! backlight brightness. This service calls login1 as root, so it first makes logind's own polkit checks, with
//! logind's action ids, for the caller: each call needs the same authorization as when the caller asks logind.

use std::collections::HashMap;
use std::fmt::Display;
use std::fs;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::Path;

use andromeda_rt::bus::Caller;
use futures_util::StreamExt;
use zbus::fdo::{Error, Result};
use zbus::message::Header;
use zbus::object_server::{InterfaceRef, SignalEmitter};
use zbus::proxy::CacheProperties;
use zbus::zvariant::{DynamicType, Type};
use zbus::{Connection, DBusError, OwnedFd, OwnedObjectPath, OwnedVariant, interface};

use tokio::sync::{Mutex, mpsc};

use crate::polkit::{self, Auth};
use crate::sleep::{self, Event};

pub const PATH: &str = "/org/andromeda/System1/Login";
pub(crate) const LOGIN1: &str = "org.freedesktop.login1";
const LOGIN1_PATH: &str = "/org/freedesktop/login1";
const MANAGER: &str = "org.freedesktop.login1.Manager";
pub(crate) const SESSION: &str = "org.freedesktop.login1.Session";
const USER: &str = "org.freedesktop.login1.User";
/// `SD_LOGIND_ROOT_CHECK_INHIBITORS`: root's calls also honour "block-weak" inhibitors (org.freedesktop.login1(5)).
const ROOT_CHECK_INHIBITORS: u64 = 1 << 0;
/// `SD_LOGIND_SKIP_INHIBITORS`: the call passes "block" and "block-weak" inhibitors.
const SKIP_INHIBITORS: u64 = 1 << 4;
/// `pam_faillock`'s tally directory (faillock.conf `dir` default); the unit may write only here.
const FAILLOCK_DIR: &str = "/run/faillock";
const FIRMWARE: &str = "reboot-to-firmware-setup";
const FIRMWARE_ACTION: &str = "org.freedesktop.login1.set-reboot-to-firmware-setup";
// Keep System1's firmware request and the existing setter from changing the flag concurrently.
static FIRMWARE_CHANGE: Mutex<()> = Mutex::const_new(());
/// logind Manager properties that `ManagerProperties` returns.
const MIRRORED: [&str; 8] = [
    "BlockInhibited",
    "HandleLidSwitch",
    "HandleLidSwitchDocked",
    "HandleLidSwitchExternalPower",
    "HandlePowerKey",
    "PreparingForShutdown",
    "PreparingForSleep",
    "ScheduledShutdown",
];

/// (what, who, why, mode, uid, pid), as logind's `ListInhibitors`.
pub type Inhibitor = (String, String, String, String, u32, u32);
/// (id, uid, user, seat, path), as logind's `ListSessions`.
pub type SessionRow = (String, u32, String, String, OwnedObjectPath);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum PowerAction {
    Reboot,
    PowerOff,
    Suspend,
    Hibernate,
    SuspendThenHibernate,
}

impl PowerAction {
    fn parse(name: &str) -> Result<Self> {
        Ok(match name {
            "reboot" => Self::Reboot,
            "power-off" => Self::PowerOff,
            "suspend" => Self::Suspend,
            "hibernate" => Self::Hibernate,
            "suspend-then-hibernate" => Self::SuspendThenHibernate,
            _ => return Err(Error::InvalidArgs(format!("unknown power action {name:?}"))),
        })
    }

    fn method(self) -> &'static str {
        match self {
            Self::Reboot => "RebootWithFlags",
            Self::PowerOff => "PowerOffWithFlags",
            Self::Suspend => "SuspendWithFlags",
            Self::Hibernate => "HibernateWithFlags",
            Self::SuspendThenHibernate => "SuspendThenHibernateWithFlags",
        }
    }

    fn can_method(self) -> &'static str {
        match self {
            Self::Reboot => "CanReboot",
            Self::PowerOff => "CanPowerOff",
            Self::Suspend => "CanSuspend",
            Self::Hibernate => "CanHibernate",
            Self::SuspendThenHibernate => "CanSuspendThenHibernate",
        }
    }

    /// The inhibitor kind that stops it.
    fn what(self) -> &'static str {
        match self {
            Self::Reboot | Self::PowerOff => "shutdown",
            _ => "sleep",
        }
    }

    /// logind's polkit action stem; suspend-then-hibernate uses hibernate's.
    fn polkit(self) -> &'static str {
        match self {
            Self::Reboot => "reboot",
            Self::PowerOff => "power-off",
            Self::Suspend => "suspend",
            Self::Hibernate | Self::SuspendThenHibernate => "hibernate",
        }
    }
}

/// How inhibitors stop an action for a caller, strongest last.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
enum Block {
    None,
    Weak,
    Strong,
}

/// logind's rule since systemd 257: "block" stops every caller, its owner too; "block-weak" stops all uids but its
/// owner's; "delay" stops nobody.
fn block(inhibitors: &[Inhibitor], what: &str, uid: u32) -> Block {
    inhibitors
        .iter()
        .filter(|(kinds, ..)| kinds.split(':').any(|kind| kind == what))
        .map(|(_, _, _, mode, owner, _)| match mode.as_str() {
            "block" => Block::Strong,
            "block-weak" if *owner != uid => Block::Weak,
            _ => Block::None,
        })
        .max()
        .unwrap_or(Block::None)
}

/// Session classes that are no login: per-user service managers.
fn counts_as_login(class: &str) -> bool {
    !class.starts_with("manager")
}

/// The polkit actions logind checks before `action`, in its order, and the flags for System1's call as root. `Err`
/// when a "block" inhibitor stops it and the caller did not ask to skip inhibitors.
fn power_plan(
    action: PowerAction,
    other_sessions: bool,
    block: Block,
    skip_inhibitors: bool,
) -> std::result::Result<(Vec<String>, u64), String> {
    if block == Block::Strong && !skip_inhibitors {
        return Err(format!("{} is blocked by an inhibitor", action.polkit()));
    }
    let blocked = block != Block::None;
    let stem = action.polkit();
    let mut checks = Vec::new();
    if other_sessions {
        checks.push(format!("org.freedesktop.login1.{stem}-multiple-sessions"));
    }
    if blocked {
        checks.push(format!("org.freedesktop.login1.{stem}-ignore-inhibit"));
    }
    if checks.is_empty() {
        checks.push(format!("org.freedesktop.login1.{stem}"));
    }
    // logind refuses root a "block" inhibitor, and with ROOT_CHECK_INHIBITORS a "block-weak" one, that appears after
    // the checks; only a skip the caller asked for and passed ignore-inhibit for goes past them.
    let flags = match (block, skip_inhibitors) {
        (Block::None, _) => ROOT_CHECK_INHIBITORS,
        (Block::Weak, false) => 0,
        _ => SKIP_INHIBITORS,
    };
    Ok((checks, flags))
}

/// logind's `Can*` word for the answers to each needed action.
fn can_answer(answers: &[Auth]) -> &'static str {
    if answers.contains(&Auth::No) {
        "no"
    } else if answers.contains(&Auth::Challenge) {
        "challenge"
    } else {
        "yes"
    }
}

/// logind's polkit action for an inhibitor of one `kind` in `mode`. Only shutdown and sleep: logind applies idle and
/// handle-* inhibitors only while their owner's session is active, and System1 has no session, so logind would apply
/// them in every session and the greeter. Callers take those from logind directly.
fn inhibit_action(kind: &str, mode: &str) -> Option<String> {
    match kind {
        "shutdown" | "sleep" => {
            let mode = if mode == "delay" { "delay" } else { "block" };
            Some(format!("org.freedesktop.login1.inhibit-{mode}-{kind}"))
        }
        _ => None,
    }
}

/// The power action of a shutdown that `ScheduleShutdown` takes, in logind's names.
fn schedulable(action: &str) -> Result<PowerAction> {
    match action {
        "poweroff" => Ok(PowerAction::PowerOff),
        "reboot" => Ok(PowerAction::Reboot),
        _ => Err(Error::InvalidArgs(format!("cannot schedule {action:?}"))),
    }
}

/// logind's polkit action for cancelling a shutdown that another uid scheduled, by its scheduled action name.
fn cancel_action(scheduled: &str) -> Option<&'static str> {
    match scheduled.strip_prefix("dry-").unwrap_or(scheduled) {
        "poweroff" => Some("org.freedesktop.login1.power-off"),
        "reboot" | "kexec" | "soft-reboot" => Some("org.freedesktop.login1.reboot"),
        "halt" => Some("org.freedesktop.login1.halt"),
        _ => None,
    }
}

fn failed(what: &str, e: impl Display) -> Error {
    Error::Failed(format!("logind {what}: {e}"))
}

async fn call<B: serde::Serialize + DynamicType>(
    conn: &Connection,
    path: &str,
    interface: &str,
    method: &str,
    body: &B,
) -> Result<zbus::Message> {
    conn.call_method(Some(LOGIN1), path, Some(interface), method, body).await.map_err(|e| failed(method, e))
}

pub(crate) async fn manager<B, R>(conn: &Connection, method: &str, body: &B) -> Result<R>
where
    B: serde::Serialize + DynamicType,
    R: serde::de::DeserializeOwned + Type,
{
    call(conn, LOGIN1_PATH, MANAGER, method, body).await?.body().deserialize::<R>().map_err(|e| failed(method, e))
}

pub(crate) async fn property<R>(conn: &Connection, path: &str, interface: &str, name: &str) -> Result<R>
where
    R: TryFrom<OwnedVariant>,
    R::Error: Display,
{
    let reply = call(conn, path, "org.freedesktop.DBus.Properties", "Get", &(interface, name)).await?;
    let value: OwnedVariant = reply.body().deserialize().map_err(|e| failed(name, e))?;
    R::try_from(value).map_err(|e| failed(name, e))
}

/// The process that sent the call.
pub(crate) async fn caller(conn: &Connection, header: &Header<'_>) -> Result<Caller> {
    andromeda_rt::bus::caller(conn, header).await
}

/// Whether a user other than `uid` has a login session; logind then asks for the multiple-sessions action.
async fn other_sessions(conn: &Connection, uid: u32) -> Result<bool> {
    let sessions: Vec<SessionRow> = manager(conn, "ListSessions", &()).await?;
    for (_, _, _, _, path) in sessions.iter().filter(|row| row.1 != uid) {
        // A session that ends meanwhile still counts: more authorization, never less.
        if property::<String>(conn, path.as_str(), SESSION, "Class").await.map_or(true, |c| counts_as_login(&c)) {
            return Ok(true);
        }
    }
    Ok(false)
}

/// `power_plan` for the caller with logind's current inhibitors and sessions.
async fn power_plan_for(
    conn: &Connection,
    uid: u32,
    action: PowerAction,
    skip_inhibitors: bool,
) -> Result<std::result::Result<(Vec<String>, u64), String>> {
    let inhibitors: Vec<Inhibitor> = manager(conn, "ListInhibitors", &()).await?;
    let others = other_sessions(conn, uid).await?;
    Ok(power_plan(action, others, block(&inhibitors, action.what(), uid), skip_inhibitors))
}

/// `session`, or with an empty one the session of the caller's process, else the display session of the caller's user.
pub(crate) async fn session_path(conn: &Connection, session: &str, caller: &Caller) -> Result<OwnedObjectPath> {
    if !session.is_empty() {
        return manager(conn, "GetSession", &(session,)).await;
    }
    // logind has no pidfd lookup: the answer names the caller only if a pidfd shows its process still runs.
    if caller.pidfd.is_some()
        && let Ok(path) = manager::<_, OwnedObjectPath>(conn, "GetSessionByPID", &(caller.pid,)).await
    {
        if !caller.alive() {
            return Err(Error::Failed(format!("process {} exited during the call", caller.pid)));
        }
        return Ok(path);
    }
    let uid = caller.uid;
    let user: OwnedObjectPath = manager(conn, "GetUser", &(uid,)).await?;
    let (_, display): (String, OwnedObjectPath) = property(conn, user.as_str(), USER, "Display").await?;
    if display.as_str() == "/" { Err(Error::Failed(format!("user {uid} has no session"))) } else { Ok(display) }
}

/// Makes logind's polkit checks for `action` for the caller and returns the flags for System1's call as root.
async fn authorize_power(
    conn: &Connection,
    header: &Header<'_>,
    action: PowerAction,
    interactive: bool,
    skip_inhibitors: bool,
) -> Result<(u32, u64)> {
    authorize_power_plan(conn, header, action, interactive, skip_inhibitors, false)
        .await
        .map(|(uid, flags, _)| (uid, flags))
}

async fn authorize_power_plan(
    conn: &Connection,
    header: &Header<'_>,
    action: PowerAction,
    interactive: bool,
    skip_inhibitors: bool,
    distinguish_dismissal: bool,
) -> Result<(u32, u64, Vec<String>)> {
    let uid = caller(conn, header).await?.uid;
    let mut passed: Vec<String> = Vec::new();
    // Inhibitors and sessions can change while a polkit dialog is open: plan again until no new check is due.
    loop {
        let (checks, flags) = power_plan_for(conn, uid, action, skip_inhibitors).await?.map_err(Error::AccessDenied)?;
        let due: Vec<String> = checks.into_iter().filter(|check| !passed.contains(check)).collect();
        if due.is_empty() {
            return Ok((uid, flags, passed));
        }
        for check in due {
            if distinguish_dismissal {
                polkit::check_with_dismissal(conn, header, &check, interactive).await?;
            } else {
                polkit::check_with(conn, header, &check, interactive).await?;
            }
            passed.push(check);
        }
    }
}

async fn logind_bool(conn: &Connection, owner: &str, property: &str) -> Result<bool> {
    let reply = conn
        .call_method(Some(owner), LOGIN1_PATH, Some("org.freedesktop.DBus.Properties"), "Get", &(MANAGER, property))
        .await
        .map_err(|e| failed(property, e))?;
    let value: OwnedVariant = reply.body().deserialize().map_err(|e| failed(property, e))?;
    bool::try_from(value).map_err(|e| failed(property, e))
}

async fn set_firmware_flag(conn: &Connection, owner: &str, enabled: bool) -> zbus::Result<zbus::Message> {
    conn.call_method(Some(owner), LOGIN1_PATH, Some(MANAGER), "SetRebootToFirmwareSetup", &(enabled,)).await
}

enum FirmwareReply {
    Accepted,
    Refused(String),
    Uncertain(String),
}

async fn firmware_reboot_reply(conn: &Connection, owner: &str, flags: u64) -> Result<FirmwareReply> {
    // zbus::call_method turns standard errors into senderless FDO errors. Keep the raw reply
    // only for this request so an explicit refusal must come from the exact logind instance.
    let this = conn.unique_name().ok_or_else(|| Error::Failed("System1 has no bus name.".into()))?;
    let request = zbus::Message::method_call(LOGIN1_PATH, "RebootWithFlags")
        .destination(owner)
        .interface(MANAGER)
        .sender(this)
        .build(&(flags,))?;
    let serial = request.primary_header().serial_num();
    let mut replies = zbus::MessageStream::from(conn);
    tokio::time::timeout(std::time::Duration::from_secs(25), async {
        conn.send(&request).await?;
        while let Some(msg) = replies.next().await {
            let msg = msg?;
            let header = msg.header();
            if header.reply_serial() != Some(serial)
                || header.destination().is_none_or(|destination| destination.as_str() != this.as_str())
            {
                continue;
            }
            let sender = header.sender().map(zbus::names::UniqueName::as_str);
            if sender != Some(owner) {
                if sender == Some("org.freedesktop.DBus") && header.message_type() == zbus::message::Type::Error {
                    return Ok(FirmwareReply::Uncertain("No reply from the authorized power service.".into()));
                }
                continue;
            }
            match header.message_type() {
                zbus::message::Type::MethodReturn => return Ok(FirmwareReply::Accepted),
                zbus::message::Type::Error => {
                    let name = header.error_name().map_or("", |name| name.as_str());
                    let detail = msg.body().deserialize::<String>().unwrap_or_default();
                    let reason = if detail.is_empty() { name.to_owned() } else { format!("{name}: {detail}") };
                    // An unknown or generic Failed response is not proof that reboot did not start.
                    return Ok(match name {
                        "org.freedesktop.DBus.Error.AccessDenied"
                        | "org.freedesktop.DBus.Error.InvalidArgs"
                        | "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired" => {
                            FirmwareReply::Refused(reason)
                        }
                        _ => FirmwareReply::Uncertain(reason),
                    });
                }
                _ => {}
            }
        }
        Ok(FirmwareReply::Uncertain("The system bus closed before the reboot reply.".into()))
    })
    .await
    .unwrap_or_else(|_| Ok(FirmwareReply::Uncertain("The reboot reply timed out.".into())))
}

async fn no_shutdown_pending(conn: &Connection, owner: &str) -> Result<bool> {
    // Read both together: PreparingForShutdown does not cover a scheduled, future shutdown.
    let reply = conn
        .call_method(Some(owner), LOGIN1_PATH, Some("org.freedesktop.DBus.Properties"), "GetAll", &(MANAGER,))
        .await
        .map_err(|e| failed("read shutdown state", e))?;
    let mut props: HashMap<String, OwnedVariant> =
        reply.body().deserialize().map_err(|e| failed("read shutdown state", e))?;
    let preparing = props.remove("PreparingForShutdown").and_then(|value| bool::try_from(value).ok());
    let scheduled = props.remove("ScheduledShutdown").and_then(|value| <(String, u64)>::try_from(value).ok());
    Ok(preparing == Some(false) && scheduled.is_some_and(|(action, _)| action.is_empty()))
}

/// Authorizes reboot (including current inhibitors and other sessions) and editing the firmware flag.
async fn authorize_firmware(conn: &Connection, header: &Header<'_>, interactive: bool) -> Result<(u32, Vec<String>)> {
    let available: String = manager(conn, "CanRebootToFirmwareSetup", &()).await?;
    if available != "yes" {
        return Err(Error::Failed("Firmware setup is not available on this system.".into()));
    }
    polkit::check_with_dismissal(conn, header, FIRMWARE_ACTION, interactive).await?;
    let (uid, _, approved) = authorize_power_plan(conn, header, PowerAction::Reboot, interactive, false, true).await?;
    Ok((uid, approved))
}

async fn reboot_to_firmware(conn: &Connection, header: &Header<'_>, interactive: bool) -> Result<()> {
    // Authorize before changing anything. The same scoped authorization covers restoring a flag this call set.
    let bus = zbus::fdo::DBusProxy::new(conn).await?;
    let name = zbus::names::BusName::from_static_str(LOGIN1).map_err(|e| failed("firmware setup", e))?;
    let owner = bus.get_name_owner(name.clone()).await?;
    let (uid, approved) = authorize_firmware(conn, header, interactive).await?;
    // Never hold this lock during a human prompt or queue an already-authorized flag change behind one.
    let _serial =
        FIRMWARE_CHANGE.try_lock().map_err(|_| Error::Failed("A firmware boot request is in progress.".into()))?;
    if !bus.get_name_owner(name.clone()).await.is_ok_and(|active| active == owner) {
        return Err(Error::Failed("The system power service changed. Try again.".into()));
    }
    // Pin the owner for all operations after authorization. A new logind must never receive a rollback.
    let destination = owner.as_str();
    if !no_shutdown_pending(conn, destination).await? {
        return Err(Error::Failed("A shutdown is already pending or could not be ruled out.".into()));
    }
    // Inhibitors or other sessions may have changed since the last interactive check.
    // Fail closed rather than ask for another right while holding the owner's flag lock.
    let (checks, flags) = power_plan_for(conn, uid, PowerAction::Reboot, false).await?.map_err(Error::AccessDenied)?;
    if checks.iter().any(|check| !approved.contains(check)) {
        return Err(Error::AccessDenied("Reboot conditions changed after authorization.".into()));
    }
    let was_armed = logind_bool(conn, destination, "RebootToFirmwareSetup").await?;
    if !bus.get_name_owner(name.clone()).await.is_ok_and(|active| active == owner) {
        return Err(Error::Failed("The system power service changed. No reboot was requested.".into()));
    }
    if !was_armed {
        set_firmware_flag(conn, destination, true).await.map_err(|e| {
            Error::Failed(format!("Could not confirm the firmware setup flag. Reboot was not requested. {e}"))
        })?;
    }
    let reply = firmware_reboot_reply(conn, destination, flags)
        .await
        .unwrap_or_else(|e| FirmwareReply::Uncertain(e.to_string()));
    match reply {
        FirmwareReply::Accepted => Ok(()),
        FirmwareReply::Refused(e) => {
            if !was_armed {
                // An unrelated client may have started a shutdown directly via login1. Do not change
                // its pending boot target or treat an unreadable status as proof of no shutdown.
                let idle = matches!(no_shutdown_pending(conn, destination).await, Ok(true));
                let armed = logind_bool(conn, destination, "RebootToFirmwareSetup").await;
                if !idle || armed.is_err() || !bus.get_name_owner(name).await.is_ok_and(|active| active == owner) {
                    return Err(Error::Failed(format!(
                        "Reboot was refused but shutdown state is not clear. Firmware setup may still be enabled. {e}"
                    )));
                }
                if matches!(armed, Ok(true)) {
                    set_firmware_flag(conn, destination, false).await.map_err(|restore| {
                        Error::Failed(format!(
                            "Reboot was refused and firmware setup could not be cleared. The next restart may enter firmware setup. {restore}"
                        ))
                    })?;
                }
            }
            Err(failed("reboot to firmware setup", e))
        }
        FirmwareReply::Uncertain(e) => Err(Error::Failed(format!(
            "Could not confirm whether reboot was accepted. Firmware setup may still be enabled for the next restart. {e}"
        ))),
    }
}

// zbus 6.2.1's standard error wrapper uses a generic wire name for wrapped custom errors.
// Keep cancellation typed on Power, while forwarding every ordinary FDO error unchanged.
#[derive(Debug)]
pub(super) struct PowerReplyError(Error);

impl PowerReplyError {
    fn reply_error(&self) -> &dyn DBusError {
        match &self.0 {
            Error::ZBus(zbus::Error::DBus(error)) => error.as_ref(),
            error => error,
        }
    }
}

impl From<Error> for PowerReplyError {
    fn from(error: Error) -> Self {
        Self(error)
    }
}

impl std::fmt::Display for PowerReplyError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        std::fmt::Display::fmt(&self.0, f)
    }
}

impl std::error::Error for PowerReplyError {}

impl DBusError for PowerReplyError {
    fn create_reply(&self, call: &Header<'_>) -> zbus::Result<zbus::Message> {
        self.reply_error().create_reply(call)
    }

    fn name(&self) -> zbus::names::ErrorName<'_> {
        self.reply_error().name()
    }

    fn description(&self) -> Option<&str> {
        self.reply_error().description()
    }
}

pub(crate) async fn manager_property<R>(conn: &Connection, name: &str) -> Result<R>
where
    R: TryFrom<OwnedVariant>,
    R::Error: Display,
{
    property(conn, LOGIN1_PATH, MANAGER, name).await
}

async fn scheduled_shutdown(conn: &Connection) -> Result<String> {
    let (action, _): (String, u64) = property(conn, LOGIN1_PATH, MANAGER, "ScheduledShutdown").await?;
    Ok(action)
}

#[zbus::proxy(
    interface = "org.freedesktop.login1.Manager",
    default_service = "org.freedesktop.login1",
    default_path = "/org/freedesktop/login1"
)]
trait Login1 {
    #[zbus(signal)]
    fn prepare_for_sleep(&self, start: bool) -> zbus::Result<()>;
}

/// Relays logind's `PrepareForSleep` and the names of changed mirrored properties until the connection closes.
/// Also owns System1's logind sleep delay: `holds` carries `HoldSleep`, `SleepReady` and holder exits.
pub async fn run(conn: Connection, mut holds: mpsc::UnboundedReceiver<Event>, state: std::path::PathBuf) {
    if let Err(e) = relay(&conn, &mut holds, &state).await {
        log::warn!("login: logind signal relay stopped: {e}");
    }
}

/// One sleep, from logind's `PrepareForSleep(true)` to its `false`.
struct Asleep {
    /// seat0's active session when the sleep began.
    session: Option<String>,
    stuck: mpsc::UnboundedReceiver<crate::sleep_stall::StuckSleep>,
    watch: tokio::task::JoinHandle<()>,
}

impl Asleep {
    fn begin(conn: &Connection, state: &Path) -> Self {
        let (sender, stuck) = mpsc::unbounded_channel();
        let watch = tokio::spawn(crate::sleep_stall::watch(conn.clone(), state.to_owned(), sender));
        Self { session: None, stuck, watch }
    }
}

impl Drop for Asleep {
    fn drop(&mut self) {
        self.watch.abort();
    }
}

/// Waits until the current sleep is stuck, and names the session to give back; None once nothing more can come.
async fn stuck_sleep(asleep: &mut Option<Asleep>) -> Option<(crate::sleep_stall::StuckSleep, Option<String>)> {
    let asleep = asleep.as_mut()?;
    Some((asleep.stuck.recv().await?, asleep.session.clone()))
}

/// systemd-sleep freezes every user session and thaws them only when the kernel's whole wake is over.
async fn thaw_sessions(conn: &Connection) {
    if !crate::sleep_cooldown::frozen(Path::new(crate::sleep_cooldown::USER_SESSIONS)) {
        return;
    }
    match tokio::time::timeout(std::time::Duration::from_secs(2), crate::units::thaw(conn, "user.slice")).await {
        Ok(Ok(())) => log::info!("login: user sessions run again"),
        Ok(Err(e)) => log::error!("login: user sessions stay frozen: {e}"),
        Err(_) => log::error!("login: user sessions stay frozen: systemd does not answer"),
    }
}

/// Takes the VT back for `session`: the kernel keeps its own console in front until every driver has resumed, but
/// still switches on request. logind can hang in the same driver, so its answer has a limit.
async fn activate_session(conn: &Connection, session: &str) {
    let body = (session,);
    let activated = call(conn, LOGIN1_PATH, MANAGER, "ActivateSession", &body);
    match tokio::time::timeout(std::time::Duration::from_secs(2), activated).await {
        Ok(Ok(_)) => {}
        Ok(Err(e)) => log::warn!("login: session {session} not activated: {e}"),
        Err(_) => log::warn!("login: session {session} not activated: logind does not answer"),
    }
}

/// Whether logind is in a sleep now.
pub async fn preparing_for_sleep(conn: &Connection) -> Result<bool> {
    property(conn, LOGIN1_PATH, MANAGER, "PreparingForSleep").await
}

async fn relay(conn: &Connection, holds: &mut mpsc::UnboundedReceiver<Event>, state: &Path) -> zbus::Result<()> {
    // Proxies of a well-known name take signals only from its current owner, so no other peer can fake one.
    let login1 = Login1Proxy::builder(conn).cache_properties(CacheProperties::No).build().await?;
    let props = zbus::fdo::PropertiesProxy::builder(conn)
        .destination(LOGIN1)
        .path(LOGIN1_PATH)
        .cache_properties(CacheProperties::No)
        .build()
        .await?;
    let mut sleep = login1.receive_prepare_for_sleep().await?;
    let mut changes = props.receive_properties_changed().await?;
    let iface: InterfaceRef<Login> = conn.object_server().interface(PATH).await?;
    let emitter = iface.signal_emitter();
    let dbus = zbus::fdo::DBusProxy::new(conn).await?;
    let mut logind_owner = dbus.receive_name_owner_changed_with_args(&[(0, LOGIN1)]).await?;
    let mut delay = sleep::Delay::new(conn).await;
    let mut asleep: Option<Asleep> = None;
    loop {
        let deadline = delay.deadline();
        // One bad signal must not end the relay: the shell would miss every later PrepareForSleep.
        let sent = tokio::select! {
            Some(signal) = sleep.next() => match signal.args() {
                Ok(args) => {
                    let start = *args.start();
                    asleep = start.then(|| Asleep::begin(conn, state));
                    if start {
                        sleep::note_replaced_kernel();
                        delay.apply(conn, Event::Prepare).await;
                    }
                    // On resume, relay first: taking logind's delay again is a round trip the holders need not wait
                    // for, and a daemon that dies during it would otherwise never relay the end of the sleep.
                    let sent = Login::prepare_for_sleep(emitter, start).await;
                    if let Some(asleep) = &mut asleep {
                        crate::sleep_report::begin(state).await;
                        asleep.session = active_session(conn).await;
                    } else {
                        delay.apply(conn, Event::Resume).await;
                        crate::sleep_report::end(state).await;
                        crate::sleep_report::clear(conn).await;
                        tokio::spawn(record_sleep(conn.clone()));
                        // A session that freezes now ends in a power cut, which loses what the journal has not synced.
                        tokio::spawn(crate::sleep_stall::sync_journal());
                    }
                    sent
                }
                Err(e) => Err(e),
            },
            Some(event) = holds.recv() => {
                delay.apply(conn, event).await;
                Ok(())
            }
            Some((crate::sleep_stall::StuckSleep, session)) = stuck_sleep(&mut asleep) => {
                log::error!("login: the sleep hangs in a driver or a sleep hook; giving the session back");
                thaw_sessions(conn).await;
                if let Some(id) = session {
                    activate_session(conn, &id).await;
                }
                Login::prepare_for_sleep(emitter, false).await
            }
            () = tokio::time::sleep_until(deadline.unwrap_or_else(tokio::time::Instant::now)), if deadline.is_some() => {
                delay.apply(conn, Event::Budget).await;
                Ok(())
            }
            Some(signal) = logind_owner.next() => {
                // A new logind has no sleep in progress and none of the old one's inhibitors.
                if signal.args().is_ok_and(|args| args.new_owner().is_some()) {
                    asleep = None;
                    delay.apply(conn, Event::Resume).await;
                    crate::sleep_report::end(state).await;
                }
                Ok(())
            }
            Some(signal) = changes.next() => match signal.args() {
                Ok(args) if args.interface_name().as_str() == MANAGER => {
                    let names: Vec<&str> = MIRRORED
                        .into_iter()
                        .filter(|name| {
                            args.changed_properties().contains_key(name) || args.invalidated_properties().contains(name)
                        })
                        .collect();
                    if names.is_empty() { Ok(()) } else { Login::manager_properties_changed(emitter, names).await }
                }
                Ok(_) => Ok(()),
                Err(e) => Err(e),
            },
            else => return Ok(()),
        };
        if let Err(e) = sent {
            log::warn!("login: logind signal not relayed: {e}");
        }
    }
}

pub struct Login {
    pub sleep: mpsc::UnboundedSender<Event>,
    pub wakes: crate::wake::Wakes,
}

impl Login {
    fn send(&self, event: Event) -> Result<()> {
        self.sleep.send(event).map_err(|_| Error::Failed("sleep relay stopped".into()))
    }
}

/// Opens or creates `dir/user` and gives it to `uid` with mode 0660, as `pam_faillock`'s root side does, so the user's
/// own PAM stack (the lock screen) can count failures: it cannot create the file in root's directory. Refuses a symlink.
fn create_tally(dir: &Path, user: &str, uid: u32) -> std::io::Result<()> {
    if user.is_empty() || user.contains('/') || user.starts_with('.') {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, format!("bad user name {user:?}")));
    }
    let file = fs::OpenOptions::new()
        .write(true)
        .create(true)
        .mode(0o660)
        .custom_flags(rustix::fs::OFlags::NOFOLLOW.bits().cast_signed())
        .open(dir.join(user))?;
    // Without CAP_FOWNER only the owner may chmod: set the mode while the file is ours, before it goes to the user.
    let owner = file.metadata()?.uid();
    if owner == rustix::process::geteuid().as_raw() {
        file.set_permissions(fs::Permissions::from_mode(0o660))?;
    }
    if owner != uid {
        std::os::unix::fs::fchown(&file, Some(uid), None)?;
    }
    Ok(())
}

fn sender(header: &Header<'_>) -> Result<String> {
    Ok(header.sender().ok_or_else(|| Error::Failed("call without sender".into()))?.to_string())
}

#[interface(name = "org.andromeda.System1.Login")]
impl Login {
    /// What logind answers the caller for `action`: yes, challenge (a password), no, or na (not on this machine).
    /// Actions: reboot, power-off, suspend, hibernate, suspend-then-hibernate, reboot-to-firmware-setup.
    async fn can_power(
        &self,
        action: String,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<String> {
        if action == FIRMWARE {
            let root: String = manager(conn, "CanRebootToFirmwareSetup", &()).await?;
            if root != "yes" {
                return Ok(root);
            }
            // Power(FIRMWARE) also authorizes the whole reboot and honors block inhibitors.
            let uid = caller(conn, &header).await?.uid;
            let Ok((checks, _)) = power_plan_for(conn, uid, PowerAction::Reboot, false).await? else {
                return Ok("no".into());
            };
            let mut answers = vec![polkit::test(conn, &header, FIRMWARE_ACTION).await?];
            for check in &checks {
                answers.push(polkit::test(conn, &header, check).await?);
            }
            return Ok(can_answer(&answers).into());
        }
        let action = PowerAction::parse(&action)?;
        let root: String = manager(conn, action.can_method(), &()).await?;
        if root != "yes" {
            return Ok(root);
        }
        let uid = caller(conn, &header).await?.uid;
        let (checks, _) = power_plan_for(conn, uid, action, true).await?.map_err(Error::Failed)?;
        let mut answers = Vec::with_capacity(checks.len());
        for check in &checks {
            answers.push(polkit::test(conn, &header, check).await?);
        }
        Ok(can_answer(&answers).into())
    }

    /// Starts `action` (one of `CanPower`'s) after logind's polkit checks for the
    /// caller. `interactive` lets polkit ask for a password; `skip_inhibitors` overrides block inhibitors, the
    /// caller's own too, which needs the action's ignore-inhibit authorization. Delay inhibitors still apply.
    async fn power(
        &self,
        action: String,
        interactive: bool,
        skip_inhibitors: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> std::result::Result<(), PowerReplyError> {
        if action == FIRMWARE {
            if skip_inhibitors {
                return Err(Error::InvalidArgs("firmware reboot must honor inhibitors".into()).into());
            }
            return reboot_to_firmware(conn, &header, interactive).await.map_err(Into::into);
        }
        let action = PowerAction::parse(&action)?;
        if let Ok(who) = caller(conn, &header).await {
            let comm = tokio::fs::read_to_string(format!("/proc/{}/comm", who.pid)).await.unwrap_or_default();
            log::info!("login: {action:?} requested by pid {} ({}) uid {}", who.pid, comm.trim(), who.uid);
        }
        let (uid, flags) = authorize_power(conn, &header, action, interactive, skip_inhibitors).await?;
        call(conn, LOGIN1_PATH, MANAGER, action.method(), &(flags,)).await?;
        log::info!("login: {} for uid {uid}", action.method());
        Ok(())
    }

    /// Makes the polkit checks that `Power` makes for `action` (without skipping inhibitors) and starts nothing, so a
    /// caller can ask for the password before it runs its own work ahead of `Power`. A dismissed prompt answers
    /// `org.andromeda.System1.Error.AuthorizationCancelled`. Polkit may retain the approval for the later `Power`.
    #[zbus(name = "AuthorizePower")]
    async fn authorize_ahead(
        &self,
        action: String,
        interactive: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> std::result::Result<(), PowerReplyError> {
        if action == FIRMWARE {
            authorize_firmware(conn, &header, interactive).await?;
        } else {
            authorize_power_plan(conn, &header, PowerAction::parse(&action)?, interactive, false, true).await?;
        }
        Ok(())
    }

    /// Schedules logind's `action` (poweroff or reboot) at `usec`, `CLOCK_REALTIME` microseconds, after the same polkit
    /// checks as `Power` without skipping inhibitors.
    async fn schedule_shutdown(
        &self,
        action: String,
        usec: u64,
        interactive: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        authorize_power(conn, &header, schedulable(&action)?, interactive, false).await?;
        call(conn, LOGIN1_PATH, MANAGER, "ScheduleShutdown", &(&action, usec)).await?;
        Ok(())
    }

    /// Cancels the scheduled shutdown; false when none was scheduled. logind records uid 0 as the owner of a shutdown
    /// that System1 scheduled, so every caller needs the polkit action that logind asks of a non-owner.
    async fn cancel_scheduled_shutdown(
        &self,
        interactive: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<bool> {
        let action = scheduled_shutdown(conn).await?;
        if action.is_empty() {
            return Ok(false);
        }
        let check =
            cancel_action(&action).ok_or_else(|| Error::AccessDenied(format!("cannot cancel scheduled {action:?}")))?;
        polkit::check_with(conn, &header, check, interactive).await?;
        // A different shutdown scheduled during the polkit dialog was not authorized.
        if scheduled_shutdown(conn).await? != action {
            return Err(Error::AccessDenied("the scheduled shutdown changed".into()));
        }
        manager(conn, "CancelScheduledShutdown", &()).await
    }

    /// logind's `PrepareForSleep`: true before suspend or hibernate, false after resume or an aborted sleep.
    #[zbus(signal)]
    async fn prepare_for_sleep(emitter: &SignalEmitter<'_>, start: bool) -> zbus::Result<()>;

    /// The names of mirrored logind properties that changed. Read the values with `ManagerProperties`: any peer can
    /// send this signal straight to a reader. logind changes the Handle* settings on a reload without a signal.
    #[zbus(signal)]
    async fn manager_properties_changed(emitter: &SignalEmitter<'_>, names: Vec<&str>) -> zbus::Result<()>;

    /// logind's Manager properties that the shell reads, read live: `BlockInhibited`, `HandleLidSwitch`,
    /// `HandleLidSwitchDocked`, `HandleLidSwitchExternalPower`, `HandlePowerKey`, `PreparingForShutdown`,
    /// `PreparingForSleep` and `ScheduledShutdown`.
    async fn manager_properties(&self, #[zbus(connection)] conn: &Connection) -> Result<HashMap<String, OwnedVariant>> {
        let reply = call(conn, LOGIN1_PATH, "org.freedesktop.DBus.Properties", "GetAll", &(MANAGER,)).await?;
        let mut all: HashMap<String, OwnedVariant> = reply.body().deserialize().map_err(|e| failed("GetAll", e))?;
        all.retain(|name, _| MIRRORED.contains(&name.as_str()));
        Ok(all)
    }

    /// Sets or clears the request to boot into the firmware setup; needs logind's set-reboot-to-firmware-setup.
    async fn set_reboot_to_firmware_setup(
        &self,
        enable: bool,
        interactive: bool,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        polkit::check_with(conn, &header, FIRMWARE_ACTION, interactive).await?;
        let _serial =
            FIRMWARE_CHANGE.try_lock().map_err(|_| Error::Failed("A firmware boot request is in progress.".into()))?;
        call(conn, LOGIN1_PATH, MANAGER, "SetRebootToFirmwareSetup", &(enable,)).await?;
        Ok(())
    }

    /// Makes each sleep wait after `PrepareForSleep(true)` until the caller calls `SleepReady`, leaves the bus, or
    /// the returned budget (microseconds) ends. For session compositors: they lock the session first.
    async fn hold_sleep(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<u64> {
        polkit::check_with(conn, &header, "org.freedesktop.login1.inhibit-delay-sleep", false).await?;
        let name = sender(&header)?;
        self.send(Event::Hold(name.clone()))?;
        let (conn_, holds) = (conn.clone(), self.sleep.clone());
        tokio::spawn(async move {
            match crate::bus::vanished(&conn_, &name).await {
                Ok(()) => drop(holds.send(Event::Gone(name))),
                Err(e) => log::warn!("login: sleep holder {name} not watched: {e}"),
            }
        });
        Ok(u64::try_from(sleep::budget(conn).await.as_micros()).unwrap_or(u64::MAX))
    }

    /// The caller, a `HoldSleep` holder, is ready for the sleep that `PrepareForSleep(true)` announced.
    #[allow(clippy::needless_pass_by_value)] // zbus hands the header by value
    fn sleep_ready(&self, #[zbus(header)] header: Header<'_>) -> Result<()> {
        self.send(Event::Ready(sender(&header)?))
    }

    /// Wakes the computer from sleep at `usec`, `CLOCK_REALTIME` microseconds, for the caller's next alarm. It takes
    /// the place of the caller's earlier time, 0 takes that back, and leaving the bus does too. `NotSupported` when no
    /// clock of this computer can wake it. It does not turn on a computer that is off.
    async fn wake_at(
        &self,
        usec: u64,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        polkit::check_with(conn, &header, "org.andromeda.system.wake", false).await?;
        self.wakes.set(conn, sender(&header)?, usec)
    }

    /// Takes a logind shutdown or sleep inhibitor after logind's polkit check for each kind in `what`
    /// (colon-separated). The inhibitor lasts while the caller keeps the returned fd open.
    async fn inhibit(
        &self,
        what: String,
        who: String,
        why: String,
        mode: String,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<OwnedFd> {
        for kind in what.split(':') {
            let action = inhibit_action(kind, &mode)
                .ok_or_else(|| Error::InvalidArgs(format!("inhibitor kind {kind:?} is not available here")))?;
            polkit::check_with(conn, &header, &action, false).await?;
        }
        manager(conn, "Inhibit", &(&what, &who, &why, &mode)).await
    }

    /// logind's inhibitors: (what, who, why, mode, uid, pid).
    async fn list_inhibitors(&self, #[zbus(connection)] conn: &Connection) -> Result<Vec<Inhibitor>> {
        manager(conn, "ListInhibitors", &()).await
    }

    /// Creates the caller's `pam_faillock` tally file, so wrong lock-screen passwords count toward faillock's lockout
    /// also in a session that started without a password (autologin).
    async fn create_faillock_tally(
        &self,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        let uid = caller(conn, &header).await?.uid;
        let user: OwnedObjectPath = manager(conn, "GetUser", &(uid,)).await?;
        let name: String = property(conn, user.as_str(), USER, "Name").await?;
        create_tally(Path::new(FAILLOCK_DIR), &name, uid)
            .map_err(|e| Error::Failed(format!("faillock tally for {name}: {e}")))
    }

    /// logind's sessions: (id, uid, user, seat, path).
    async fn list_sessions(&self, #[zbus(connection)] conn: &Connection) -> Result<Vec<SessionRow>> {
        manager(conn, "ListSessions", &()).await
    }

    /// Sets a backlight or LED (logind's `Session.SetBrightness`) for `session`, which must be the caller's. An empty
    /// `session` means the session of the caller's process, else its user's display session.
    async fn set_brightness(
        &self,
        session: String,
        subsystem: String,
        name: String,
        value: u32,
        #[zbus(header)] header: Header<'_>,
        #[zbus(connection)] conn: &Connection,
    ) -> Result<()> {
        let caller = caller(conn, &header).await?;
        let uid = caller.uid;
        let path = session_path(conn, &session, &caller).await?;
        let (owner, _): (u32, OwnedObjectPath) = property(conn, path.as_str(), SESSION, "User").await?;
        if owner != uid {
            return Err(Error::AccessDenied(format!("session {} is not of uid {uid}", path.as_str())));
        }
        call(conn, path.as_str(), SESSION, "SetBrightness", &(&subsystem, &name, value)).await?;
        Ok(())
    }
}

/// The id of seat0's active session.
async fn active_session(conn: &Connection) -> Option<String> {
    let seat = "/org/freedesktop/login1/seat/seat0";
    match property::<(String, OwnedObjectPath)>(conn, seat, "org.freedesktop.login1.Seat", "ActiveSession").await {
        Ok((id, _)) => Some(id).filter(|id| !id.is_empty()),
        Err(e) => {
            log::warn!("login: seat0's active session: {e}");
            None
        }
    }
}

/// Publishes the sleep that just ended as `Power.LastSleep`.
async fn record_sleep(conn: Connection) {
    let taken = tokio::task::spawn_blocking(|| crate::sleep_stats::take(&crate::sleep_stats::phases_path())).await;
    let Ok(Some(r)) = taken else { return };
    log::info!("{}", crate::sleep_stats::describe(&r));
    let value = (crate::policy::now_ms() / 1000, r.hw_sleep_pct.unwrap_or(f64::NAN));
    if let Err(e) = crate::power::update(&conn, |d| d.last_sleep = value).await {
        log::warn!("LastSleep: {e}");
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!("andromeda-tally-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir(&dir).unwrap();
        dir
    }

    #[test]
    fn tally_is_created_writable_by_its_group() {
        let dir = scratch("new");
        let uid = fs::metadata(&dir).unwrap().uid();
        create_tally(&dir, "alice", uid).unwrap();
        let meta = fs::metadata(dir.join("alice")).unwrap();
        assert_eq!((meta.mode() & 0o777, meta.len()), (0o660, 0));
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn tally_repairs_an_existing_file_and_refuses_a_symlink() {
        let dir = scratch("existing");
        let uid = fs::metadata(&dir).unwrap().uid();
        fs::write(dir.join("alice"), b"records").unwrap();
        fs::set_permissions(dir.join("alice"), fs::Permissions::from_mode(0o600)).unwrap();
        std::os::unix::fs::symlink(dir.join("target"), dir.join("bob")).unwrap();
        create_tally(&dir, "alice", uid).unwrap();
        let meta = fs::metadata(dir.join("alice")).unwrap();
        assert_eq!((meta.mode() & 0o777, fs::read(dir.join("alice")).unwrap()), (0o660, b"records".to_vec()));
        assert!(create_tally(&dir, "bob", uid).is_err());
        assert!(!dir.join("target").exists());
        assert!(create_tally(&dir, "../alice", uid).is_err());
        fs::remove_dir_all(&dir).unwrap();
    }

    fn inhibitor(what: &str, mode: &str, uid: u32) -> Inhibitor {
        (what.into(), "app".into(), "why".into(), mode.into(), uid, 1)
    }

    #[test]
    fn block_inhibitors_stop_their_owner_and_weak_ones_do_not() {
        let own = [inhibitor("shutdown:sleep", "block", 1000)];
        assert_eq!(block(&own, "shutdown", 1000), Block::Strong);
        assert_eq!(block(&own, "shutdown", 1001), Block::Strong);
        assert_eq!(block(&[inhibitor("sleep", "block-weak", 1000)], "sleep", 1000), Block::None);
        assert_eq!(block(&[inhibitor("idle:sleep", "block-weak", 0)], "sleep", 1000), Block::Weak);
        assert_eq!(block(&[inhibitor("sleep", "delay", 0)], "sleep", 1000), Block::None);
        assert_eq!(block(&[inhibitor("sleep", "block", 0)], "shutdown", 1000), Block::None);
        let both = [inhibitor("sleep", "block-weak", 0), inhibitor("sleep", "block", 0)];
        assert_eq!(block(&both, "sleep", 1000), Block::Strong);
    }

    #[test]
    fn blocked_action_without_skip_is_refused() {
        assert!(power_plan(PowerAction::Reboot, false, Block::Strong, false).is_err());
    }

    #[test]
    fn power_checks_follow_logind() {
        let checks = |a, others, block| power_plan(a, others, block, true).map(|p| p.0).unwrap_or_default();
        assert_eq!(checks(PowerAction::PowerOff, false, Block::None), ["org.freedesktop.login1.power-off"]);
        assert_eq!(checks(PowerAction::Reboot, false, Block::Strong), ["org.freedesktop.login1.reboot-ignore-inhibit"]);
        assert_eq!(
            checks(PowerAction::Suspend, true, Block::Weak),
            ["org.freedesktop.login1.suspend-multiple-sessions", "org.freedesktop.login1.suspend-ignore-inhibit"]
        );
        assert_eq!(checks(PowerAction::SuspendThenHibernate, false, Block::None), ["org.freedesktop.login1.hibernate"]);
    }

    #[test]
    fn logind_skips_inhibitors_only_on_an_authorized_request() {
        let flags = |block, skip| power_plan(PowerAction::Reboot, false, block, skip).map(|p| p.1);
        assert_eq!(flags(Block::None, true), Ok(ROOT_CHECK_INHIBITORS));
        assert_eq!(flags(Block::None, false), Ok(ROOT_CHECK_INHIBITORS));
        assert_eq!(flags(Block::Weak, false), Ok(0));
        assert_eq!(flags(Block::Weak, true), Ok(SKIP_INHIBITORS));
        assert_eq!(flags(Block::Strong, true), Ok(SKIP_INHIBITORS));
    }

    #[test]
    fn any_denied_check_answers_no() {
        assert_eq!(can_answer(&[Auth::Yes, Auth::Challenge]), "challenge");
        assert_eq!(can_answer(&[Auth::Challenge, Auth::No]), "no");
        assert_eq!(can_answer(&[Auth::Yes]), "yes");
    }

    #[test]
    fn inhibitors_need_logind_actions() {
        assert_eq!(inhibit_action("sleep", "delay").as_deref(), Some("org.freedesktop.login1.inhibit-delay-sleep"));
        assert_eq!(
            inhibit_action("shutdown", "block-weak").as_deref(),
            Some("org.freedesktop.login1.inhibit-block-shutdown")
        );
        assert_eq!(inhibit_action("handle-power-key", "block"), None);
        assert_eq!(inhibit_action("idle", "block"), None);
        assert_eq!(inhibit_action("everything", "block"), None);
    }

    #[test]
    fn cancelling_needs_the_scheduled_actions_polkit_action() {
        assert_eq!(cancel_action("poweroff"), Some("org.freedesktop.login1.power-off"));
        assert_eq!(cancel_action("dry-reboot"), Some("org.freedesktop.login1.reboot"));
        assert_eq!(cancel_action("kexec"), Some("org.freedesktop.login1.reboot"));
        assert_eq!(cancel_action("halt"), Some("org.freedesktop.login1.halt"));
        assert_eq!(cancel_action("something-new"), None);
        assert!(schedulable("halt").is_err());
        assert_eq!(schedulable("poweroff").ok(), Some(PowerAction::PowerOff));
    }

    #[test]
    fn user_managers_are_no_logins() {
        assert!(!counts_as_login("manager"));
        assert!(!counts_as_login("manager-early"));
        assert!(counts_as_login("user"));
        assert!(counts_as_login("greeter"));
    }
}
