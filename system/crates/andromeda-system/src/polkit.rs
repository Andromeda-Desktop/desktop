//! polkit checks for intents (docs/system-health.md §3.3); actions in system/data/org.andromeda.system.policy.

use std::collections::HashMap;
use std::sync::Arc;

use zbus::Connection;
use zbus::fdo::{Error, Result};
use zbus::message::Header;
use zbus::names::BusName;
use zbus_polkit::policykit1::{AuthorityProxy, AuthorizationResult, CheckAuthorizationFlags, Subject};

/// What polkit answers for a caller without asking it: logind's `Can*` words.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Auth {
    Yes,
    Challenge,
    No,
}

/// Test buses have no polkit. `ANDROMEDA_SYSTEM_TEST=1` skips the check, and only on a bus that
/// `DBUS_SYSTEM_BUS_ADDRESS` names (the systemd unit sets neither).
pub fn test_bus() -> bool {
    std::env::var_os("DBUS_SYSTEM_BUS_ADDRESS").is_some()
        && std::env::var("ANDROMEDA_SYSTEM_TEST").as_deref() == Ok("1")
}

/// A test bus skips the check unless a mock authority owns polkit's name there (`system/tests/mock_polkit.py`).
async fn skip(conn: &Connection) -> bool {
    if !test_bus() {
        return false;
    }
    let (Ok(dbus), Ok(name)) =
        (zbus::fdo::DBusProxy::new(conn).await, BusName::from_static_str("org.freedesktop.PolicyKit1"))
    else {
        return true;
    };
    !dbus.name_has_owner(name).await.unwrap_or(false)
}

async fn authorize(
    conn: &Connection,
    header: &Header<'_>,
    action: &str,
    flags: CheckAuthorizationFlags,
) -> Result<AuthorizationResult> {
    let subject = Subject::new_for_message_header(header).map_err(|e| Error::Failed(format!("polkit subject: {e}")))?;
    let authority = AuthorityProxy::new(conn).await?;
    Ok(authority.check_authorization(&subject, action, &HashMap::new(), flags, "").await?)
}

/// Allows the call only when polkit authorizes its sender for `action`; may show the user's auth dialog.
pub async fn check(conn: &Connection, header: &Header<'_>, action: &str) -> Result<()> {
    check_with(conn, header, action, true).await
}

/// Like check; the auth dialog shows only when interactive is set.
pub async fn check_with(conn: &Connection, header: &Header<'_>, action: &str, interactive: bool) -> Result<()> {
    check_outcome(conn, header, action, interactive, false).await
}

/// Opt in only where the caller can distinguish a dismissed prompt from refused authorization.
pub async fn check_with_dismissal(conn: &Connection, header: &Header<'_>, action: &str, interactive: bool) -> Result<()> {
    check_outcome(conn, header, action, interactive, true).await
}

#[derive(Debug, zbus::DBusError)]
#[zbus(prefix = "org.andromeda.System1.Error")]
enum AuthorizationError {
    AuthorizationCancelled(String),
}

fn cancelled() -> Error {
    Error::ZBus(zbus::Error::DBus(Arc::new(AuthorizationError::AuthorizationCancelled(
        "The authorization prompt was dismissed.".into(),
    ))))
}

fn check_result(result: &AuthorizationResult, action: &str, distinguish_dismissal: bool) -> Result<()> {
    if result.is_authorized {
        Ok(())
    } else if distinguish_dismissal && result.details.get("polkit.dismissed").is_some_and(|value| !value.is_empty()) {
        // Polkit explicitly marks a dismissed prompt. A bare refusal is not cancellation.
        Err(cancelled())
    } else {
        Err(Error::AccessDenied(format!("not authorized for {action}")))
    }
}

async fn check_outcome(
    conn: &Connection, header: &Header<'_>, action: &str, interactive: bool, distinguish_dismissal: bool,
) -> Result<()> {
    if skip(conn).await {
        return Ok(());
    }
    let flags =
        if interactive { CheckAuthorizationFlags::ALLOW_USER_INTERACTION } else { CheckAuthorizationFlags::empty() };
    let distinguish_dismissal = distinguish_dismissal && interactive;
    let result = match authorize(conn, header, action, flags).await {
        Err(Error::ZBus(zbus::Error::MethodError(name, _, _)))
            if distinguish_dismissal && name.as_str() == "org.freedesktop.PolicyKit1.Error.Cancelled" =>
        {
            return Err(cancelled());
        }
        result => result?,
    };
    check_result(&result, action, distinguish_dismissal)
}

/// Whether the sender has `action` now, could get it with a password, or cannot; never shows a dialog.
pub async fn test(conn: &Connection, header: &Header<'_>, action: &str) -> Result<Auth> {
    if skip(conn).await {
        return Ok(Auth::Yes);
    }
    let result = authorize(conn, header, action, CheckAuthorizationFlags::empty()).await?;
    Ok(match (result.is_authorized, result.is_challenge) {
        (true, _) => Auth::Yes,
        (false, true) => Auth::Challenge,
        (false, false) => Auth::No,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::login::PowerReplyError;
    use zbus::{DBusError, Message};

    #[test]
    fn firmware_dismissal_keeps_its_wire_name_without_hiding_denial() {
        let call = Message::method_call("/org/andromeda/System1/Login", "Power")
            .unwrap()
            .sender(":1.1")
            .unwrap()
            .build(&())
            .unwrap();
        let wire_name = |error: Error| {
            let reply = PowerReplyError::from(error).create_reply(&call.header()).unwrap();
            reply.header().error_name().unwrap().as_str().to_owned()
        };
        let mut result = AuthorizationResult {
            is_authorized: false,
            is_challenge: false,
            details: HashMap::new(),
        };
        let action = "org.freedesktop.login1.set-reboot-to-firmware-setup";
        let denied = "org.freedesktop.DBus.Error.AccessDenied";
        assert_eq!(wire_name(check_result(&result, action, true).unwrap_err()), denied);
        result.details.insert("polkit.dismissed".into(), "".into());
        assert_eq!(wire_name(check_result(&result, action, true).unwrap_err()), denied);
        result.details.insert("polkit.dismissed".into(), "true".into());
        assert_eq!(wire_name(check_result(&result, action, false).unwrap_err()), denied);
        assert_eq!(
            wire_name(check_result(&result, action, true).unwrap_err()),
            "org.andromeda.System1.Error.AuthorizationCancelled"
        );
        result.is_authorized = true;
        assert!(check_result(&result, action, true).is_ok());
    }
}
