//! What the daemons ask about the network before they download anything on their own.

/// NetworkManager's Metered: 1 yes, 3 guessed yes. No NetworkManager: not metered.
pub async fn metered() -> bool {
    let Ok(system) = zbus::Connection::system().await else { return false };
    let Ok(proxy) = zbus::Proxy::new(
        &system,
        "org.freedesktop.NetworkManager",
        "/org/freedesktop/NetworkManager",
        "org.freedesktop.NetworkManager",
    )
    .await
    else {
        return false;
    };
    matches!(proxy.get_property::<u32>("Metered").await, Ok(1 | 3))
}
