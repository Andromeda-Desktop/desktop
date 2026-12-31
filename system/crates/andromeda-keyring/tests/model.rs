//! Random runs of the import over fake stores that fail at any write: no value is ever lost, and what an app uses changes
//! only when the user says so.

#![allow(clippy::unwrap_used)]

use std::collections::HashMap;
use std::sync::Mutex;

use andromeda_keyring::import::{Answer, Item, Keyring, Source, answer, copy, questions};
use andromeda_keyring::item::{self, Attributes};
use andromeda_rt::secrets::{About, Error, Value};
use futures_util::FutureExt as _;
use futures_util::future::BoxFuture;
use zbus::{ObjectPath, OwnedObjectPath};

struct Store {
    items: Vec<(Item, Value)>,
    next: u32,
    /// Writes left before the store fails as a crash would.
    fuel: u32,
}

struct Fake(Mutex<Store>);

impl Fake {
    fn new(items: &[(Attributes, &str)]) -> Self {
        let fake = Self(Mutex::new(Store { items: Vec::new(), next: 0, fuel: u32::MAX }));
        for (attributes, value) in items {
            fake.put("label", attributes, &text(value)).unwrap();
        }
        fake
    }

    fn put(&self, label: &str, at: &Attributes, value: &Value) -> Result<OwnedObjectPath, Error> {
        let mut store = self.write()?;
        store.next += 1;
        let id: OwnedObjectPath = ObjectPath::try_from(format!("/i/{}", store.next)).unwrap().into();
        let about = About { label: label.into(), attributes: at.clone(), modified: u64::from(store.next) };
        store.items.push((Item { id: id.clone(), about }, value.clone()));
        Ok(id)
    }

    fn write(&self) -> Result<std::sync::MutexGuard<'_, Store>, Error> {
        let mut store = self.0.lock().unwrap();
        store.fuel = store.fuel.checked_sub(1).ok_or(Error::NotSaved)?;
        Ok(store)
    }

    fn values(&self) -> Vec<Vec<u8>> {
        let mut all: Vec<_> = self.0.lock().unwrap().items.iter().map(|(_, v)| v.bytes.clone()).collect();
        all.sort();
        all
    }

    /// The values whose app looks at `place` outside KDE.
    fn moved_to(&self, place: &Attributes) -> Vec<Vec<u8>> {
        let store = self.0.lock().unwrap();
        let there = |i: &Item| item::target(&i.about.attributes).is_some_and(|t| item::same_place(place, &t));
        store.items.iter().filter(|(i, _)| there(i)).map(|(_, v)| v.bytes.clone()).collect()
    }

    fn at(&self, place: &Attributes) -> Vec<Vec<u8>> {
        let store = self.0.lock().unwrap();
        store
            .items
            .iter()
            .filter(|(i, _)| item::same_place(place, &i.about.attributes))
            .map(|(_, v)| v.bytes.clone())
            .collect()
    }
}

impl Source for Fake {
    fn items(&self) -> BoxFuture<'_, Result<Vec<Item>, Error>> {
        async { Ok(self.0.lock().unwrap().items.iter().map(|(i, _)| i.clone()).collect()) }.boxed()
    }

    fn value<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<Value, Error>> {
        async { Ok(self.0.lock().unwrap().items.iter().find(|(i, _)| i.id == *id).unwrap().1.clone()) }.boxed()
    }
}

impl Keyring for Fake {
    fn add<'a>(
        &'a self,
        label: &'a str,
        at: &'a Attributes,
        value: &'a Value,
    ) -> BoxFuture<'a, Result<OwnedObjectPath, Error>> {
        async move { self.put(label, at, value) }.boxed()
    }

    fn set_value<'a>(&'a self, id: &'a OwnedObjectPath, value: &'a Value) -> BoxFuture<'a, Result<(), Error>> {
        async move {
            self.write()?.items.iter_mut().find(|(i, _)| i.id == *id).unwrap().1 = value.clone();
            Ok(())
        }
        .boxed()
    }

    fn set_attributes<'a>(&'a self, id: &'a OwnedObjectPath, to: &'a Attributes) -> BoxFuture<'a, Result<(), Error>> {
        async move {
            self.write()?.items.iter_mut().find(|(i, _)| i.id == *id).unwrap().0.about.attributes.clone_from(to);
            Ok(())
        }
        .boxed()
    }

    fn delete<'a>(&'a self, id: &'a OwnedObjectPath) -> BoxFuture<'a, Result<(), Error>> {
        async move {
            self.write()?.items.retain(|(i, _)| i.id != *id);
            Ok(())
        }
        .boxed()
    }
}

fn text(value: &str) -> Value {
    Value { bytes: value.into(), content_type: "text/plain".into() }
}

fn of(pairs: &[(&str, &str)]) -> Attributes {
    pairs.iter().map(|(k, v)| ((*k).to_owned(), (*v).to_owned())).collect()
}

fn kde_key(product: &str) -> Attributes {
    of(&[("server", &format!("{product} Keys")), ("user", &format!("{product} Safe Storage"))])
}

/// xorshift: the same runs every time.
struct Dice(u64);

impl Dice {
    fn roll(&mut self, sides: usize) -> usize {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        usize::try_from(self.0 % sides as u64).unwrap()
    }
}

#[tokio::test]
async fn no_run_loses_a_value_or_changes_one_unasked() {
    let kde =
        [kde_key("Chrome"), of(&[("application", "chrome")]), kde_key("Slack"), of(&[("service", "gh")]), of(&[])];
    let here = [
        of(&[("application", "chrome"), ("xdg:schema", "chrome_libsecret_os_crypt_password_v2")]),
        of(&[("application", "Slack")]),
        of(&[("service", "gh"), ("xdg:schema", "org.freedesktop.Secret.Generic")]),
        of(&[("service", "other")]),
    ];
    let values = ["a", "b", "c"];
    let mut dice = Dice(0x9e37_79b9_7f4a_7c15);
    for _ in 0..4000 {
        let mut pick = |from: &[Attributes]| -> Vec<(Attributes, &str)> {
            let mut some: Vec<_> = from.iter().map(|a| (a.clone(), values[dice.roll(3)])).collect();
            some.retain(|_| dice.roll(3) > 0);
            some
        };
        let (from, ring) = (Fake::new(&pick(&kde)), Fake::new(&pick(&here)));
        let (old, first) = (from.values(), ring.values());
        let places: Vec<_> =
            from.items().await.unwrap().iter().filter_map(|i| item::target(&i.about.attributes)).collect();
        let mut used: HashMap<usize, _> = places.iter().map(|p| ring.at(p)).enumerate().collect();
        used.retain(|_, v| !v.is_empty());

        // Runs that stop at any write, then one that does not.
        for _ in 0..dice.roll(4) {
            ring.0.lock().unwrap().fuel = u32::try_from(dice.roll(6)).unwrap();
            let _ = copy(&from, &ring).await;
        }
        ring.0.lock().unwrap().fuel = u32::MAX;
        copy(&from, &ring).await.unwrap();
        for (place, before) in &used {
            assert_eq!(ring.at(&places[*place]), *before, "an app's own value changed before the user was asked");
        }
        for place in &places {
            assert_eq!(ring.at(place).len(), 1, "an app finds two values, or none");
        }
        let count = ring.values().len();
        copy(&from, &ring).await.unwrap();
        assert_eq!(ring.values().len(), count, "a second copy added something");

        let given = if dice.roll(2) == 0 { Answer::KeepCurrent } else { Answer::UseOther };
        for _ in 0..dice.roll(4) {
            ring.0.lock().unwrap().fuel = u32::try_from(dice.roll(6)).unwrap();
            let _ = answer(&ring, &questions(&ring).await.unwrap(), given).await;
        }
        ring.0.lock().unwrap().fuel = u32::MAX;
        answer(&ring, &questions(&ring).await.unwrap(), given).await.unwrap();
        assert!(questions(&ring).await.unwrap().is_empty(), "the user is asked again");

        assert_eq!(from.values(), old, "KWallet changed");
        let now = ring.values();
        for value in first {
            assert!(now.contains(&value), "a value of this keyring is gone");
        }
        for (i, value) in &from.0.lock().unwrap().items {
            assert!(i.about.attributes.is_empty() || now.contains(&value.bytes), "a value from KWallet did not arrive");
        }
        for (i, place) in places.iter().enumerate() {
            let found = ring.at(place);
            assert_eq!(found.len(), 1);
            match (given, used.get(&i)) {
                (Answer::KeepCurrent, Some(before)) => assert_eq!(found, *before),
                (Answer::KeepCurrent, None) | (Answer::UseOther, _) => {
                    assert!(from.moved_to(place).contains(&found[0]), "the app does not get a value from KDE");
                }
            }
        }
    }
}

#[tokio::test]
async fn the_answer_decides_what_the_app_finds() {
    let chrome = of(&[("application", "chrome"), ("xdg:schema", "chrome_libsecret_os_crypt_password_v2")]);
    for (given, found) in [(Answer::KeepCurrent, "new"), (Answer::UseOther, "old")] {
        let (from, ring) = (Fake::new(&[(kde_key("Chrome"), "old")]), Fake::new(&[(chrome.clone(), "new")]));
        copy(&from, &ring).await.unwrap();
        answer(&ring, &questions(&ring).await.unwrap(), given).await.unwrap();
        assert_eq!(ring.at(&chrome), [found.as_bytes()]);
        assert_eq!(ring.values(), [b"new".to_vec(), b"old".to_vec()]);
    }
}

/// `KWallet` can hold the key from KDE and one Chrome saved while `KWallet` kept the shared name elsewhere.
#[tokio::test]
async fn of_two_values_in_kwallet_the_one_the_app_saved_last_comes_first() {
    let chrome = of(&[("application", "chrome")]);
    let mail = of(&[("service", "mail")]);
    let from = Fake::new(&[
        (chrome.clone(), "saved here"),
        (mail.clone(), "older"),
        (mail.clone(), "newer"),
        (kde_key("Chrome"), "from kde"),
    ]);
    let ring = Fake::new(&[]);
    copy(&from, &ring).await.unwrap();
    assert_eq!((ring.at(&chrome), ring.at(&mail)), (vec![b"saved here".to_vec()], vec![b"newer".to_vec()]));

    let ring = Fake::new(&[(chrome.clone(), "current")]);
    copy(&from, &ring).await.unwrap();
    answer(&ring, &questions(&ring).await.unwrap(), Answer::UseOther).await.unwrap();
    assert_eq!(ring.at(&chrome), [b"saved here"]);
    assert_eq!(ring.values().len(), 5);
}
