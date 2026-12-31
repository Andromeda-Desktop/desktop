//! Proxy passwords in the Secret Service, with the attributes of `shell/src/security/secret_store.h`.

use std::collections::HashMap;
use std::fmt;
use std::time::Duration;

use futures_util::future::BoxFuture;
use futures_util::{FutureExt as _, StreamExt as _};
use zbus::{Connection, OwnedObjectPath, OwnedVariant, Variant};

/// A password, or text that can hold one. Shown in no `Debug` output.
#[derive(Clone, Default, PartialEq, Eq)]
pub struct Secret(String);

impl Secret {
    pub fn new(value: String) -> Self {
        Self(value)
    }

    pub fn reveal(&self) -> &str {
        &self.0
    }
}

impl fmt::Debug for Secret {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("Secret(hidden)")
    }
}

#[derive(Debug)]
pub enum Lookup {
    Found(Secret),
    Missing,
    /// A match the keyring keeps locked.
    Locked,
    /// No match, but the keyring is locked, so one may be hidden in it.
    Unknown,
}

pub trait Secrets: Send + Sync {
    /// Never shows a prompt.
    fn lookup<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<Lookup, String>>;
    /// The user's own action: a locked keyring may ask them once.
    fn store<'a>(&'a self, id: &'a str, label: &'a str, password: &'a Secret) -> BoxFuture<'a, Result<(), String>>;
    fn erase<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<(), String>>;
}

const BUS: &str = "org.freedesktop.secrets";
const SERVICE_PATH: &str = "/org/freedesktop/secrets";
const SERVICE: &str = "org.freedesktop.Secret.Service";
const COLLECTION: &str = "org.freedesktop.Secret.Collection";
const PROMPT_LIMIT: Duration = Duration::from_secs(120);

fn attributes(id: &str) -> HashMap<&str, &str> {
    HashMap::from([
        ("xdg:schema", "dev.andromeda.Secret"),
        ("application", "andromeda"),
        ("scope", "proxy"),
        ("owner", id),
        ("name", "password"),
        ("version", "1"),
    ])
}

/// A secret as the Secret Service passes it: session, parameters, value, content type.
type Wire<'a> = (&'a OwnedObjectPath, &'a [u8], &'a [u8], &'a str);

pub struct SecretService {
    bus: Connection,
}

fn failed(e: impl fmt::Display) -> String {
    format!("the keyring: {e}")
}

impl SecretService {
    pub fn new(bus: Connection) -> Self {
        Self { bus }
    }

    async fn call<B>(&self, path: &str, interface: &str, method: &str, body: &B) -> zbus::Result<zbus::Message>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
    {
        self.bus.call_method(Some(BUS), path, Some(interface), method, body).await
    }

    async fn search(&self, id: &str) -> Result<(Vec<OwnedObjectPath>, Vec<OwnedObjectPath>), String> {
        let reply = self.call(SERVICE_PATH, SERVICE, "SearchItems", &(attributes(id),)).await.map_err(failed)?;
        reply.body().deserialize().map_err(failed)
    }

    /// A session that passes secrets as they are: the session bus is the user's own.
    async fn session(&self) -> Result<OwnedObjectPath, String> {
        let body = ("plain", Variant::from(""));
        let reply = self.call(SERVICE_PATH, SERVICE, "OpenSession", &body).await.map_err(failed)?;
        let (_, session): (OwnedVariant, OwnedObjectPath) = reply.body().deserialize().map_err(failed)?;
        Ok(session)
    }

    async fn close(&self, session: &OwnedObjectPath) {
        if let Err(e) = self.call(session, "org.freedesktop.Secret.Session", "Close", &()).await {
            log::debug!("closing a keyring session: {e}");
        }
    }

    /// The default collection and whether it is locked; `None` when there is none.
    async fn default_collection(&self) -> Result<Option<(OwnedObjectPath, bool)>, String> {
        let reply = self.call(SERVICE_PATH, SERVICE, "ReadAlias", &("default",)).await.map_err(failed)?;
        let path: OwnedObjectPath = reply.body().deserialize().map_err(failed)?;
        if path.as_str() == "/" {
            return Ok(None);
        }
        let body = (COLLECTION, "Locked");
        let reply = self.call(&path, "org.freedesktop.DBus.Properties", "Get", &body).await.map_err(failed)?;
        let value: OwnedVariant = reply.body().deserialize().map_err(failed)?;
        Ok(Some((path, bool::try_from(value).map_err(failed)?)))
    }

    /// Runs one prompt and waits for the user.
    async fn prompt(&self, path: OwnedObjectPath) -> Result<(), String> {
        let rule = zbus::MatchRule::builder()
            .msg_type(zbus::message::Type::Signal)
            .interface("org.freedesktop.Secret.Prompt")
            .path(path.clone())
            .member("Completed")
            .build()
            .map_err(failed)?;
        let mut done = zbus::MessageStream::for_match_rule(rule, &self.bus, None).await.map_err(failed)?;
        self.call(&path, "org.freedesktop.Secret.Prompt", "Prompt", &("",)).await.map_err(failed)?;
        let message = tokio::time::timeout(PROMPT_LIMIT, done.next())
            .await
            .map_err(|_| failed("the question was not answered"))?
            .ok_or_else(|| failed("the bus closed"))?
            .map_err(failed)?;
        let (dismissed, _): (bool, OwnedVariant) = message.body().deserialize().map_err(failed)?;
        if dismissed { Err(failed("it stayed locked")) } else { Ok(()) }
    }

    async fn find(&self, id: &str) -> Result<Lookup, String> {
        let (unlocked, locked) = self.search(id).await?;
        if let Some(item) = unlocked.first() {
            let session = self.session().await?;
            let reply = self.call(item, "org.freedesktop.Secret.Item", "GetSecret", &(&session,)).await;
            self.close(&session).await;
            let reply = reply.map_err(failed)?;
            let body = reply.body();
            let (_, _, value, _): (OwnedObjectPath, Vec<u8>, Vec<u8>, String) = body.deserialize().map_err(failed)?;
            // KWallet answers with nothing for a wallet it has not opened.
            if value.is_empty() {
                return Ok(Lookup::Locked);
            }
            let value = String::from_utf8(value).map_err(|_| failed("the stored password is not text"))?;
            return Ok(Lookup::Found(Secret::new(value)));
        }
        if !locked.is_empty() {
            return Ok(Lookup::Locked);
        }
        Ok(match self.default_collection().await? {
            Some((_, true)) => Lookup::Unknown,
            Some((_, false)) | None => Lookup::Missing,
        })
    }

    async fn put(&self, id: &str, label: &str, password: &Secret) -> Result<(), String> {
        let Some((collection, locked)) = self.default_collection().await? else {
            return Err(failed("there is none to keep the password in"));
        };
        if locked {
            let body = (vec![&collection],);
            let reply = self.call(SERVICE_PATH, SERVICE, "Unlock", &body).await.map_err(failed)?;
            let (_, prompt): (Vec<OwnedObjectPath>, OwnedObjectPath) = reply.body().deserialize().map_err(failed)?;
            if prompt.as_str() != "/" {
                self.prompt(prompt).await?;
            }
        }
        let session = self.session().await?;
        let properties: HashMap<&str, Variant<'_>> = HashMap::from([
            ("org.freedesktop.Secret.Item.Label", Variant::from(label)),
            ("org.freedesktop.Secret.Item.Attributes", Variant::from(attributes(id))),
        ]);
        let secret: Wire<'_> = (&session, &[], password.reveal().as_bytes(), "text/plain");
        let reply = self.call(&collection, COLLECTION, "CreateItem", &(properties, secret, true)).await;
        self.close(&session).await;
        // The error text of the service is not passed on: it could repeat the secret.
        let reply = reply.map_err(|_| failed("the password was not saved"))?;
        let (_, prompt): (OwnedObjectPath, OwnedObjectPath) = reply.body().deserialize().map_err(failed)?;
        if prompt.as_str() != "/" {
            self.prompt(prompt).await?;
        }
        Ok(())
    }

    async fn drop_all(&self, id: &str) -> Result<(), String> {
        let (unlocked, locked) = self.search(id).await?;
        for item in unlocked.iter().chain(&locked) {
            let reply = self.call(item, "org.freedesktop.Secret.Item", "Delete", &()).await.map_err(failed)?;
            let prompt: OwnedObjectPath = reply.body().deserialize().map_err(failed)?;
            if prompt.as_str() != "/" {
                self.prompt(prompt).await?;
            }
        }
        Ok(())
    }
}

impl Secrets for SecretService {
    fn lookup<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<Lookup, String>> {
        self.find(id).boxed()
    }

    fn store<'a>(&'a self, id: &'a str, label: &'a str, password: &'a Secret) -> BoxFuture<'a, Result<(), String>> {
        self.put(id, label, password).boxed()
    }

    fn erase<'a>(&'a self, id: &'a str) -> BoxFuture<'a, Result<(), String>> {
        self.drop_all(id).boxed()
    }
}
