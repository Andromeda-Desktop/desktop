//! Proxy passwords in the Secret Service, with the attributes of `shell/src/security/secret_store.h`.

use std::collections::HashMap;
use std::fmt;

use andromeda_rt::secrets;
use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use zbus::Connection;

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

pub struct SecretService(secrets::SecretService);

fn failed(e: impl fmt::Display) -> String {
    e.to_string()
}

impl SecretService {
    pub fn new(bus: Connection) -> Self {
        Self(secrets::SecretService::new(bus, secrets::SHARED))
    }

    async fn find(&self, id: &str) -> Result<Lookup, String> {
        let (unlocked, locked) = self.0.search(&attributes(id)).await.map_err(failed)?;
        if let Some(item) = unlocked.first() {
            let value = self.0.value(item).await.map_err(failed)?;
            if value.bytes.is_empty() {
                return Ok(Lookup::Locked);
            }
            let value = String::from_utf8(value.bytes)
                .map_err(|_| "the keyring: the stored password is not text".to_owned())?;
            return Ok(Lookup::Found(Secret::new(value)));
        }
        if !locked.is_empty() {
            return Ok(Lookup::Locked);
        }
        let hidden = match self.0.default_collection().await.map_err(failed)? {
            Some(collection) => self.0.locked(&collection).await.map_err(failed)?,
            None => false,
        };
        Ok(if hidden { Lookup::Unknown } else { Lookup::Missing })
    }

    async fn put(&self, id: &str, label: &str, password: &Secret) -> Result<(), String> {
        let Some(collection) = self.0.default_collection().await.map_err(failed)? else {
            return Err("the keyring: there is none to keep the password in".into());
        };
        if self.0.locked(&collection).await.map_err(failed)? {
            self.0.unlock(&collection).await.map_err(failed)?;
        }
        let value = secrets::Value { bytes: password.reveal().into(), content_type: "text/plain".into() };
        self.0.create(&collection, label, &attributes(id), &value, true).await.map(|_| ()).map_err(failed)
    }

    async fn drop_all(&self, id: &str) -> Result<(), String> {
        let (unlocked, locked) = self.0.search(&attributes(id)).await.map_err(failed)?;
        for item in unlocked.iter().chain(&locked) {
            self.0.delete(item).await.map_err(failed)?;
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
