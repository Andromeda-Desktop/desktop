//! The copy and the answer. Each step leaves every value readable, so a stop at any point loses none, and a second run
//! goes on from there.

use std::cmp::Reverse;

use andromeda_rt::secrets::{About, Error, SecretService, Value};
use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use zbus::OwnedObjectPath;

use crate::item::{self, Aside, Attributes, Question};

#[derive(Clone, Debug)]
pub struct Item {
    pub id: OwnedObjectPath,
    pub about: About,
}

impl Item {
    fn at(&self, place: &Attributes) -> bool {
        item::same_place(place, &self.about.attributes)
    }

    fn aside(&self) -> Option<Aside> {
        Aside::read(&self.about.attributes)
    }

    fn kept_for(&self, place: &Attributes) -> bool {
        self.aside().is_some_and(|a| item::same_place(place, &a.place))
    }
}

/// Where passwords are read from. It has no call that writes.
pub trait Source: Send + Sync {
    fn items(&self) -> BoxFuture<'_, Result<Vec<Item>, Error>>;
    fn value<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<Value, Error>>;
}

/// The keyring the apps use.
pub trait Keyring: Source {
    /// The items in use at `place` now.
    fn at<'a>(&'a self, place: &'a Attributes) -> BoxFuture<'a, Result<Vec<Item>, Error>>;
    fn add<'a>(
        &'a self,
        label: &'a str,
        at: &'a Attributes,
        value: &'a Value,
    ) -> BoxFuture<'a, Result<OwnedObjectPath, Error>>;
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
                    let about = self.service.about(&id).await?;
                    all.push(Item { id, about });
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
    fn at<'a>(&'a self, place: &'a Attributes) -> BoxFuture<'a, Result<Vec<Item>, Error>> {
        async move {
            let (service, collection) = (&self.0.service, &self.0.paths[0]);
            let (mut found, locked) = service.search(&item::search(place)).await?;
            found.extend(locked);
            found.retain(|id| id.strip_prefix(collection.as_str()).is_some_and(|rest| rest.starts_with('/')));
            let mut items = Vec::new();
            for id in found {
                let about = service.about(&id).await?;
                items.push(Item { id, about });
            }
            items.retain(|i| i.at(place));
            Ok(items)
        }
        .boxed()
    }

    fn add<'a>(
        &'a self,
        label: &'a str,
        at: &'a Attributes,
        value: &'a Value,
    ) -> BoxFuture<'a, Result<OwnedObjectPath, Error>> {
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

/// Whether one of `items` holds `value`.
async fn holds(ring: &dyn Keyring, items: impl Iterator<Item = &Item>, value: &Value) -> Result<bool, Error> {
    for item in items {
        if ring.value(&item.id).await?.bytes == value.bytes {
            return Ok(true);
        }
    }
    Ok(false)
}

/// Adds what `ring` lacks. A value that differs from the one in use is set aside, never put over it.
pub async fn copy(from: &dyn Source, ring: &dyn Keyring) -> Result<Report, Error> {
    let mut report = Report::default();
    let mut old = from.items().await?;
    // An app gets the first for its place. The time alone misleads: KWallet may give an old entry the whole wallet's.
    old.sort_by_key(|i| (item::from_kde_program(&i.about.attributes), Reverse(i.about.modified)));
    let mut asides = ring.items().await?;
    asides.retain(|i| i.aside().is_some());
    let mut added = Vec::new();
    for (rank, old) in old.into_iter().enumerate() {
        let Some(place) = item::target(&old.about.attributes) else {
            report.skipped += 1;
            continue;
        };
        let value = from.value(&old.id).await?;
        if value.bytes.is_empty() {
            report.skipped += 1;
            continue;
        }
        let label = item::name(&place, &old.about.label);
        let question = Question::about(&place);
        let aside = Aside { place, question, rank };
        let used = ring.at(&aside.place).await?;
        if used.is_empty() {
            let id = ring.add(&label, &aside.place, &value).await?;
            give_way(ring, &id, &aside).await?;
            added.push((id, aside));
            report.added += 1;
        } else if holds(ring, used.iter(), &value).await? {
            report.already_there += 1;
        } else {
            if !holds(ring, asides.iter().filter(|i| i.kept_for(&aside.place)), &value).await? {
                let attributes = aside.attributes();
                let id = ring.add(&label, &attributes, &value).await?;
                asides.push(Item { id, about: About { label, attributes, modified: old.about.modified } });
            }
            report.set_aside += 1;
        }
    }
    for (id, aside) in &added {
        give_way(ring, id, aside).await?;
    }
    Ok(report)
}

/// An app that looked before the item `id` came may save its own value after: that one is in use then.
async fn give_way(ring: &dyn Keyring, id: &OwnedObjectPath, aside: &Aside) -> Result<(), Error> {
    let (ours, theirs): (Vec<_>, Vec<_>) = ring.at(&aside.place).await?.into_iter().partition(|i| i.id == *id);
    if ours.is_empty() || theirs.is_empty() {
        return Ok(());
    }
    if holds(ring, theirs.iter(), &ring.value(id).await?).await? {
        return ring.delete(id).await;
    }
    ring.set_attributes(id, &aside.attributes()).await
}

/// The items the user still has to choose for, the one to use instead first.
pub async fn questions(ring: &dyn Keyring) -> Result<Vec<(Item, Aside)>, Error> {
    let all = ring.items().await?.into_iter();
    let mut open: Vec<_> = all.filter_map(|i| i.aside().map(|a| (i, a))).collect();
    open.retain(|(_, a)| a.question == Question::Open);
    open.sort_by_key(|(_, a)| a.rank);
    Ok(open)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Answer {
    KeepCurrent,
    UseOther,
}

/// Carries out the answer for `asked`. The value the user did not choose stays, set aside.
pub async fn answer(ring: &dyn Keyring, asked: &[(Item, Aside)], answer: Answer) -> Result<(), Error> {
    let first = |n: usize| !asked[..n].iter().any(|(_, a)| item::same_place(&a.place, &asked[n].1.place));
    let (chosen, rest): (Vec<_>, Vec<_>) =
        asked.iter().enumerate().partition(|(n, _)| answer == Answer::UseOther && first(*n));
    // Closed before the chosen one is used, so a stop in between leaves no question about a value it was chosen over.
    for (_, (item, aside)) in rest {
        ring.set_attributes(&item.id, &Aside { question: Question::Closed, ..aside.clone() }.attributes()).await?;
    }
    for (_, (item, aside)) in chosen {
        use_instead(ring, item, aside).await?;
    }
    Ok(())
}

async fn use_instead(ring: &dyn Keyring, item: &Item, aside: &Aside) -> Result<(), Error> {
    let value = ring.value(&item.id).await?;
    let all = ring.items().await?;
    let mut here = false;
    for current in all.iter().filter(|i| i.at(&aside.place)) {
        here = true;
        let before = ring.value(&current.id).await?;
        if before.bytes == value.bytes {
            continue;
        }
        if !holds(ring, all.iter().filter(|i| i.kept_for(&aside.place)), &before).await? {
            let closed = Aside { question: Question::Closed, ..aside.clone() };
            ring.add(&current.about.label, &closed.attributes(), &before).await?;
        }
        ring.set_value(&current.id, &value).await?;
    }
    if !here {
        ring.add(&item.about.label, &aside.place, &value).await?;
    }
    ring.delete(&item.id).await
}
