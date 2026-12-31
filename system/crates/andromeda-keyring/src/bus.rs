//! Waiting for a service.

use futures_util::StreamExt as _;
use zbus::Connection;
use zbus::fdo::DBusProxy;

/// Returns when `name` has an owner. It starts none.
pub async fn owned(bus: &Connection, name: &str) -> zbus::Result<()> {
    let daemon = DBusProxy::new(bus).await?;
    let mut owners = daemon.receive_name_owner_changed_with_args(&[(0, name)]).await?;
    while !daemon.name_has_owner(name.try_into()?).await? {
        if owners.next().await.is_none() {
            return Err(zbus::Error::InputOutput(std::io::Error::other("the bus closed").into()));
        }
    }
    Ok(())
}
