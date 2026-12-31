//! The built service on a private `dbus-daemon` that activates nothing, with stand-ins for the keyring,
//! `NetworkManager`, systemd and `gsettings`, in folders of its own.

#![allow(clippy::unwrap_used, clippy::expect_used)]
// The fakes' signatures are those of the D-Bus interfaces they stand in for.
#![allow(clippy::unused_self, clippy::needless_pass_by_value, clippy::used_underscore_binding)]

mod common;

use std::collections::{BTreeMap, HashMap};
use std::io::{BufRead, BufReader, IoSliceMut};
use std::mem::MaybeUninit;
use std::net::Ipv4Addr;
use std::os::fd::OwnedFd;
use std::os::unix::fs::PermissionsExt as _;
use std::os::unix::net::UnixDatagram;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use andromeda_proxy::dial::{Dialer, Timeouts};
use andromeda_proxy::hub::{Config, Hub};
use andromeda_proxy::keyring::{Lookup, Secret, Secrets};
use andromeda_proxy::publish::{Publisher, Settings};
use andromeda_proxy::service::{Publication, Service};
use base64::Engine as _;
use common::*;
use futures_util::future::BoxFuture;
use futures_util::{FutureExt as _, StreamExt as _};
use rustix::net::{RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags};
use tokio::io::{AsyncWriteExt as _, BufReader as Buffered};
use tokio::net::TcpStream;
use zbus::{Connection, MessageStream, ObjectPath, OwnedObjectPath, OwnedVariant, Variant, interface};

const NAME: &str = "org.andromeda.Proxy1";
const PATH: &str = "/org/andromeda/Proxy1";
const PATIENCE: Duration = Duration::from_secs(20);

struct Daemon(Child);

impl Drop for Daemon {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// An item's path, attributes and value.
type Stored = (OwnedObjectPath, HashMap<String, String>, Vec<u8>);

#[derive(Clone, Default)]
struct Keys(Arc<Mutex<Vec<Stored>>>);

fn path(text: &str) -> OwnedObjectPath {
    ObjectPath::try_from(text.to_owned()).unwrap().into()
}

const COLLECTION: &str = "/org/freedesktop/secrets/collection/login";

struct SecretService(Keys);

#[interface(name = "org.freedesktop.Secret.Service")]
impl SecretService {
    fn open_session(&self, algorithm: &str, _input: OwnedVariant) -> (OwnedVariant, OwnedObjectPath) {
        assert_eq!(algorithm, "plain");
        (Variant::from("").try_to_owned().unwrap(), path("/org/freedesktop/secrets/session/1"))
    }

    fn search_items(&self, attributes: HashMap<String, String>) -> (Vec<OwnedObjectPath>, Vec<OwnedObjectPath>) {
        let found = self.0.0.lock().unwrap();
        (found.iter().filter(|(_, a, _)| *a == attributes).map(|(p, ..)| p.clone()).collect(), Vec::new())
    }

    fn read_alias(&self, _name: &str) -> OwnedObjectPath {
        path(COLLECTION)
    }
}

struct Item(Keys, OwnedObjectPath);

#[interface(name = "org.freedesktop.Secret.Item")]
impl Item {
    fn get_secret(&self, session: OwnedObjectPath) -> ((OwnedObjectPath, Vec<u8>, Vec<u8>, String),) {
        let value = self.0.0.lock().unwrap().iter().find(|(p, ..)| *p == self.1).unwrap().2.clone();
        ((session, Vec::new(), value, "text/plain".into()),)
    }

    fn delete(&self) -> OwnedObjectPath {
        self.0.0.lock().unwrap().retain(|(p, ..)| *p != self.1);
        path("/")
    }
}

struct Collection(Keys, u32);

#[interface(name = "org.freedesktop.Secret.Collection")]
impl Collection {
    #[zbus(property)]
    fn locked(&self) -> bool {
        false
    }

    async fn create_item(
        &mut self,
        mut properties: HashMap<String, OwnedVariant>,
        secret: (OwnedObjectPath, Vec<u8>, Vec<u8>, String),
        replace: bool,
        #[zbus(object_server)] server: &zbus::ObjectServer,
    ) -> (OwnedObjectPath, OwnedObjectPath) {
        let attributes = properties.remove("org.freedesktop.Secret.Item.Attributes").unwrap();
        let attributes = HashMap::<String, String>::try_from(attributes).unwrap();
        self.1 += 1;
        let at = path(&format!("{COLLECTION}/{}", self.1));
        {
            let mut items = self.0.0.lock().unwrap();
            assert!(replace);
            items.retain(|(_, a, _)| *a != attributes);
            items.push((at.clone(), attributes, secret.2));
        }
        server.at(&at, Item(self.0.clone(), at.clone())).await.unwrap();
        (at, path("/"))
    }
}

struct Manager {
    primary: OwnedObjectPath,
}

#[interface(name = "org.freedesktop.NetworkManager")]
impl Manager {
    #[zbus(property)]
    fn primary_connection(&self) -> OwnedObjectPath {
        self.primary.clone()
    }
}

struct Active {
    uuid: &'static str,
    vpn: bool,
    kind: &'static str,
    under: &'static str,
}

#[interface(name = "org.freedesktop.NetworkManager.Connection.Active")]
impl Active {
    #[zbus(property)]
    fn uuid(&self) -> &str {
        self.uuid
    }

    #[zbus(property)]
    fn vpn(&self) -> bool {
        self.vpn
    }

    #[zbus(property, name = "Type")]
    fn kind(&self) -> &str {
        self.kind
    }

    #[zbus(property)]
    fn specific_object(&self) -> OwnedObjectPath {
        path(self.under)
    }
}

#[derive(Clone, Default)]
struct Environment(Arc<Mutex<Vec<String>>>);

impl Environment {
    fn get(&self, name: &str) -> Option<String> {
        let prefix = format!("{name}=");
        self.0.lock().unwrap().iter().find_map(|e| e.strip_prefix(&prefix).map(str::to_owned))
    }
}

struct Systemd(Environment);

#[interface(name = "org.freedesktop.systemd1.Manager")]
impl Systemd {
    #[zbus(property)]
    fn environment(&self) -> Vec<String> {
        self.0.0.lock().unwrap().clone()
    }

    fn set_environment(&self, assignments: Vec<String>) {
        let mut all = self.0.0.lock().unwrap();
        for assignment in assignments {
            let name = assignment.split('=').next().unwrap().to_owned();
            all.retain(|e| e.split('=').next() != Some(name.as_str()));
            all.push(assignment);
        }
    }

    fn unset_environment(&self, names: Vec<String>) {
        self.0.0.lock().unwrap().retain(|e| !names.iter().any(|n| e.split('=').next() == Some(n.as_str())));
    }
}

/// Dropped in this order: the processes end before their folder goes.
struct Desktop {
    service: Option<Daemon>,
    fakes: Connection,
    _bus: Daemon,
    address: String,
    keys: Keys,
    environment: Environment,
    dir: tempfile::TempDir,
}

const GSETTINGS: &str = r#"#!/bin/sh
file="$FAKE_GSETTINGS/$2.$3"
case "$1" in
get) if [ -f "$file" ]; then cat "$file"; else case "$3" in mode) echo "'none'" ;; port) echo 0 ;; *) echo "''" ;; esac; fi ;;
set) echo "$4" > "$file" ;;
reset) rm -f "$file" ;;
esac
"#;

impl Desktop {
    async fn new(environment: &[&str]) -> Self {
        let dir = tempfile::tempdir().unwrap();
        for name in ["home", "state", "run", "settings", "bin"] {
            std::fs::create_dir(dir.path().join(name)).unwrap();
        }
        let gsettings = dir.path().join("bin/gsettings");
        std::fs::write(&gsettings, GSETTINGS).unwrap();
        std::fs::set_permissions(&gsettings, std::fs::Permissions::from_mode(0o755)).unwrap();
        let config = dir.path().join("bus.conf");
        let listen = format!("unix:dir={}", dir.path().join("run").display());
        std::fs::write(
            &config,
            format!(
                "<busconfig><type>session</type><listen>{listen}</listen><auth>EXTERNAL</auth>\
                 <policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/>\
                 <allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>"
            ),
        )
        .unwrap();
        let mut bus = Command::new("dbus-daemon")
            .env_clear()
            .arg(format!("--config-file={}", config.display()))
            .args(["--nofork", "--print-address=1"])
            .stdout(Stdio::piped())
            .spawn()
            .expect("dbus-daemon");
        let mut address = String::new();
        BufReader::new(bus.stdout.take().unwrap()).read_line(&mut address).unwrap();
        let address = address.trim().to_owned();

        let keys = Keys::default();
        let env = Environment(Arc::new(Mutex::new(environment.iter().map(|&e| e.to_owned()).collect())));
        let home = "/org/freedesktop/NetworkManager/ActiveConnection/";
        let fakes = zbus::connection::Builder::address(address.as_str())
            .serve_at("/org/freedesktop/secrets", SecretService(keys.clone()))
            .serve_at(COLLECTION, Collection(keys.clone(), 0))
            .serve_at("/org/freedesktop/systemd1", Systemd(env.clone()))
            .serve_at("/org/freedesktop/NetworkManager", Manager { primary: path(&format!("{home}1")) })
            .serve_at(format!("{home}1"), Active { uuid: "home-uuid", vpn: false, kind: "802-3-ethernet", under: "/" })
            .serve_at(
                format!("{home}2"),
                Active { uuid: "office-uuid", vpn: false, kind: "802-11-wireless", under: "/" },
            )
            .serve_at(
                format!("{home}3"),
                Active {
                    uuid: "vpn-uuid",
                    vpn: true,
                    kind: "vpn",
                    under: "/org/freedesktop/NetworkManager/ActiveConnection/2",
                },
            )
            .name("org.freedesktop.secrets")
            .name("org.freedesktop.systemd1")
            .name("org.freedesktop.NetworkManager")
            .build()
            .await
            .unwrap();
        Self { service: None, fakes, _bus: Daemon(bus), address, keys, environment: env, dir }
    }

    fn file(&self, name: &str) -> PathBuf {
        self.dir.path().join(name)
    }

    fn setting(&self, name: &str) -> Option<String> {
        std::fs::read_to_string(self.file("settings").join(name)).ok().map(|v| v.trim().to_owned())
    }

    /// `program` with the environment of the service in this desktop.
    fn command(&self, program: &str) -> Command {
        let log = std::fs::File::options().create(true).append(true).open(self.file("log")).unwrap();
        let mut command = Command::new(program);
        command
            .env_clear()
            .env("PATH", format!("{}:/usr/bin:/bin", self.file("bin").display()))
            .env("HOME", self.file("home"))
            .env("XDG_STATE_HOME", self.file("state"))
            .env("XDG_RUNTIME_DIR", self.file("run"))
            .env("DBUS_SESSION_BUS_ADDRESS", &self.address)
            .env("DBUS_SYSTEM_BUS_ADDRESS", &self.address)
            .env("FAKE_GSETTINGS", self.file("settings"))
            .env("RUST_LOG", "trace")
            .stderr(log);
        command
    }

    async fn run(&mut self, mut command: Command) {
        let dbus = zbus::fdo::DBusProxy::new(&self.fakes).await.unwrap();
        let mut owners = dbus.receive_name_owner_changed_with_args(&[(0, NAME)]).await.unwrap();
        self.service = Some(Daemon(command.spawn().unwrap()));
        tokio::time::timeout(PATIENCE, owners.next()).await.expect("the service did not start").unwrap();
    }

    async fn start(&mut self) {
        self.run(self.command(env!("CARGO_BIN_EXE_andromeda-proxy"))).await;
    }

    /// As systemd starts a unit that was passed `socket`, at descriptor 3, and takes notices at `notify`.
    async fn start_holding(&mut self, socket: OwnedFd, notify: &Path) {
        let mut command = self.command("/bin/sh");
        command
            .args(["-c", "exec 3<&0 0</dev/null; export LISTEN_PID=$$; exec \"$0\""])
            .arg(env!("CARGO_BIN_EXE_andromeda-proxy"))
            .env("LISTEN_FDS", "1")
            .env("NOTIFY_SOCKET", notify)
            .stdin(Stdio::from(socket));
        self.run(command).await;
    }

    /// The service writes it once it serves, a moment after its name is up.
    async fn saved_port(&self) -> u16 {
        let written = async {
            loop {
                if let Ok(text) = std::fs::read_to_string(self.file("state/andromeda/proxy/port")) {
                    return text.trim().parse().unwrap();
                }
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
        };
        tokio::time::timeout(PATIENCE, written).await.expect("no port was saved")
    }

    /// SIGTERM, as at the end of a session.
    async fn stop(&mut self) {
        let mut service = self.service.take().unwrap();
        let pid = rustix::process::Pid::from_child(&service.0);
        rustix::process::kill_process(pid, rustix::process::Signal::TERM).unwrap();
        let status = tokio::task::spawn_blocking(move || service.0.wait().unwrap()).await.unwrap();
        assert!(status.success(), "{status}");
    }

    async fn call<B>(&self, method: &str, body: &B) -> zbus::Result<zbus::Message>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
    {
        self.fakes.call_method(Some(NAME), PATH, Some(NAME), method, body).await
    }

    async fn property<T: TryFrom<OwnedVariant>>(&self, name: &str) -> T
    where
        T::Error: std::fmt::Debug,
    {
        let body = (NAME, name);
        let interface = Some("org.freedesktop.DBus.Properties");
        let reply = self.fakes.call_method(Some(NAME), PATH, interface, "Get", &body).await.unwrap();
        T::try_from(reply.body().deserialize::<OwnedVariant>().unwrap()).unwrap()
    }

    /// Each proxy's `key`, a text.
    async fn texts(&self, key: &str) -> Vec<String> {
        let proxies: Vec<HashMap<String, OwnedVariant>> = self.property("Proxies").await;
        proxies.iter().map(|p| String::try_from(p[key].try_clone().unwrap()).unwrap()).collect()
    }

    async fn states(&self) -> Vec<(String, String)> {
        self.texts("state").await.into_iter().zip(self.texts("reason").await).collect()
    }

    fn set_gnome(&self, key: &str, value: &str) {
        std::fs::write(self.file("settings").join(format!("org.gnome.system.proxy.{key}")), value).unwrap();
    }

    /// The service's `PropertiesChanged` signals from now on.
    async fn changes(&self) -> MessageStream {
        let rule = zbus::MatchRule::builder().interface("org.freedesktop.DBus.Properties").path(PATH).build().unwrap();
        MessageStream::for_match_rule(rule, &self.fakes, None).await.unwrap()
    }

    /// Changes the primary connection and waits for the service to signal that the proxy's state is `state`.
    async fn join(&self, active: u8, state: &str) {
        let mut changes = self.changes().await;
        let manager = self.fakes.object_server().interface::<_, Manager>("/org/freedesktop/NetworkManager");
        let manager = manager.await.unwrap();
        manager.get_mut().await.primary = path(&format!("/org/freedesktop/NetworkManager/ActiveConnection/{active}"));
        manager.get().await.primary_connection_changed(manager.signal_emitter()).await.unwrap();
        while self.states().await[0].0 != state {
            tokio::time::timeout(PATIENCE, changes.next()).await.expect("no PropertiesChanged").unwrap().unwrap();
        }
    }
}

fn entry<'a>(pairs: &[(&'a str, Variant<'a>)]) -> (HashMap<&'a str, Variant<'a>>,) {
    (pairs.iter().map(|(k, v)| (*k, v.try_clone().unwrap())).collect(),)
}

async fn get_through(address: &str, url: &str) -> String {
    let port = address.strip_prefix("http://").unwrap();
    let mut client = Buffered::new(TcpStream::connect(port).await.unwrap());
    let request = format!("GET {url} HTTP/1.1\r\nConnection: close\r\n\r\n");
    client.write_all(request.as_bytes()).await.unwrap();
    rest(&mut client).await
}

fn everything_below(dir: &Path, found: &mut String) {
    for entry in std::fs::read_dir(dir).unwrap() {
        let at = entry.unwrap().path();
        if at.is_dir() {
            everything_below(&at, found);
        } else if at.is_file() {
            found.push_str(&String::from_utf8_lossy(&std::fs::read(at).unwrap()));
        }
    }
}

async fn keeps_its_old_addresses_as_it_moves(desktop: &mut Desktop, address: &str) {
    // Another program holds the port by now.
    let holder = std::net::TcpListener::bind(address.strip_prefix("http://").unwrap()).unwrap();
    desktop.start().await;
    let moved: String = desktop.property("Address").await;
    assert_ne!(moved, address);
    assert_eq!(desktop.environment.get("http_proxy").as_deref(), Some(moved.as_str()));
    assert_eq!(desktop.setting("org.gnome.system.proxy.http.port").as_deref(), moved.rsplit(':').next());
    let logged = std::fs::read_to_string(desktop.file("log")).unwrap();
    assert!(logged.contains("is taken; the relay is now on"), "{logged}");
    let had = std::fs::read_to_string(desktop.file("run/andromeda-proxy/ports")).unwrap();
    assert_eq!(had, format!("{address}\n{moved}\n"), "its readers know the old address for its own");
    desktop.stop().await;

    // It moves once more, and the session still names the first address: not another program's, after two moves.
    let second = std::net::TcpListener::bind(moved.strip_prefix("http://").unwrap()).unwrap();
    desktop.environment.0.lock().unwrap().push(format!("http_proxy={address}"));
    desktop.start().await;
    let third: String = desktop.property("Address").await;
    assert!(third != address && third != moved, "{third}");
    assert_eq!(desktop.environment.get("http_proxy").as_deref(), Some(third.as_str()));
    assert_eq!(desktop.property::<String>("ForeignProxy").await, "");
    desktop.stop().await;
    drop((holder, second));
}

#[tokio::test]
async fn the_session_is_told_follows_the_network_and_is_left_clean() {
    let proxy = http_proxy("office").await;
    let mut desktop = Desktop::new(&["LANG=en"]).await;
    desktop.start().await;
    assert_eq!(desktop.property::<String>("Address").await, "");
    assert_eq!(*desktop.environment.0.lock().unwrap(), ["LANG=en"]);

    let added = desktop
        .call(
            "Add",
            &entry(&[
                ("name", "Office".into()),
                ("address", format!("http://me:{PASSWORD}@{}", proxy.at()).into()),
                ("networks", vec!["office-uuid"].into()),
            ]),
        )
        .await
        .unwrap();
    let id: String = added.body().deserialize().unwrap();
    let address: String = desktop.property("Address").await;
    assert!(address.starts_with("http://127.0.0.1:"), "{address}");
    let port = address.rsplit(':').next().unwrap().to_owned();
    assert_eq!(std::fs::read_to_string(desktop.file("run/andromeda-proxy/address")).unwrap(), format!("{address}\n"));
    for name in ["http_proxy", "HTTPS_PROXY", "all_proxy"] {
        assert_eq!(desktop.environment.get(name).as_deref(), Some(address.as_str()), "{name}");
    }
    assert_eq!(desktop.environment.get("NO_PROXY").as_deref(), Some("localhost,127.0.0.1,::1"));
    assert_eq!(desktop.setting("org.gnome.system.proxy.mode").as_deref(), Some("manual"));
    assert_eq!(desktop.setting("org.gnome.system.proxy.https.port"), Some(port.clone()));
    {
        let keys = desktop.keys.0.lock().unwrap();
        let (_, attributes, value) = &keys[0];
        assert_eq!(value, PASSWORD.as_bytes());
        for (name, expected) in [
            ("xdg:schema", "dev.andromeda.Secret"),
            ("application", "andromeda"),
            ("scope", "proxy"),
            ("owner", id.as_str()),
            ("name", "password"),
            ("version", "1"),
        ] {
            assert_eq!(attributes[name], expected);
        }
    }
    assert_eq!(desktop.states().await, [("waiting".to_owned(), String::new())]);

    // A VPN over the office's Wi-Fi is still the office.
    desktop.join(3, "in-use").await;
    assert!(get_through(&address, "http://site.example/").await.ends_with("office"));
    assert!(proxy.seen().contains("Proxy-Authorization: Basic "));
    let checked = desktop.call("Check", &(proxy.at(),)).await.unwrap();
    let checked: HashMap<String, OwnedVariant> = checked.body().deserialize().unwrap();
    assert!(bool::try_from(checked["answers"].try_clone().unwrap()).unwrap());
    desktop.join(1, "waiting").await;

    desktop.call("SetPassword", &(&id, "me", format!("new-{PASSWORD}"), proxy.at())).await.unwrap();
    assert_eq!(desktop.keys.0.lock().unwrap().len(), 1);
    desktop.call("Switch", &(&id, false)).await.unwrap();
    assert_eq!(desktop.states().await[0].0, "off");

    let mut told = Vec::new();
    for (method, body) in [
        ("Add", vec![("name", "x".into()), ("address", format!("ftp://u:{PASSWORD}@host:1").into())]),
        ("Add", vec![("name", "x".into()), ("address", format!("u:{PASSWORD}@host").into())]),
        ("Add", vec![("name", "x".into()), ("password", PASSWORD.into())]),
        ("Add", vec![("address", "host:1".into())]),
    ] {
        let error = desktop.call(method, &entry(&body)).await.unwrap_err();
        told.push(format!("{error} {error:?}"));
    }
    assert!(told.iter().all(|error| error.contains("InvalidArgs")), "{told:?}");
    let proxies: Vec<HashMap<String, OwnedVariant>> = desktop.property("Proxies").await;
    told.push(format!("{proxies:?}"));
    assert_eq!(proxies.len(), 1);

    desktop.call("Remove", &(&id,)).await.unwrap();
    assert!(desktop.keys.0.lock().unwrap().is_empty());
    assert_eq!(desktop.property::<String>("Address").await, address, "open apps keep the address");
    assert!(get_through(&address, &format!("http://{}/", proxy.at())).await.ends_with("office"));

    desktop.stop().await;
    assert_eq!(*desktop.environment.0.lock().unwrap(), ["LANG=en"]);
    assert_eq!(desktop.setting("org.gnome.system.proxy.mode"), None);
    assert_eq!(desktop.setting("org.gnome.system.proxy.http.port"), None);
    assert!(!desktop.file("run/andromeda-proxy/address").exists());

    // Started again in the same session: the same port, and the address still stands with an empty list.
    desktop.start().await;
    assert_eq!(desktop.property::<String>("Address").await, address);
    assert_eq!(desktop.environment.get("http_proxy").as_deref(), Some(address.as_str()));
    desktop.stop().await;

    keeps_its_old_addresses_as_it_moves(&mut desktop, &address).await;

    let mut written = told.concat();
    everything_below(desktop.dir.path(), &mut written);
    assert!(written.contains("serving org.andromeda.Proxy1"), "the log was not read");
    let encoded = base64::engine::general_purpose::STANDARD.encode(format!("me:{PASSWORD}"));
    assert!(!written.contains(PASSWORD) && !written.contains(&encoded), "the password got out");
}

#[tokio::test]
async fn the_address_file_is_not_there_while_the_environment_has_another_proxy() {
    let mut desktop = Desktop::new(&["HTTP_PROXY=http://corp:3128"]).await;
    desktop.start().await;
    let add = entry(&[("name", "Office".into()), ("address", "proxy:8080".into())]);
    let other_program = Systemd(desktop.environment.clone());
    let file = desktop.file("run/andromeda-proxy/address");

    desktop.call("Add", &add).await.unwrap();
    let address: String = desktop.property("Address").await;
    assert!(address.starts_with("http://127.0.0.1:"), "{address}");
    assert!(!file.exists(), "its readers would pass the other proxy by");

    other_program.unset_environment(vec!["HTTP_PROXY".into()]);
    desktop.set_gnome("mode", "'auto'");
    desktop.call("Add", &add).await.unwrap();
    assert_eq!(std::fs::read_to_string(&file).unwrap(), format!("{address}\n"), "GNOME's setting alone keeps it");
    assert_eq!(desktop.property::<String>("ForeignGnomeProxy").await, "wpad");

    other_program.set_environment(vec!["https_proxy=http://corp:3128".into()]);
    desktop.call("Add", &add).await.unwrap();
    assert!(!file.exists());
    assert_eq!(desktop.property::<String>("Address").await, address);
    desktop.stop().await;
}

#[tokio::test]
async fn a_list_that_was_set_aside_is_named_until_one_is_saved_again() {
    let mut desktop = Desktop::new(&[]).await;
    let state = desktop.file("state/andromeda/proxy");
    std::fs::create_dir_all(&state).unwrap();
    std::fs::write(state.join("list.json"), r#"{"version":2,"proxies":[]}"#).unwrap();
    for _ in 0..2 {
        desktop.start().await;
        assert_eq!(desktop.property::<String>("ListProblem").await, "newer");
        desktop.stop().await;
    }
    desktop.start().await;
    desktop.call("Add", &entry(&[("name", "Office".into()), ("address", "proxy:8080".into())])).await.unwrap();
    assert_eq!(desktop.property::<String>("ListProblem").await, "");
    desktop.stop().await;
    assert!(state.join("list.json.newer-1").exists());
}

#[tokio::test]
async fn a_setup_files_proxy_is_named_on_the_bus_until_it_gets_the_password() {
    let proxy = guarded_proxy("Basic", basic("me")).await;
    let mut desktop = Desktop::new(&[]).await;
    let script = desktop.file("office.pac");
    std::fs::write(&script, format!("function FindProxyForURL() {{ return 'PROXY {}'; }}", proxy.at())).unwrap();
    desktop.start().await;
    let link = format!("file://{}", script.display());
    let added = desktop.call("Add", &entry(&[("name", "Office".into()), ("address", link.into())])).await.unwrap();
    let id: String = added.body().deserialize().unwrap();
    let address: String = desktop.property("Address").await;
    assert_eq!(desktop.texts("asks").await, [""]);
    assert!(get_through(&address, "http://site.example/").await.starts_with("HTTP/1.1 502 "));
    assert_eq!(desktop.texts("asks").await, [proxy.http()]);
    assert_eq!(desktop.states().await, [("failing".to_owned(), "needs-password".to_owned())]);
    let stale = desktop.call("SetPassword", &(&id, "me", PASSWORD, "")).await.unwrap_err().to_string();
    assert!(stale.contains("InvalidArgs") && stale.contains("not the one shown"), "{stale}");
    assert!(desktop.keys.0.lock().unwrap().is_empty());
    desktop.call("SetPassword", &(&id, "me", PASSWORD, proxy.http())).await.unwrap();
    assert!(get_through(&address, "http://site.example/").await.ends_with("guarded"));
    assert_eq!(desktop.texts("asks").await, [""]);
    let list = std::fs::read_to_string(desktop.file("state/andromeda/proxy/list.json")).unwrap();
    assert!(list.contains(&proxy.at()) && !list.contains(PASSWORD), "{list}");
    desktop.stop().await;
}

/// The next notice the service sent systemd, with the descriptor that came with it.
fn notice(socket: &UnixDatagram) -> (String, Option<OwnedFd>) {
    let mut text = [0; 256];
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
    let mut control = RecvAncillaryBuffer::new(&mut space);
    socket.set_read_timeout(Some(PATIENCE)).unwrap();
    let flags = RecvFlags::CMSG_CLOEXEC;
    let got = rustix::net::recvmsg(socket, &mut [IoSliceMut::new(&mut text)], &mut control, flags).unwrap();
    let passed = control.drain().find_map(|message| match message {
        RecvAncillaryMessage::ScmRights(mut descriptors) => descriptors.next(),
        _ => None,
    });
    (String::from_utf8_lossy(&text[..got.bytes]).into_owned(), passed)
}

/// The listener systemd would now hold.
fn stored(socket: &UnixDatagram) -> std::net::TcpListener {
    assert_eq!(notice(socket).0, "FDSTOREREMOVE=1\nFDNAME=listener\n");
    let (text, passed) = notice(socket);
    assert_eq!(text, "FDSTORE=1\nFDNAME=listener\n");
    passed.expect("no descriptor came").into()
}

#[tokio::test]
async fn the_port_stays_bound_over_a_restart_and_a_client_waits_for_it() {
    let target = origin("served").await;
    let mut desktop = Desktop::new(&[]).await;
    let notify = desktop.file("notify");
    let notices = UnixDatagram::bind(&notify).unwrap();
    let mut command = desktop.command(env!("CARGO_BIN_EXE_andromeda-proxy"));
    command.env("NOTIFY_SOCKET", &notify);
    desktop.run(command).await;
    let held = stored(&notices);
    let port = desktop.saved_port().await;
    assert_eq!(held.local_addr().unwrap(), (Ipv4Addr::LOCALHOST, port).into());
    // It crashes; the copy keeps the port.
    desktop.service = None;

    let mut early = Buffered::new(TcpStream::connect((Ipv4Addr::LOCALHOST, port)).await.unwrap());
    let request = format!("GET http://{DIRECTLY}:{}/ HTTP/1.1\r\nConnection: close\r\n\r\n", target.address.port());
    early.write_all(request.as_bytes()).await.unwrap();
    desktop.start_holding(held.try_clone().unwrap().into(), &notify).await;
    let answer = rest(&mut early).await;
    assert!(answer.ends_with("served"), "{answer}");
    assert_eq!(desktop.saved_port().await, port);
    desktop.stop().await;
    notices.set_nonblocking(true).unwrap();
    assert!(notices.recv(&mut [0]).is_err(), "what systemd holds already is not sent again");
}

#[tokio::test]
async fn a_passed_socket_off_this_computers_address_is_not_served() {
    let mut desktop = Desktop::new(&[]).await;
    let notify = desktop.file("notify");
    let notices = UnixDatagram::bind(&notify).unwrap();
    let other = std::net::TcpListener::bind("127.0.0.2:0").unwrap();
    let port = other.local_addr().unwrap().port();
    desktop.start_holding(other.into(), &notify).await;
    let held = stored(&notices);
    let served = desktop.saved_port().await;
    assert_eq!(held.local_addr().unwrap(), (Ipv4Addr::LOCALHOST, served).into());
    assert_ne!(served, port);
    desktop.stop().await;
}

/// A keyring that asks the user and is not yet answered.
#[derive(Clone, Default)]
struct Unanswered {
    asked: Arc<tokio::sync::Notify>,
    answer: Arc<tokio::sync::Notify>,
}

impl Secrets for Unanswered {
    fn lookup<'a>(&'a self, _: &'a str) -> BoxFuture<'a, Result<Lookup, String>> {
        async { Ok(Lookup::Missing) }.boxed()
    }

    fn store<'a>(&'a self, _: &'a str, _: &'a str, _: &'a Secret) -> BoxFuture<'a, Result<(), String>> {
        async {
            self.asked.notify_one();
            self.answer.notified().await;
            Ok(())
        }
        .boxed()
    }

    fn erase<'a>(&'a self, _: &'a str) -> BoxFuture<'a, Result<(), String>> {
        async { Ok(()) }.boxed()
    }
}

struct NoSettings;

impl Settings for NoSettings {
    fn get<'a>(&'a self, _: &'a str, _: &'a str) -> BoxFuture<'a, std::io::Result<String>> {
        async { Ok("'none'".to_owned()) }.boxed()
    }

    fn set<'a>(&'a self, _: &'a str, _: &'a str, _: &'a str) -> BoxFuture<'a, std::io::Result<()>> {
        async { Ok(()) }.boxed()
    }

    fn reset<'a>(&'a self, _: &'a str, _: &'a str) -> BoxFuture<'a, std::io::Result<()>> {
        async { Ok(()) }.boxed()
    }
}

#[tokio::test]
async fn a_call_that_waits_for_the_keyring_keeps_the_service_from_idling_out() {
    let desktop = Desktop::new(&[]).await;
    let keyring = Unanswered::default();
    let config = Config {
        dir: desktop.file("state"),
        helper: env!("CARGO_BIN_EXE_andromeda-proxy").into(),
        script_limit: Duration::from_secs(5),
        roots: Vec::new(),
        dialer: Dialer::new(&[], Timeouts::default(), 1).unwrap(),
    };
    let hub = Hub::new(config, Box::new(keyring.clone()), Vec::new(), None);
    let bus = zbus::connection::Builder::address(desktop.address.as_str()).build().await.unwrap();
    let publisher = Publisher::new(bus.clone(), Box::new(NoSettings), BTreeMap::default());
    let publication = Publication::new(publisher, hub.clone(), 1, None, Vec::new(), desktop.file("run"));
    let service = Service::new(hub, publication);
    let calls = service.calls();
    bus.object_server().at(PATH, service).await.unwrap();
    bus.request_name(NAME).await.unwrap();

    let added = entry(&[("name", "Office".into()), ("address", format!("me:{PASSWORD}@proxy:1").into())]);
    let add = desktop.call("Add", &added);
    tokio::pin!(add);
    tokio::select! {
        done = &mut add => panic!("it did not wait: {done:?}"),
        () = keyring.asked.notified() => {}
    }
    assert!(!calls.quiet(Duration::ZERO), "idle under a call");
    keyring.answer.notify_one();
    add.await.unwrap();
    assert!(calls.quiet(Duration::ZERO), "still busy after it");
    assert!(!calls.quiet(Duration::from_secs(60)), "the wait starts when a call ends");
}

/// The value the service signals for `name`.
async fn signalled(changes: &mut MessageStream, name: &str) -> String {
    loop {
        let message = tokio::time::timeout(PATIENCE, changes.next()).await;
        let message = message.unwrap_or_else(|_| panic!("no signal of {name}")).unwrap().unwrap();
        let (_, values, _): (String, HashMap<String, OwnedVariant>, Vec<String>) =
            message.body().deserialize().unwrap();
        if let Some(value) = values.get(name) {
            return String::try_from(value.try_clone().unwrap()).unwrap();
        }
    }
}

#[tokio::test]
async fn a_proxy_another_program_set_is_left_alone_and_reported() {
    let mut desktop = Desktop::new(&["http_proxy=http://me:pw@corp.example:3128"]).await;
    desktop.start().await;
    assert_eq!(desktop.property::<String>("ForeignProxy").await, "http://corp.example:3128");
    assert_eq!(desktop.property::<String>("ForeignGnomeProxy").await, "");

    // Then GNOME's setting gets one too.
    let mut changes = desktop.changes().await;
    desktop.set_gnome("mode", "'manual'");
    desktop.set_gnome("http.host", "'other.example'");
    desktop.set_gnome("http.port", "8000");
    desktop.call("Add", &entry(&[("name", "Office".into()), ("address", "proxy:8080".into())])).await.unwrap();
    assert_eq!(signalled(&mut changes, "ForeignGnomeProxy").await, "other.example:8000");
    assert_eq!(desktop.property::<String>("ForeignProxy").await, "http://corp.example:3128");
    assert!(desktop.property::<String>("Address").await.starts_with("http://127.0.0.1:"));
    assert_eq!(*desktop.environment.0.lock().unwrap(), ["http_proxy=http://me:pw@corp.example:3128"]);

    *desktop.environment.0.lock().unwrap() = vec!["https_proxy=http://new.example:1".into()];
    desktop.call("Add", &entry(&[("name", "Home".into()), ("address", "proxy:8081".into())])).await.unwrap();
    assert_eq!(signalled(&mut changes, "ForeignProxy").await, "http://new.example:1");
    desktop.stop().await;
    assert_eq!(*desktop.environment.0.lock().unwrap(), ["https_proxy=http://new.example:1"]);
    assert_eq!(desktop.setting("org.gnome.system.proxy.http.host").as_deref(), Some("'other.example'"));
}

#[tokio::test]
async fn gnomes_own_proxy_is_named_apart_and_the_variables_are_still_set() {
    let mut desktop = Desktop::new(&[]).await;
    desktop.set_gnome("mode", "'auto'");
    desktop.set_gnome("autoconfig-url", "'http://me:pw@corp.example/proxy.pac'");
    desktop.start().await;
    assert_eq!(desktop.property::<String>("ForeignGnomeProxy").await, "http://corp.example/proxy.pac");
    assert_eq!(desktop.property::<String>("ForeignProxy").await, "");
    desktop.call("Add", &entry(&[("name", "Office".into()), ("address", "proxy:8080".into())])).await.unwrap();
    let address: String = desktop.property("Address").await;
    assert_eq!(desktop.environment.get("http_proxy"), Some(address));
    assert_eq!(desktop.property::<String>("ForeignProxy").await, "", "the variables are the relay's");
    desktop.stop().await;
    assert!(desktop.environment.0.lock().unwrap().is_empty());
    assert_eq!(desktop.setting("org.gnome.system.proxy.mode").as_deref(), Some("'auto'"));
}
