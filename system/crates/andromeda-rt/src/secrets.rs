//! The system crates' client of a Secret Service (`org.freedesktop.Secret.*`): GNOME Keyring under the shared name, or
//! another keeper under its own. Secrets pass as they are: the session bus is the user's own.

use std::collections::HashMap;
use std::fmt;
use std::time::Duration;

use futures_util::StreamExt as _;
use zbus::{Connection, OwnedObjectPath, OwnedVariant, Variant};

/// The name every app saves its passwords under.
pub const SHARED: &str = "org.freedesktop.secrets";
const PATH: &str = "/org/freedesktop/secrets";
const SERVICE: &str = "org.freedesktop.Secret.Service";
const COLLECTION: &str = "org.freedesktop.Secret.Collection";
const ITEM: &str = "org.freedesktop.Secret.Item";
const SESSION: &str = "org.freedesktop.Secret.Session";
const PROMPT: &str = "org.freedesktop.Secret.Prompt";
const PROPERTIES: &str = "org.freedesktop.DBus.Properties";
const PROMPT_LIMIT: Duration = Duration::from_secs(120);

pub type Attributes = HashMap<String, String>;

/// What an item holds. Shown in no `Debug` output.
#[derive(Clone, PartialEq, Eq)]
pub struct Value {
    pub bytes: Vec<u8>,
    pub content_type: String,
}

impl fmt::Debug for Value {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("Value(hidden)")
    }
}

#[derive(Clone, Debug)]
pub struct About {
    pub label: String,
    pub attributes: Attributes,
    /// Seconds since 1970.
    pub modified: u64,
}

#[derive(Debug)]
pub enum Error {
    /// The user closed the question, or did not answer it.
    Dismissed,
    /// The value may be in the service's own error text, so that text is not passed on.
    NotSaved,
    /// An item lacks this property.
    Without(&'static str),
    Bus(zbus::Error),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Dismissed => f.write_str("the keyring: it stayed locked"),
            Self::NotSaved => f.write_str("the keyring: the password was not saved"),
            Self::Without(name) => write!(f, "the keyring: an item has no {name}"),
            Self::Bus(e) => write!(f, "the keyring: {e}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<zbus::Error> for Error {
    fn from(e: zbus::Error) -> Self {
        Self::Bus(e)
    }
}

/// A secret as the service passes it: session, parameters, value, content type.
type Wire<'a> = (&'a OwnedObjectPath, &'a [u8], &'a [u8], &'a str);

#[derive(Clone)]
pub struct SecretService {
    bus: Connection,
    name: &'static str,
}

impl SecretService {
    #[must_use]
    pub fn new(bus: Connection, name: &'static str) -> Self {
        Self { bus, name }
    }

    async fn call<B>(&self, path: &str, interface: &str, method: &str, body: &B) -> zbus::Result<zbus::Message>
    where
        B: serde::Serialize + zbus::zvariant::DynamicType,
    {
        self.bus.call_method(Some(self.name), path, Some(interface), method, body).await
    }

    async fn property<T>(&self, path: &str, interface: &str, name: &str) -> Result<T, Error>
    where
        T: TryFrom<OwnedVariant>,
        T::Error: Into<zbus::Error>,
    {
        let reply = self.call(path, PROPERTIES, "Get", &(interface, name)).await?;
        let value: OwnedVariant = reply.body().deserialize()?;
        T::try_from(value).map_err(|e| Error::from(e.into()))
    }

    /// The items whose attributes include `attributes`: open ones, then locked ones.
    pub async fn search(
        &self,
        attributes: &HashMap<&str, &str>,
    ) -> Result<(Vec<OwnedObjectPath>, Vec<OwnedObjectPath>), Error> {
        Ok(self.call(PATH, SERVICE, "SearchItems", &(attributes,)).await?.body().deserialize()?)
    }

    pub async fn collections(&self) -> Result<Vec<OwnedObjectPath>, Error> {
        self.property(PATH, SERVICE, "Collections").await
    }

    /// `None` when no collection is the default one.
    pub async fn default_collection(&self) -> Result<Option<OwnedObjectPath>, Error> {
        let path: OwnedObjectPath = self.call(PATH, SERVICE, "ReadAlias", &("default",)).await?.body().deserialize()?;
        Ok((path.as_str() != "/").then_some(path))
    }

    pub async fn locked(&self, collection: &OwnedObjectPath) -> Result<bool, Error> {
        self.property(collection, COLLECTION, "Locked").await
    }

    pub async fn items(&self, collection: &OwnedObjectPath) -> Result<Vec<OwnedObjectPath>, Error> {
        self.property(collection, COLLECTION, "Items").await
    }

    /// What is known of an item without its value.
    pub async fn about(&self, item: &OwnedObjectPath) -> Result<About, Error> {
        let reply = self.call(item, PROPERTIES, "GetAll", &(ITEM,)).await?;
        let mut all: HashMap<String, OwnedVariant> = reply.body().deserialize()?;
        let mut take = |name| all.remove(name).ok_or(Error::Without(name));
        Ok(About {
            attributes: take("Attributes")?.try_into()?,
            label: take("Label")?.try_into()?,
            modified: take("Modified")?.try_into()?,
        })
    }

    /// What a call made: at once, or after a question to the user.
    async fn made(&self, path: OwnedObjectPath, prompt: OwnedObjectPath) -> Result<OwnedObjectPath, Error> {
        match self.prompt(prompt).await? {
            Some(made) => Ok(made.try_into()?),
            None => Ok(path),
        }
    }

    /// Runs one question of the service and waits for the user. `None`: there was none.
    async fn prompt(&self, path: OwnedObjectPath) -> Result<Option<OwnedVariant>, Error> {
        if path.as_str() == "/" {
            return Ok(None);
        }
        let rule = zbus::MatchRule::builder()
            .msg_type(zbus::message::Type::Signal)
            .interface(PROMPT)
            .path(path.clone())
            .member("Completed")
            .build()?;
        let mut done = zbus::MessageStream::for_match_rule(rule, &self.bus, None).await?;
        self.call(&path, PROMPT, "Prompt", &("",)).await?;
        let message = match tokio::time::timeout(PROMPT_LIMIT, done.next()).await {
            Ok(Some(message)) => message?,
            Ok(None) | Err(_) => return Err(Error::Dismissed),
        };
        let (dismissed, result): (bool, OwnedVariant) = message.body().deserialize()?;
        if dismissed { Err(Error::Dismissed) } else { Ok(Some(result)) }
    }

    /// Makes the default collection; the user chooses its password.
    pub async fn create_default(&self, label: &str) -> Result<OwnedObjectPath, Error> {
        let properties = HashMap::from([("org.freedesktop.Secret.Collection.Label", Variant::from(label))]);
        let reply = self.call(PATH, SERVICE, "CreateCollection", &(properties, "default")).await?;
        let (path, prompt): (OwnedObjectPath, OwnedObjectPath) = reply.body().deserialize()?;
        self.made(path, prompt).await
    }

    /// Opens a collection; the user may be asked for its password.
    pub async fn unlock(&self, collection: &OwnedObjectPath) -> Result<(), Error> {
        let reply = self.call(PATH, SERVICE, "Unlock", &(vec![collection],)).await?;
        let (_, prompt): (Vec<OwnedObjectPath>, OwnedObjectPath) = reply.body().deserialize()?;
        self.prompt(prompt).await.map(|_| ())
    }

    async fn session(&self) -> Result<OwnedObjectPath, Error> {
        let reply = self.call(PATH, SERVICE, "OpenSession", &("plain", Variant::from(""))).await?;
        let (_, session): (OwnedVariant, OwnedObjectPath) = reply.body().deserialize()?;
        Ok(session)
    }

    async fn close(&self, session: &OwnedObjectPath) {
        if let Err(e) = self.call(session, SESSION, "Close", &()).await {
            log::debug!("closing a keyring session: {e}");
        }
    }

    /// Empty bytes come from KWallet for a wallet it has not opened.
    pub async fn value(&self, item: &OwnedObjectPath) -> Result<Value, Error> {
        let session = self.session().await?;
        let reply = self.call(item, ITEM, "GetSecret", &(&session,)).await;
        self.close(&session).await;
        let reply = reply?;
        let body = reply.body();
        let (_, _, bytes, content_type): (OwnedObjectPath, Vec<u8>, Vec<u8>, String) = body.deserialize()?;
        Ok(Value { bytes, content_type })
    }

    /// `replace`: over an item the service finds by these attributes.
    pub async fn create(
        &self,
        collection: &OwnedObjectPath,
        label: &str,
        attributes: &HashMap<&str, &str>,
        value: &Value,
        replace: bool,
    ) -> Result<OwnedObjectPath, Error> {
        let session = self.session().await?;
        let properties: HashMap<&str, Variant<'_>> = HashMap::from([
            ("org.freedesktop.Secret.Item.Label", Variant::from(label)),
            ("org.freedesktop.Secret.Item.Attributes", Variant::from(attributes.clone())),
        ]);
        let secret: Wire<'_> = (&session, &[], &value.bytes, &value.content_type);
        let reply = self.call(collection, COLLECTION, "CreateItem", &(properties, secret, replace)).await;
        self.close(&session).await;
        let reply = reply.map_err(|_| Error::NotSaved)?;
        let (path, prompt): (OwnedObjectPath, OwnedObjectPath) = reply.body().deserialize()?;
        self.made(path, prompt).await
    }

    pub async fn set_value(&self, item: &OwnedObjectPath, value: &Value) -> Result<(), Error> {
        let session = self.session().await?;
        let secret: Wire<'_> = (&session, &[], &value.bytes, &value.content_type);
        let reply = self.call(item, ITEM, "SetSecret", &(secret,)).await;
        self.close(&session).await;
        reply.map(|_| ()).map_err(|_| Error::NotSaved)
    }

    pub async fn set_attributes(&self, item: &OwnedObjectPath, attributes: &Attributes) -> Result<(), Error> {
        let body = (ITEM, "Attributes", Variant::from(attributes.clone()));
        self.call(item, PROPERTIES, "Set", &body).await?;
        Ok(())
    }

    pub async fn delete(&self, item: &OwnedObjectPath) -> Result<(), Error> {
        let prompt: OwnedObjectPath = self.call(item, ITEM, "Delete", &()).await?.body().deserialize()?;
        self.prompt(prompt).await.map(|_| ())
    }
}
