//! Where an item belongs: what its app searches for.

use std::collections::{BTreeMap, HashMap};

pub use andromeda_rt::secrets::Attributes;

const SCHEMA: &str = "xdg:schema";
const APPLICATION: &str = "application";
/// GNOME Keyring gives this one to an item saved without a schema.
const NO_SCHEMA: &str = "org.freedesktop.Secret.Generic";
/// Chromium's key for its saved sign-ins (`components/os_crypt`, `freedesktop_secret_key_provider.h`).
const BROWSER_KEY: &str = "chrome_libsecret_os_crypt_password_v2";
/// The schema of a value kept beside the one its app uses.
const SET_ASIDE: &str = "dev.andromeda.SetAside";
const FOR: &str = "andromeda:for";
const QUESTION: &str = "andromeda:question";
/// The apps' own names where they are not the name before " Safe Storage"; an Electron app uses that name as it is.
const BROWSERS: [(&str, &str); 3] = [("Chrome", "chrome"), ("Chromium", "chromium"), ("Brave", "brave")];

/// The product of a key saved through KWallet's own interface: folder "Chrome Keys", entry "Chrome Safe Storage".
fn kde_product(attributes: &Attributes) -> Option<&str> {
    let product = attributes.get("user")?.strip_suffix(" Safe Storage")?;
    (attributes.get("server")?.strip_suffix(" Keys")? == product && !product.is_empty()).then_some(product)
}

/// The app of a browser or Electron key, which that app finds by its name alone.
fn key_of(attributes: &Attributes) -> Option<&str> {
    (attributes.get(SCHEMA)? == BROWSER_KEY).then(|| attributes.get(APPLICATION).map(String::as_str)).flatten()
}

/// The attributes the app searches for outside KDE. `None`: no app could find the item.
pub fn target(attributes: &Attributes) -> Option<Attributes> {
    if let Some(product) = kde_product(attributes) {
        let app = BROWSERS.iter().find(|(name, _)| *name == product).map_or(product, |(_, app)| app);
        return Some(HashMap::from([(SCHEMA.into(), BROWSER_KEY.into()), (APPLICATION.into(), app.into())]));
    }
    let plain = without_generic(attributes);
    (!plain.is_empty()).then_some(plain)
}

fn without_generic(attributes: &Attributes) -> Attributes {
    attributes.iter().filter(|(k, v)| !(*k == SCHEMA && *v == NO_SCHEMA)).map(|(k, v)| (k.clone(), v.clone())).collect()
}

/// The schema when an app may ask for it. A browser looks for its key without one.
fn kind(attributes: &Attributes) -> Option<&String> {
    attributes.get(SCHEMA).filter(|s| *s != NO_SCHEMA && *s != BROWSER_KEY)
}

/// Whether one search of an app finds both.
pub fn same_place(a: &Attributes, b: &Attributes) -> bool {
    let within = |a: &Attributes, b: &Attributes| a.iter().all(|(k, v)| k == SCHEMA || b.get(k) == Some(v));
    if [a, b].iter().any(|i| i.get(SCHEMA).is_some_and(|s| s == SET_ASIDE)) || !within(a, b) || !within(b, a) {
        return false;
    }
    match (kind(a), kind(b)) {
        (Some(a), Some(b)) => a == b,
        (None, _) | (_, None) => true,
    }
}

/// The desktop's own secrets have no answer a person could give.
fn ours(target: &Attributes) -> bool {
    target.get(SCHEMA).is_some_and(|s| s == "dev.andromeda.Secret" || s == "dev.noctalia.Secret")
}

/// What the user calls it in a question.
pub fn name(target: &Attributes, label: &str) -> String {
    match key_of(target) {
        Some(app) => BROWSERS.iter().find(|(_, a)| *a == app).map_or(app, |(name, _)| name).to_owned(),
        None => label.to_owned(),
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Question {
    Open,
    Closed,
}

impl Question {
    fn word(self) -> &'static str {
        match self {
            Self::Open => "open",
            Self::Closed => "closed",
        }
    }

    pub fn about(target: &Attributes) -> Self {
        if ours(target) { Self::Closed } else { Self::Open }
    }
}

/// The attributes of a value kept beside the one at `target`.
pub fn set_aside(target: &Attributes, question: Question) -> Attributes {
    let place: BTreeMap<_, _> = target.iter().collect();
    // Text keys and values always make JSON.
    let place = serde_json::to_string(&place).unwrap_or_default();
    HashMap::from([(SCHEMA.into(), SET_ASIDE.into()), (FOR.into(), place), (QUESTION.into(), question.word().into())])
}

/// The place a set-aside value belongs to, and whether the user still has to say.
pub fn aside_for(attributes: &Attributes) -> Option<(Attributes, Question)> {
    if attributes.get(SCHEMA)? != SET_ASIDE {
        return None;
    }
    let place = serde_json::from_str(attributes.get(FOR)?).ok()?;
    let open = attributes.get(QUESTION).is_some_and(|q| q == Question::Open.word());
    Some((place, if open { Question::Open } else { Question::Closed }))
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    fn of(pairs: &[(&str, &str)]) -> Attributes {
        pairs.iter().map(|(k, v)| ((*k).to_owned(), (*v).to_owned())).collect()
    }

    fn kde(product: &str) -> Attributes {
        of(&[
            ("server", &format!("{product} Keys")),
            ("user", &format!("{product} Safe Storage")),
            ("type", "plaintext"),
            (SCHEMA, "org.qt.keychain"),
        ])
    }

    #[test]
    fn a_key_saved_on_kde_goes_where_its_app_looks() {
        for (product, app) in [("Chrome", "chrome"), ("Chromium", "chromium"), ("Brave", "brave"), ("Slack", "Slack")] {
            let target = target(&kde(product)).unwrap();
            assert_eq!(target[APPLICATION], app);
            assert!(same_place(&target, &of(&[(APPLICATION, app), (SCHEMA, BROWSER_KEY)])));
            assert_eq!(name(&target, "x"), product);
        }
    }

    #[test]
    fn other_items_keep_their_attributes() {
        let mail = of(&[("server", "Mail Keys"), ("user", "me"), (SCHEMA, "org.qt.keychain")]);
        assert_eq!(target(&mail).unwrap(), mail);
        assert_eq!(target(&of(&[(SCHEMA, NO_SCHEMA)])), None);
        let bare = of(&[("service", "gh")]);
        assert!(same_place(&target(&bare).unwrap(), &of(&[("service", "gh"), (SCHEMA, NO_SCHEMA)])));
        assert!(!same_place(&bare, &of(&[("service", "gh"), ("user", "me")])));
        let typed = |schema| of(&[("service", "gh"), (SCHEMA, schema)]);
        assert!(same_place(&bare, &typed("one")) && same_place(&typed("one"), &bare));
        assert!(!same_place(&typed("one"), &typed("two")));
    }

    #[test]
    fn a_value_set_aside_names_its_place_and_no_app_finds_it() {
        let place = target(&kde("Chrome")).unwrap();
        for question in [Question::Open, Question::Closed] {
            let aside = set_aside(&place, question);
            assert_eq!(aside_for(&aside), Some((place.clone(), question)));
            assert!(!same_place(&place, &aside));
        }
    }
}
