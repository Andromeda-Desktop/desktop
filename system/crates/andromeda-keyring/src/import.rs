//! The copy and the answer. Each step leaves every value readable, so a stop at any point loses none, and a second run
//! goes on from there.

use andromeda_rt::secrets::{Error, SecretService, Value};
use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use zbus::OwnedObjectPath;

use crate::item::{self, Attributes, Question};

#[derive(Clone, Debug)]
pub struct Item {
    pub id: OwnedObjectPath,
    pub label: String,
    pub attributes: Attributes,
}

/// Where passwords are read from. It has no call that writes.
pub trait Source: Send + Sync {
    fn items(&self) -> BoxFuture<'_, Result<Vec<Item>, Error>>;
    fn value<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<Value, Error>>;
}

/// The keyring the apps use.
pub trait Keyring: Source {
    fn add<'a>(&'a self, label: &'a str, at: &'a Attributes, value: &'a Value) -> BoxFuture<'a, Result<(), Error>>;
    fn set_value<'a>(&'a self, id: &'a OwnedObjectPath, value: &'a Value) -> BoxFuture<'a, Result<(), Error>>;
    fn set_attributes<'a>(&'a self, id: &'a OwnedObjectPath, to: &'a Attributes) -> BoxFuture<'a, Result<(), Error>>;
    fn delete<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<(), Error>>;
}

/// Open collections of a Secret Service.
pub struct Collections {
    pub service: SecretService,
    pub paths: Vec<OwnedObjectPath>,
}

impl Source for Collections {
    fn items(&self) -> BoxFuture<'_, Result<Vec<Item>, Error>> {
        async {
            let mut all = Vec::new();
            for collection in &self.paths {
                for id in self.service.items(collection).await? {
                    let attributes = self.service.attributes(&id).await?;
                    let label = self.service.label(&id).await?;
                    all.push(Item { id, label, attributes });
                }
            }
            Ok(all)
        }
        .boxed()
    }

    fn value<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<Value, Error>> {
        async move {
            let value = self.service.value(id).await?;
            if value.bytes.is_empty() {
                // KWallet's answer also for a wallet that closed meanwhile.
                for collection in &self.paths {
                    if self.service.locked(collection).await? {
                        return Err(Error::Dismissed);
                    }
                }
            }
            Ok(value)
        }
        .boxed()
    }
}

/// The default collection of the shared Secret Service, open.
pub struct Shared(Collections);

impl Shared {
    pub fn new(service: SecretService, collection: OwnedObjectPath) -> Self {
        Self(Collections { service, paths: vec![collection] })
    }
}

impl Source for Shared {
    fn items(&self) -> BoxFuture<'_, Result<Vec<Item>, Error>> {
        self.0.items()
    }

    fn value<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<Value, Error>> {
        self.0.value(id)
    }
}

impl Keyring for Shared {
    fn add<'a>(&'a self, label: &'a str, at: &'a Attributes, value: &'a Value) -> BoxFuture<'a, Result<(), Error>> {
        async move {
            let at = at.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect();
            // Never replaces: the service would match an item that has more attributes than these.
            self.0.service.create(&self.0.paths[0], label, &at, value, false).await
        }
        .boxed()
    }

    fn set_value<'a>(&'a self, id: &'a OwnedObjectPath, value: &'a Value) -> BoxFuture<'a, Result<(), Error>> {
        self.0.service.set_value(id, value).boxed()
    }

    fn set_attributes<'a>(&'a self, id: &'a OwnedObjectPath, to: &'a Attributes) -> BoxFuture<'a, Result<(), Error>> {
        self.0.service.set_attributes(id, to).boxed()
    }

    fn delete<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<(), Error>> {
        self.0.service.delete(id).boxed()
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Report {
    pub added: usize,
    pub already_there: usize,
    pub set_aside: usize,
    /// Empty, or without attributes, by which an app would find them. They stay in KWallet.
    pub skipped: usize,
}

/// Whether `value` is kept beside `place` already.
async fn kept(ring: &dyn Keyring, all: &[Item], place: &Attributes, value: &Value) -> Result<bool, Error> {
    for item in all.iter().filter(|i| item::aside_for(&i.attributes).is_some_and(|(p, _)| p == *place)) {
        if ring.value(&item.id).await?.bytes == value.bytes {
            return Ok(true);
        }
    }
    Ok(false)
}

/// Adds what `ring` lacks. A value that differs from the one in use is set aside, never put over it.
pub async fn copy(from: &dyn Source, ring: &dyn Keyring) -> Result<Report, Error> {
    let mut report = Report::default();
    for old in from.items().await? {
        let Some(place) = item::target(&old.attributes) else {
            report.skipped += 1;
            continue;
        };
        let value = from.value(&old.id).await?;
        if value.bytes.is_empty() {
            report.skipped += 1;
            continue;
        }
        let all = ring.items().await?;
        let mut here = false;
        let mut same = false;
        for item in all.iter().filter(|i| item::same_place(&place, &i.attributes)) {
            here = true;
            same = same || ring.value(&item.id).await?.bytes == value.bytes;
        }
        if same {
            report.already_there += 1;
        } else if !here {
            ring.add(&item::name(&place, &old.label), &place, &value).await?;
            report.added += 1;
        } else {
            if !kept(ring, &all, &place, &value).await? {
                let aside = item::set_aside(&place, Question::about(&place));
                ring.add(&item::name(&place, &old.label), &aside, &value).await?;
            }
            report.set_aside += 1;
        }
    }
    Ok(report)
}

/// The items the user still has to choose for.
pub async fn questions(ring: &dyn Keyring) -> Result<Vec<Item>, Error> {
    let mut all = ring.items().await?;
    all.retain(|i| item::aside_for(&i.attributes).is_some_and(|(_, q)| q == Question::Open));
    Ok(all)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Answer {
    KeepCurrent,
    UseKde,
}

/// Carries out the answer for `asked`. The value the user did not choose stays, set aside.
pub async fn answer(ring: &dyn Keyring, asked: &[Item], answer: Answer) -> Result<(), Error> {
    for aside in asked {
        let Some((place, _)) = item::aside_for(&aside.attributes) else { continue };
        let closed = item::set_aside(&place, Question::Closed);
        match answer {
            Answer::KeepCurrent => ring.set_attributes(&aside.id, &closed).await?,
            Answer::UseKde => {
                let value = ring.value(&aside.id).await?;
                let all = ring.items().await?;
                let mut here = false;
                for current in all.iter().filter(|i| item::same_place(&place, &i.attributes)) {
                    here = true;
                    let before = ring.value(&current.id).await?;
                    if before.bytes == value.bytes {
                        continue;
                    }
                    if !kept(ring, &all, &place, &before).await? {
                        ring.add(&current.label, &closed, &before).await?;
                    }
                    ring.set_value(&current.id, &value).await?;
                }
                if !here {
                    ring.add(&aside.label, &place, &value).await?;
                }
                ring.delete(&aside.id).await?;
            }
        }
    }
    Ok(())
}
