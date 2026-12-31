//! Names the relay to the session: the environment of what systemd and D-Bus start, and GNOME's proxy setting. What
//! another program set is left alone.

use std::collections::{BTreeMap, HashMap};
use std::io;
use std::time::Duration;

use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use zbus::{Connection, OwnedVariant};

pub const NO_PROXY: &str = "localhost,127.0.0.1,::1";
pub type Environment = BTreeMap<String, String>;
const PROXY_VARS: [&str; 6] = ["http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"];
const NO_PROXY_VARS: [&str; 2] = ["no_proxy", "NO_PROXY"];
const GNOME: &str = "org.gnome.system.proxy";
const GNOME_HOSTS: [&str; 2] = ["org.gnome.system.proxy.http", "org.gnome.system.proxy.https"];
/// Where another program's proxy can be: those of the relay first.
const GNOME_ANY: [&str; 4] =
    [GNOME_HOSTS[0], GNOME_HOSTS[1], "org.gnome.system.proxy.socks", "org.gnome.system.proxy.ftp"];
const PATIENCE: Duration = Duration::from_secs(5);

/// The relay's address as the environment holds it.
pub fn url(port: u16) -> String {
    format!("http://127.0.0.1:{port}")
}

/// Without the name and password a foreign value can carry.
fn shown(value: &str) -> String {
    let (scheme, rest) = value.split_once("://").map_or(("", value), |(s, r)| (s, r));
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let (authority, tail) = rest.split_at(end);
    let host = authority.rsplit_once('@').map_or(authority, |(_, host)| host);
    let scheme = if scheme.is_empty() { String::new() } else { format!("{scheme}://") };
    format!("{scheme}{host}{tail}")
}

/// The proxy another program named, if one did. `ports` are the relay's, now and before.
pub fn foreign(environment: &Environment, ports: &[u16]) -> Option<String> {
    PROXY_VARS
        .iter()
        .filter_map(|name| environment.get(*name))
        .find(|value| !value.is_empty() && !ports.iter().any(|&port| **value == url(port)))
        .map(|value| shown(value))
}

/// The variables to set for the relay at `port`: none while another program's proxy is there.
pub fn to_set(environment: &Environment, port: u16, ports: &[u16]) -> Vec<(&'static str, String)> {
    if foreign(environment, ports).is_some() {
        return Vec::new();
    }
    let ours = |name: &str| environment.get(name).is_none_or(|v| v.is_empty() || v == NO_PROXY);
    PROXY_VARS
        .iter()
        .map(|&name| (name, url(port)))
        .chain(NO_PROXY_VARS.iter().filter(|name| ours(name)).map(|&name| (name, NO_PROXY.to_owned())))
        .collect()
}

/// The variables that hold what the relay set.
pub fn to_unset(environment: &Environment, ports: &[u16]) -> Vec<&'static str> {
    let relay = |name: &str| environment.get(name).is_some_and(|v| ports.iter().any(|&port| *v == url(port)));
    let mut names: Vec<&'static str> = PROXY_VARS.into_iter().filter(|name| relay(name)).collect();
    if !names.is_empty() {
        let set = |name: &&str| environment.get(*name).is_some_and(|v| v == NO_PROXY);
        names.extend(NO_PROXY_VARS.into_iter().filter(set));
    }
    names
}

pub trait Settings: Send + Sync {
    fn get<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<String>>;
    fn set<'a>(&'a self, schema: &'a str, key: &'a str, value: &'a str) -> BoxFuture<'a, io::Result<()>>;
    fn reset<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<()>>;
}

/// `GSettings` through its program.
pub struct Gsettings;

async fn gsettings(arguments: &[&str]) -> io::Result<String> {
    let mut command = tokio::process::Command::new("gsettings");
    let run = command.args(arguments).kill_on_drop(true).output();
    let output = tokio::time::timeout(PATIENCE, run).await.map_err(|_| io::Error::from(io::ErrorKind::TimedOut))??;
    if !output.status.success() {
        return Err(io::Error::other(String::from_utf8_lossy(&output.stderr).trim().to_owned()));
    }
    Ok(String::from_utf8_lossy(&output.stdout).trim().to_owned())
}

impl Settings for Gsettings {
    fn get<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<String>> {
        async move { gsettings(&["get", schema, key]).await }.boxed()
    }

    fn set<'a>(&'a self, schema: &'a str, key: &'a str, value: &'a str) -> BoxFuture<'a, io::Result<()>> {
        async move { gsettings(&["set", schema, key, value]).await.map(drop) }.boxed()
    }

    fn reset<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<()>> {
        async move { gsettings(&["reset", schema, key]).await.map(drop) }.boxed()
    }
}

/// Whose GNOME proxy setting is in place.
#[derive(Debug, PartialEq, Eq)]
pub enum Gnome {
    None,
    Relay,
    Foreign(String),
}

pub async fn gnome(settings: &dyn Settings, ports: &[u16]) -> io::Result<Gnome> {
    let text = |value: String| value.trim_matches('\'').to_owned();
    let mode = text(settings.get(GNOME, "mode").await?);
    Ok(match mode.as_str() {
        "none" => Gnome::None,
        "manual" => {
            for schema in GNOME_ANY {
                let host = text(settings.get(schema, "host").await?);
                if host.is_empty() {
                    continue;
                }
                let port = text(settings.get(schema, "port").await?);
                let relay = host == "127.0.0.1" && ports.iter().any(|p| p.to_string() == port);
                return Ok(if relay { Gnome::Relay } else { Gnome::Foreign(shown(&format!("{host}:{port}"))) });
            }
            Gnome::None
        }
        _ => {
            let link = text(settings.get(GNOME, "autoconfig-url").await?);
            // Without a link GNOME looks for the host of this name.
            Gnome::Foreign(if link.is_empty() { "wpad".into() } else { shown(&link) })
        }
    })
}

/// Returns the proxy another program set there, which stays.
pub async fn set_gnome(settings: &dyn Settings, port: u16, ports: &[u16]) -> io::Result<Option<String>> {
    if let Gnome::Foreign(foreign) = gnome(settings, ports).await? {
        return Ok(Some(foreign));
    }
    for schema in GNOME_HOSTS {
        settings.set(schema, "host", "127.0.0.1").await?;
        settings.set(schema, "port", &port.to_string()).await?;
    }
    settings.set(GNOME, "mode", "manual").await?;
    Ok(None)
}

pub async fn reset_gnome(settings: &dyn Settings, ports: &[u16]) -> io::Result<()> {
    if gnome(settings, ports).await? != Gnome::Relay {
        return Ok(());
    }
    settings.reset(GNOME, "mode").await?;
    for schema in GNOME_HOSTS {
        settings.reset(schema, "host").await?;
        settings.reset(schema, "port").await?;
    }
    Ok(())
}

const SYSTEMD: &str = "org.freedesktop.systemd1";
const MANAGER: &str = "org.freedesktop.systemd1.Manager";

/// What another program set, each without its sign-in. Both are left as they are.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Foreign {
    /// In the environment: the relay then sets no variables.
    pub environment: Option<String>,
    /// In GNOME's setting: the variables are set all the same.
    pub gnome: Option<String>,
}

pub struct Publisher {
    bus: Connection,
    settings: Box<dyn Settings>,
    /// This process's own, which systemd gave it at its start.
    own: Environment,
}

impl Publisher {
    pub fn new(bus: Connection, settings: Box<dyn Settings>, own: Environment) -> Self {
        Self { bus, settings, own }
    }

    async fn systemd<B>(&self, interface: &str, method: &str, body: &B) -> zbus::Result<zbus::Message>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
    {
        let path = "/org/freedesktop/systemd1";
        self.bus.call_method(Some(SYSTEMD), path, Some(interface), method, body).await
    }

    /// What a service started now would inherit; this process's own without systemd.
    async fn environment(&self) -> Environment {
        let read = async {
            let body = (MANAGER, "Environment");
            let reply = self.systemd("org.freedesktop.DBus.Properties", "Get", &body).await?;
            let value: OwnedVariant = reply.body().deserialize()?;
            Vec::<String>::try_from(value)
        };
        match read.await {
            Ok(entries) => {
                entries.iter().filter_map(|e| e.split_once('=').map(|(n, v)| (n.to_owned(), v.to_owned()))).collect()
            }
            Err(e) => {
                log::debug!("the session's environment: {e}");
                self.own.clone()
            }
        }
    }

    async fn activation(&self, values: &HashMap<&str, &str>) {
        let daemon = "org.freedesktop.DBus";
        let body = (values,);
        let update = self.bus.call_method(
            Some(daemon),
            "/org/freedesktop/DBus",
            Some(daemon),
            "UpdateActivationEnvironment",
            &body,
        );
        if let Err(e) = update.await {
            log::warn!("the environment of D-Bus services: {e}");
        }
    }

    pub async fn foreign(&self, ports: &[u16]) -> Foreign {
        let environment = foreign(&self.environment().await, ports);
        let gnome = match gnome(self.settings.as_ref(), ports).await {
            Ok(Gnome::Foreign(found)) => Some(found),
            Ok(Gnome::None | Gnome::Relay) => None,
            Err(e) => {
                log::debug!("GNOME's proxy setting: {e}");
                None
            }
        };
        Foreign { environment, gnome }
    }

    /// Returns what was left alone.
    pub async fn publish(&self, port: u16, ports: &[u16]) -> Foreign {
        let environment = self.environment().await;
        let set = to_set(&environment, port, ports);
        if !set.is_empty() {
            let entries: Vec<String> = set.iter().map(|(name, value)| format!("{name}={value}")).collect();
            // The bus first: dbus-broker passes it on to systemd.
            self.activation(&set.iter().map(|(name, value)| (*name, value.as_str())).collect()).await;
            if let Err(e) = self.systemd(MANAGER, "SetEnvironment", &(entries,)).await {
                log::warn!("the environment of the session: {e}");
            }
        }
        let gnome = set_gnome(self.settings.as_ref(), port, ports).await;
        let gnome = gnome.unwrap_or_else(|e| {
            log::warn!("GNOME's proxy setting: {e}");
            None
        });
        Foreign { environment: foreign(&environment, ports), gnome }
    }

    pub async fn withdraw(&self, ports: &[u16]) {
        let names = to_unset(&self.environment().await, ports);
        if !names.is_empty() {
            // The bus cannot take a variable away; empty reads as unset.
            self.activation(&names.iter().map(|name| (*name, "")).collect()).await;
            if let Err(e) = self.systemd(MANAGER, "UnsetEnvironment", &(names,)).await {
                log::warn!("the environment of the session: {e}");
            }
        }
        if let Err(e) = reset_gnome(self.settings.as_ref(), ports).await {
            log::warn!("GNOME's proxy setting: {e}");
        }
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::sync::Mutex;

    use super::*;

    #[derive(Default)]
    struct Fake(Mutex<HashMap<String, String>>);

    impl Settings for Fake {
        fn get<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<String>> {
            let default = match key {
                "mode" => "'none'",
                "port" => "0",
                _ => "''",
            };
            let value = self.0.lock().unwrap().get(&format!("{schema} {key}")).cloned();
            async move { Ok(value.unwrap_or_else(|| default.to_owned())) }.boxed()
        }

        fn set<'a>(&'a self, schema: &'a str, key: &'a str, value: &'a str) -> BoxFuture<'a, io::Result<()>> {
            self.0.lock().unwrap().insert(format!("{schema} {key}"), value.to_owned());
            async { Ok(()) }.boxed()
        }

        fn reset<'a>(&'a self, schema: &'a str, key: &'a str) -> BoxFuture<'a, io::Result<()>> {
            self.0.lock().unwrap().remove(&format!("{schema} {key}"));
            async { Ok(()) }.boxed()
        }
    }

    fn environment(pairs: &[(&str, &str)]) -> Environment {
        pairs.iter().map(|&(n, v)| (n.to_owned(), v.to_owned())).collect()
    }

    #[test]
    fn another_programs_proxy_stays_and_is_named_without_its_sign_in() {
        let none = environment(&[("no_proxy", "")]);
        let set = to_set(&none, 9000, &[9000]);
        assert_eq!(set.len(), 8);
        assert!(set.contains(&("HTTPS_PROXY", url(9000))) && set.contains(&("no_proxy", NO_PROXY.into())));
        let ours = environment(&[("http_proxy", &url(8000)), ("no_proxy", NO_PROXY), ("NO_PROXY", "lab")]);
        assert_eq!(to_set(&ours, 9000, &[9000, 8000]).len(), 7, "the old port is the relay's, a set NO_PROXY is not");
        assert_eq!(to_unset(&ours, &[8000]), ["http_proxy", "no_proxy"]);
        let other = environment(&[("HTTPS_PROXY", "http://me:hunter2@corp:3128/")]);
        assert_eq!(foreign(&other, &[9000]).as_deref(), Some("http://corp:3128/"));
        assert!(to_set(&other, 9000, &[9000]).is_empty());
        assert!(to_unset(&other, &[9000]).is_empty());
    }

    #[tokio::test]
    async fn gnomes_setting_is_taken_back_only_while_it_is_the_relays() {
        let settings = Fake::default();
        assert_eq!(set_gnome(&settings, 9000, &[9000]).await.unwrap(), None);
        assert_eq!(gnome(&settings, &[9000]).await.unwrap(), Gnome::Relay);
        reset_gnome(&settings, &[9000]).await.unwrap();
        assert!(settings.0.lock().unwrap().is_empty());
        settings.set(GNOME, "mode", "'manual'").await.unwrap();
        settings.set(GNOME_HOSTS[0], "host", "'corp'").await.unwrap();
        settings.set(GNOME_HOSTS[0], "port", "3128").await.unwrap();
        assert_eq!(set_gnome(&settings, 9000, &[9000]).await.unwrap().as_deref(), Some("corp:3128"));
        reset_gnome(&settings, &[9000]).await.unwrap();
        assert_eq!(settings.0.lock().unwrap().len(), 3, "a foreign setting was changed");
    }

    #[tokio::test]
    async fn gnomes_setting_is_named_by_what_it_holds() {
        let settings = Fake::default();
        settings.set(GNOME, "mode", "'manual'").await.unwrap();
        assert_eq!(gnome(&settings, &[9000]).await.unwrap(), Gnome::None, "no host is no proxy");
        let socks = GNOME_ANY[2];
        settings.set(socks, "host", "'corp'").await.unwrap();
        settings.set(socks, "port", "1080").await.unwrap();
        assert_eq!(gnome(&settings, &[9000]).await.unwrap(), Gnome::Foreign("corp:1080".into()));
        settings.set(GNOME, "mode", "'auto'").await.unwrap();
        assert_eq!(gnome(&settings, &[9000]).await.unwrap(), Gnome::Foreign("wpad".into()));
    }
}
