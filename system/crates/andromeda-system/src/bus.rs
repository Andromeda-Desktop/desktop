//! Helpers to follow a backend service: its properties as a map, and its owner coming and going.

use std::collections::HashMap;
use std::time::Duration;

use andromeda_rt::backoff::Backoff;
use anyhow::{Context, Result};
use futures_util::{Stream, StreamExt};
use tokio::sync::mpsc;
use zbus::fdo::{DBusProxy, PropertiesProxy};
use zbus::names::{BusName, InterfaceName};
use zbus::{Connection, OwnedVariant};

/// Dropping a Tokio handle detaches its task; the last explicit release must cancel it instead.
pub struct OwnerWatch(tokio::task::JoinHandle<()>);

impl OwnerWatch {
    pub fn spawn(task: impl Future<Output = ()> + Send + 'static) -> Self {
        Self(tokio::spawn(task))
    }
}

impl Drop for OwnerWatch {
    fn drop(&mut self) {
        self.0.abort();
    }
}

pub type Props = HashMap<String, OwnedVariant>;

pub fn get<T: TryFrom<OwnedVariant>>(props: &Props, key: &str) -> Option<T> {
    props.get(key).and_then(|v| v.try_clone().ok()).and_then(|v| T::try_from(v).ok())
}

/// The properties of one interface of a remote object, kept current from `PropertiesChanged`.
pub struct Remote {
    proxy: PropertiesProxy<'static>,
    interface: InterfaceName<'static>,
    changes: mpsc::UnboundedReceiver<zbus::fdo::PropertiesChanged>,
    pub props: Props,
}

impl Remote {
    /// Subscribes before the first `GetAll`, so no change is lost between the two. The call activates the service.
    pub async fn new(conn: &Connection, service: &'static str, path: String, interface: &'static str) -> Result<Self> {
        let proxy = PropertiesProxy::builder(conn).destination(service).path(path).build().await?;
        let changes = drain(proxy.receive_properties_changed().await?);
        let interface = InterfaceName::from_static_str(interface)?;
        let props = proxy.get_all(interface.clone()).await.with_context(|| format!("{service}: GetAll"))?;
        Ok(Self { proxy, interface, changes, props })
    }

    /// Waits for the next change of this interface and merges it. `None` when the stream ends.
    pub async fn next(&mut self) -> Option<Result<()>> {
        loop {
            let signal = self.changes.recv().await?;
            let Ok(args) = signal.args() else { continue };
            if args.interface_name() != &self.interface {
                continue;
            }
            for (key, value) in args.changed_properties() {
                match OwnedVariant::try_from(value) {
                    Ok(v) => {
                        self.props.insert((*key).to_owned(), v);
                    }
                    Err(e) => return Some(Err(e.into())),
                }
            }
            for key in args.invalidated_properties().iter() {
                match self.proxy.get(self.interface.clone(), key).await {
                    Ok(v) => {
                        self.props.insert((*key).to_owned(), v);
                    }
                    Err(e) => return Some(Err(e.into())),
                }
            }
            return Some(Ok(()));
        }
    }
}

/// Reads `stream` in its own task until the receiver drops. zbus stops reading the bus while any stream's queue is
/// full, so a stream whose owner awaits D-Bus replies between reads would block those replies forever.
pub fn drain<T: Send + 'static>(
    mut stream: impl Stream<Item = T> + Send + Unpin + 'static,
) -> mpsc::UnboundedReceiver<T> {
    let (tx, rx) = mpsc::unbounded_channel();
    tokio::spawn(async move {
        loop {
            tokio::select! {
                () = tx.closed() => return,
                item = stream.next() => {
                    let Some(item) = item else { return };
                    if tx.send(item).is_err() {
                        return;
                    }
                }
            }
        }
    });
    rx
}

/// Follows one backend service for the life of the daemon: `follow` runs while the service is up and returns when it
/// stops or fails; then `lost` clears the area's state, the area is marked unavailable with the reason, and the loop
/// waits for the service to start again (a restart or a later install). After a failure while the service still runs,
/// it tries again later: a pause that grows, so a broken backend cannot spin this loop.
pub async fn supervise<F, FF, L, LF>(conn: &Connection, service: &'static str, area: &str, mut follow: F, mut lost: L)
where
    F: FnMut() -> FF,
    FF: Future<Output = Result<()>>,
    L: FnMut() -> LF,
    LF: Future<Output = zbus::Result<()>>,
{
    let mut retry = Backoff::new(Duration::from_secs(1), Duration::from_secs(5 * 60));
    loop {
        let result = follow().await;
        let stopped = result.is_ok();
        let reason = match result {
            Ok(()) => format!("{service} stopped"),
            Err(e) => format!("{service}: {e:#}"),
        };
        log::info!("{area}: {reason}");
        if let Err(e) = lost().await.and(crate::manager::set_area(conn, area, false, &reason).await) {
            log::warn!("{area}: publishing the loss failed: {e}");
        }
        let again = async {
            if stopped {
                // It may be back already, so nothing may wait for it to go.
                retry.reset();
            } else {
                tokio::select! {
                    gone = vanished(conn, service) => gone?,
                    () = tokio::time::sleep(retry.next_delay()) => return Ok(()),
                }
            }
            appeared(conn, service).await
        };
        if let Err(e) = again.await {
            log::warn!("{area}: waiting for {service} failed: {e}");
            return;
        }
    }
}

pub async fn has_owner(conn: &Connection, name: &str) -> Result<bool> {
    Ok(DBusProxy::new(conn).await?.name_has_owner(BusName::try_from(name)?).await?)
}

/// Resolves when `name` loses its owner.
pub async fn vanished(conn: &Connection, name: &str) -> Result<()> {
    let dbus = DBusProxy::new(conn).await?;
    let mut changes = dbus.receive_name_owner_changed_with_args(&[(0, name)]).await?;
    if !dbus.name_has_owner(BusName::try_from(name)?).await? {
        return Ok(());
    }
    while let Some(signal) = changes.next().await {
        if signal.args()?.new_owner().is_none() {
            return Ok(());
        }
    }
    Ok(())
}

/// Resolves when `name` gets an owner (a restart, or a later install).
pub async fn appeared(conn: &Connection, name: &str) -> Result<()> {
    let dbus = DBusProxy::new(conn).await?;
    let mut changes = dbus.receive_name_owner_changed_with_args(&[(0, name)]).await?;
    if dbus.name_has_owner(BusName::try_from(name)?).await? {
        return Ok(());
    }
    while let Some(signal) = changes.next().await {
        if signal.args()?.new_owner().is_some() {
            return Ok(());
        }
    }
    Ok(())
}

#[cfg(test)]
pub mod tests {
    use std::collections::HashMap;
    use std::io::{BufRead, BufReader};
    use std::process::{Child, Command, Stdio};

    use zbus::{Variant, connection, interface};

    use super::*;

    pub struct Bus(Child);

    impl Drop for Bus {
        fn drop(&mut self) {
            let _ = self.0.kill();
        }
    }

    pub fn private_bus() -> (Bus, String) {
        let mut child = Command::new("dbus-daemon")
            .args(["--session", "--nofork", "--print-address=1"])
            .stdout(Stdio::piped())
            .spawn()
            .expect("dbus-daemon");
        let mut address = String::new();
        BufReader::new(child.stdout.take().unwrap()).read_line(&mut address).unwrap();
        (Bus(child), address.trim().to_owned())
    }

    struct Backend(u32);

    #[interface(name = "test.Backend")]
    impl Backend {
        #[zbus(property)]
        fn value(&self) -> u32 {
            self.0
        }
    }

    // A signal flood larger than zbus's queue must not stall method replies while the Remote's owner is busy.
    #[tokio::test(flavor = "current_thread")]
    async fn unread_remote_changes_do_not_block_replies() {
        let (_bus, address) = private_bus();
        let backend = connection::Builder::address(address.as_str())
            .name("test.Backend")
            .serve_at("/test", Backend(0))
            .build()
            .await
            .unwrap();
        let client = connection::Builder::address(address.as_str()).build().await.unwrap();
        let _remote = Remote::new(&client, "test.Backend", "/test".to_owned(), "test.Backend").await.unwrap();

        let changed: HashMap<&str, Variant> = HashMap::from([("Value", Variant::from(1u32))]);
        for _ in 0..4 * client.max_queued().get() {
            backend
                .emit_signal(
                    None::<()>,
                    "/test",
                    "org.freedesktop.DBus.Properties",
                    "PropertiesChanged",
                    &("test.Backend", &changed, Vec::<&str>::new()),
                )
                .await
                .unwrap();
        }

        let reply = tokio::time::timeout(Duration::from_secs(5), DBusProxy::new(&client).await.unwrap().get_id()).await;
        assert!(reply.is_ok(), "method reply stalled behind unread signals");
    }

    // The service is back before the loss was handled, then it fails once while it runs: both times it is followed again.
    #[tokio::test]
    async fn a_service_that_runs_is_followed_again() {
        let (_bus, address) = private_bus();
        let start = || connection::Builder::address(address.as_str()).name("test.Backend").build();
        let service = std::cell::RefCell::new(Some(start().await.unwrap()));
        let client = connection::Builder::address(address.as_str())
            .serve_at(crate::manager::PATH, crate::manager::Manager::default())
            .build()
            .await
            .unwrap();
        let follows = std::cell::Cell::new(0);
        let (third, done) = tokio::sync::oneshot::channel();
        let third = std::cell::Cell::new(Some(third));
        let follow = async || {
            follows.set(follows.get() + 1);
            match follows.get() {
                1 => {
                    let gone = vanished(&client, "test.Backend");
                    let stop = async {
                        tokio::time::sleep(Duration::from_millis(50)).await;
                        let old = service.take().unwrap();
                        old.close().await.unwrap();
                    };
                    tokio::join!(gone, stop).0
                }
                2 => anyhow::bail!("no answer"),
                _ => {
                    third.take().unwrap().send(()).unwrap();
                    std::future::pending().await
                }
            }
        };
        let lost = async || {
            if service.borrow().is_none() {
                *service.borrow_mut() = Some(start().await.unwrap());
            }
            Ok(())
        };
        tokio::select! {
            () = supervise(&client, "test.Backend", "test", follow, lost) => panic!("gave up"),
            followed = tokio::time::timeout(Duration::from_secs(10), done) => followed.expect("not followed again").unwrap(),
        }
        assert_eq!(follows.get(), 3);
    }
}
