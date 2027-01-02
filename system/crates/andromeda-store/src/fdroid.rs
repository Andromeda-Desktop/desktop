//! Android apps from F-Droid and from catalogues of its kind that the user adds. A catalogue's key signs a small entry, the entry names the catalogue by its checksum, and the catalogue names
//! each app file by its own: nothing is used that this chain does not reach. The whole catalogue comes once; after that
//! only what changed. <https://f-droid.org/docs/Security_Model/>

use std::collections::{BTreeMap, HashMap};
use std::fs::{self, File};
use std::io::{BufWriter, Cursor, ErrorKind, Read, Seek, Write};
use std::os::unix::fs::FileExt;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{RecvTimeoutError, sync_channel};
use std::time::{Duration, Instant, SystemTime};

use anyhow::{Context, Result, bail, ensure};
use base64::Engine as _;
use base64::engine::general_purpose::STANDARD as BASE64;
use flate2::read::GzDecoder;
use serde::{Deserialize, Serialize};
use serde_json::value::RawValue;
use sha2::{Digest as _, Sha256};

use andromeda_rt::proxy;

use crate::android::Signed;
use crate::android::valid_package;
use crate::catalogue::{App, Catalogue, fit};
use crate::flatpak::Failure;
use crate::queue::ANDROID;
use crate::web;

pub const REPO: &str = "https://f-droid.org/repo";
/// The SHA-256 fingerprint of F-Droid's certificate, as its site gives it.
const FINGERPRINT: &str = "43238d512c1e5eb2d6569f4a3afbf5523418b82e0a3ed1552770abb9a9c9ccab";
/// The Android version droiduin is: Android 15.
const SDK: i64 = 35;
const MAX_ENTRY: u64 = 1 << 20;
const MAX_INDEX: u64 = 512 << 20;
const MAX_APP: u64 = 8 << 30;
const ENTRY_TIME: Duration = Duration::from_secs(30);
const INDEX_TIME: Duration = Duration::from_secs(15 * 60);
const APP_TIME: Duration = Duration::from_secs(4 * 3600);
/// Nothing comes for so long: the network is gone.
const STALL: Duration = Duration::from_secs(60);
const LOOK: Duration = Duration::from_millis(100);

/// By language, as "de-DE".
type Words = BTreeMap<String, String>;

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Remote {
    /// Its path under the repository, with a "/" before it.
    pub name: String,
    #[serde(default)]
    pub sha256: String,
    #[serde(default)]
    pub size: u64,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct Metadata {
    name: Words,
    summary: Words,
    description: Words,
    icon: BTreeMap<String, Remote>,
    screenshots: Screenshots,
    categories: Vec<String>,
    license: String,
    author_name: String,
    web_site: String,
    source_code: String,
    issue_tracker: String,
    preferred_signer: String,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
struct Screenshots {
    phone: BTreeMap<String, Vec<Remote>>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct Version {
    /// Milliseconds since 1970.
    added: i64,
    file: Remote,
    manifest: Manifest,
    anti_features: BTreeMap<String, Words>,
    whats_new: Words,
    /// Empty for a version everybody gets; else "Beta" and the like.
    release_channels: Vec<String>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct Manifest {
    version_name: String,
    version_code: i64,
    uses_sdk: UsesSdk,
    nativecode: Vec<String>,
    signer: Signer,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
struct UsesSdk {
    min_sdk_version: i64,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
struct Signer {
    sha256: Vec<String>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
struct Package {
    metadata: Metadata,
    versions: BTreeMap<String, Version>,
}

/// What is kept of the catalogue: of each app the keys above, in the user's languages. A difference fits this as it fits
/// the whole, because it is a merge of keys. One app at a time is unpacked: all of them take ten times the file's size.
#[derive(Deserialize)]
struct Kept<'a> {
    /// What the catalogue calls itself.
    name: Option<String>,
    /// F-Droid's own number of this state, in milliseconds since 1970.
    timestamp: i64,
    languages: Vec<String>,
    #[serde(borrow)]
    packages: BTreeMap<String, &'a RawValue>,
}

/// What a catalogue says of itself.
#[derive(Default, Deserialize)]
#[serde(default)]
struct About {
    name: Words,
}

#[derive(Debug, Deserialize)]
struct Entry {
    timestamp: i64,
    index: Remote,
    /// From an older state, by its number, to this one.
    #[serde(default)]
    diffs: BTreeMap<String, Remote>,
}

/// The version of an app that an install brings.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Offer {
    pub package: String,
    pub version: String,
    pub code: i64,
    pub file: Remote,
    /// SHA-256 of the certificates it is signed with.
    pub signers: Vec<String>,
    /// Its code is made for a phone's processor.
    pub phone_only: bool,
    /// What F-Droid warns of, as `Tracking` or `NonFreeNet`.
    pub warnings: Vec<String>,
    /// The address of the catalogue it is from.
    pub from: String,
}

impl Offer {
    /// Whether it is a newer version of the app here that Android lets take its place.
    pub fn updates(&self, here: &Signed) -> bool {
        self.code > here.code && self.same_maker(here)
    }

    /// Whether it is the app here, signed by the same people.
    fn same_maker(&self, here: &Signed) -> bool {
        let sorted = |signers: &[String]| {
            let mut signers: Vec<_> = signers.iter().map(|s| s.to_ascii_lowercase()).collect();
            signers.sort();
            signers
        };
        self.package == here.package && !here.signers.is_empty() && sorted(&self.signers) == sorted(&here.signers)
    }
}

/// What the app's own page shows beside the keys of `App`.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Details {
    /// In F-Droid's own small set of HTML.
    pub description: String,
    pub news: String,
    pub pictures: Vec<String>,
    /// (what it is, address)
    pub links: Vec<(&'static str, String)>,
}

/// The catalogue as the store uses it: what lists and installs need. The rest of an app is read from the disk when its
/// page opens.
#[derive(Debug, Default)]
pub struct Apps {
    /// The apps that run here, with `apk/` before the package as an id.
    pub catalogue: Catalogue,
    /// By id, F-Droid's before those of the user's own catalogues.
    listed: HashMap<String, Vec<Listed>>,
    /// The files this was read from, also when newer ones have taken their place.
    files: Vec<File>,
    languages: Vec<String>,
    /// (address, what it calls itself, apps) of each catalogue.
    pub from: Vec<(String, String, usize)>,
}

/// An app in one of the catalogues.
#[derive(Clone, Debug)]
pub struct Listed {
    pub offer: Offer,
    /// Where the icon is, or "".
    pub icon: String,
    /// Which of the files has the rest, where in it, and its length.
    file: usize,
    page: (u64, usize),
}

/// A catalogue the user added.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Added {
    pub address: String,
    /// SHA-256 of the certificate its entry is signed with, in lower case.
    pub fingerprint: String,
}

impl Added {
    /// From the link such a catalogue gives: `https://<host>/…/repo?fingerprint=<hex>`, also as `fdroidrepos://`.
    /// Without the fingerprint nobody could tell its files from another's.
    pub fn parse(link: &str) -> Result<Self> {
        let refused = |why: &str| Failure::error("link", format!("{why}: {link}"));
        let link = link.trim();
        let rest = link.strip_prefix("https://").or_else(|| link.strip_prefix("fdroidrepos://"));
        let rest = rest.ok_or_else(|| refused("not an https address"))?;
        let (place, query) = rest.split_once('?').unwrap_or((rest, ""));
        let place = place.trim_end_matches('/');
        let plain = |c: char| c.is_ascii_alphanumeric() || "-._~/:%+".contains(c);
        let host = place.split('/').next().unwrap_or_default();
        if host.is_empty() || !place.chars().all(plain) || place.split('/').any(|part| part == "..") {
            return Err(refused("not an address"));
        }
        let named = query.split('&').find_map(|pair| {
            let (key, value) = pair.split_once('=')?;
            key.eq_ignore_ascii_case("fingerprint").then(|| value.to_ascii_lowercase())
        });
        let fingerprint = named.ok_or_else(|| Failure::error("fingerprint", format!("no fingerprint: {link}")))?;
        if fingerprint.len() != 64 || !fingerprint.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(refused("not a fingerprint"));
        }
        Ok(Self { address: format!("https://{place}"), fingerprint })
    }

    fn file() -> Result<PathBuf> {
        Ok(crate::updates::Notes::file()?.with_file_name("catalogues.json"))
    }

    /// Those of this user. Blocking.
    pub fn all() -> Result<Vec<Self>> {
        let file = Self::file()?;
        match fs::read(&file) {
            Ok(bytes) => serde_json::from_slice(&bytes).with_context(|| file.display().to_string()),
            Err(e) if e.kind() == ErrorKind::NotFound => Ok(Vec::new()),
            Err(e) => Err(e).with_context(|| file.display().to_string()),
        }
    }

    /// Blocking.
    pub fn keep(all: &[Self]) -> Result<()> {
        let file = Self::file()?;
        let dir = file.parent().context("no folder")?;
        fs::create_dir_all(dir)?;
        let mut part = tempfile::NamedTempFile::new_in(dir)?;
        serde_json::to_writer(&mut part, all)?;
        part.persist(&file)?;
        Ok(())
    }
}

/// An app file and its catalogue from `base`, kept in `dir`.
pub struct Repository {
    base: String,
    dir: PathBuf,
    languages: Vec<String>,
    fingerprint: String,
    open: fn(&[u8], &str) -> Result<Vec<u8>>,
}

fn sha256(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}

fn network(e: impl std::fmt::Display) -> anyhow::Error {
    Failure::error("network", e.to_string())
}

/// One DER value: its tag, what is in it, the whole of it, and what comes after.
type Der<'a> = (u8, &'a [u8], &'a [u8], &'a [u8]);

fn der(bytes: &[u8]) -> Option<Der<'_>> {
    let (tag, first) = (*bytes.first()?, *bytes.get(1)?);
    let (head, length) = if first < 0x80 {
        (2, usize::from(first))
    } else {
        let count = usize::from(first & 0x7f);
        let long = bytes.get(2..2 + count).filter(|_| (1..=4).contains(&count))?;
        (2 + count, long.iter().fold(0, |all, byte| all << 8 | usize::from(*byte)))
    };
    let end = head.checked_add(length)?;
    Some((tag, bytes.get(head..end)?, bytes.get(..end)?, bytes.get(end..)?))
}

/// What is in the value with `tag` that `bytes` starts with, and what comes after it.
fn inside(bytes: &[u8], tag: u8) -> Option<(&[u8], &[u8])> {
    der(bytes).filter(|(is, ..)| *is == tag).map(|(_, content, _, rest)| (content, rest))
}

const SEQUENCE: u8 = 0x30;
const SET: u8 = 0x31;
/// `[0]` of a structure.
const FIRST: u8 = 0xa0;

/// The RSA key of the certificate with `fingerprint` in a `PKCS#7` signature, and the signature.
fn key_and_signature<'a>(block: &'a [u8], fingerprint: &str) -> Option<(&'a [u8], &'a [u8])> {
    let skip = |bytes: &'a [u8]| der(bytes).map(|(.., rest)| rest);
    let content = skip(inside(block, SEQUENCE)?.0)?;
    let signed = inside(inside(content, FIRST)?.0, SEQUENCE)?.0;
    let (mut certificates, mut rest) = inside(skip(skip(skip(signed)?)?)?, FIRST)?;
    let certificate = loop {
        let (_, content, whole, more) = der(certificates)?;
        if sha256(whole) == fingerprint {
            break content;
        }
        certificates = more;
    };
    let mut about = inside(certificate, SEQUENCE)?.0;
    if der(about)?.0 == FIRST {
        about = skip(about)?;
    }
    // After the number, the algorithm, the issuer, the dates and the subject.
    let about = (0..5).try_fold(about, |bytes, _| skip(bytes))?;
    let bits = inside(skip(inside(about, SEQUENCE)?.0)?, 0x03)?.0;
    let key = bits.strip_prefix(&[0])?;

    if der(rest)?.0 == 0xa1 {
        rest = skip(rest)?;
    }
    let by = inside(inside(rest, SET)?.0, SEQUENCE)?.0;
    let after = skip(skip(skip(by)?)?)?;
    // One that signs attributes instead of the list itself has them here; no catalogue does.
    let signature = inside(skip(Some(after).filter(|a| der(a).is_some_and(|d| d.0 == SEQUENCE))?)?, 0x04)?.0;
    Some((key, signature))
}

/// `entry.json` of a jar that the key of the certificate with `fingerprint` signed.
fn signed_entry(jar: &[u8], fingerprint: &str) -> Result<Vec<u8>> {
    let mut jar = zip::ZipArchive::new(Cursor::new(jar)).context("the catalogue's entry is not a jar")?;
    let named = |end: &str| {
        let names = jar.file_names().filter_map(std::result::Result::ok);
        let mut found = names.filter(|n| n.starts_with("META-INF/") && n.ends_with(end));
        let name = found.next().map(String::from);
        name.filter(|_| found.next().is_none())
            .with_context(|| format!("the catalogue's entry has no single {end} file"))
    };
    let (list, block) = (named(".SF")?, named(".RSA")?);
    let mut read = |name: &str| -> Result<Vec<u8>> {
        let mut bytes = Vec::new();
        jar.by_name(name).with_context(|| name.to_owned())?.take(MAX_ENTRY).read_to_end(&mut bytes)?;
        Ok(bytes)
    };
    let (list, block) = (read(&list)?, read(&block)?);
    let (manifest, entry) = (read("META-INF/MANIFEST.MF")?, read("entry.json")?);

    let (key, signature) = key_and_signature(&block, fingerprint)
        .context("the entry has no signature of this fingerprint's certificate")?;
    let key = ring::signature::UnparsedPublicKey::new(&ring::signature::RSA_PKCS1_2048_8192_SHA256, key);
    key.verify(&list, signature).ok().context("the catalogue's entry is not signed with its key")?;
    let says = |text: &[u8], key: &str, of: &[u8]| {
        let wanted = format!("{key}: {}", BASE64.encode(Sha256::digest(of)));
        String::from_utf8_lossy(text).lines().filter(|line| line.starts_with(key)).eq([wanted.as_str()])
    };
    ensure!(says(&list, "SHA-256-Digest-Manifest", &manifest), "the catalogue's entry was changed: its manifest");
    let listed = String::from_utf8_lossy(&manifest);
    ensure!(
        listed.lines().filter(|line| line.starts_with("Name")).eq(["Name: entry.json"]),
        "the catalogue's entry: its list"
    );
    ensure!(says(&manifest, "SHA-256-Digest", &entry), "the catalogue's entry was changed");
    Ok(entry)
}

/// How well "de-DE" fits the user's languages; 0: not at all.
fn fits(language: &str, wanted: &[String]) -> usize {
    let base = language.split(['-', '_']).next().unwrap_or("");
    fit(language, wanted).max(fit(base, wanted))
}

fn best<'a, T>(words: &'a BTreeMap<String, T>, wanted: &[String]) -> Option<&'a T> {
    // Of two that fit alike the American one: it is the text the others were made from.
    words.iter().max_by_key(|(lang, _)| (fits(lang, wanted), *lang == "en-US")).map(|(_, word)| word)
}

fn text(words: &Words, wanted: &[String]) -> String {
    best(words, wanted).map(|text| text.trim().to_owned()).unwrap_or_default()
}

/// RFC 7396.
fn merge(into: &mut serde_json::Value, patch: serde_json::Value) {
    use serde_json::Value::{Null, Object};
    let Object(patch) = patch else {
        *into = patch;
        return;
    };
    if !into.is_object() {
        *into = Object(serde_json::Map::new());
    }
    let Object(into) = into else { return };
    for (key, value) in patch {
        if value == Null {
            into.remove(&key);
        } else {
            merge(into.entry(key).or_insert(Null), value);
        }
    }
}

impl Package {
    /// Without what nobody here reads; one language stays in any case.
    fn prune(&mut self, wanted: &[String]) {
        fn keep<T>(words: &mut BTreeMap<String, T>, wanted: &[String]) {
            if words.keys().any(|lang| fits(lang, wanted) > 0) {
                words.retain(|lang, _| fits(lang, wanted) > 0);
            }
        }
        let meta = &mut self.metadata;
        for words in [&mut meta.name, &mut meta.summary, &mut meta.description] {
            keep(words, wanted);
        }
        keep(&mut meta.icon, wanted);
        keep(&mut meta.screenshots.phone, wanted);
        // Only the newest version's news is ever shown.
        let newest = self.newest().map(|(v, _)| v.manifest.version_code);
        for version in self.versions.values_mut() {
            if newest == Some(version.manifest.version_code) {
                keep(&mut version.whats_new, wanted);
            } else {
                version.whats_new.clear();
            }
        }
    }

    /// The newest version that runs here, from the maker F-Droid prefers where it has more than one.
    fn newest(&self) -> Option<(&Version, bool)> {
        let preferred = &self.metadata.preferred_signer;
        let by = |v: &&Version| v.manifest.signer.sha256.contains(preferred);
        let any = self.versions.values().any(|v| by(&v));
        let here = if cfg!(target_arch = "aarch64") { "arm64-v8a" } else { std::env::consts::ARCH };
        let fitting = || {
            self.versions.values().filter(move |v| {
                (!any || by(v)) && v.release_channels.is_empty() && v.manifest.uses_sdk.min_sdk_version <= SDK
            })
        };
        let code = |v: &&Version| v.manifest.version_code;
        let own = |v: &&Version| v.manifest.nativecode.is_empty() || v.manifest.nativecode.iter().any(|c| c == here);
        let phone = |v: &&Version| v.manifest.nativecode.iter().any(|c| c == "arm64-v8a");
        let native = fitting().filter(own).max_by_key(code).map(|v| (v, false));
        native.or_else(|| fitting().filter(phone).max_by_key(code).map(|v| (v, true)))
    }

    fn offer(&self, name: &str, from: &str) -> Option<Offer> {
        let (version, phone_only) = self.newest()?;
        Some(Offer {
            package: name.to_owned(),
            version: version.manifest.version_name.clone(),
            code: version.manifest.version_code,
            file: version.file.clone(),
            signers: version.manifest.signer.sha256.clone(),
            phone_only,
            warnings: version.anti_features.keys().cloned().collect(),
            from: from.to_owned(),
        })
    }

    fn details(&self, wanted: &[String], from: &str) -> Details {
        let meta = &self.metadata;
        let links = [("homepage", &meta.web_site), ("source", &meta.source_code), ("bugtracker", &meta.issue_tracker)];
        let links = links.into_iter().filter(|(_, url)| url.starts_with("https://") || url.starts_with("http://"));
        Details {
            description: text(&meta.description, wanted),
            news: self.newest().map(|(v, _)| text(&v.whats_new, wanted)).unwrap_or_default(),
            pictures: best(&meta.screenshots.phone, wanted).into_iter().flatten().map(|f| address(from, f)).collect(),
            links: links.map(|(kind, url)| (kind, url.clone())).collect(),
        }
    }

    fn app(&self, package: &str, wanted: &[String]) -> Option<App> {
        let (version, _) = self.newest().filter(|_| valid_package(package))?;
        let meta = &self.metadata;
        let name = text(&meta.name, wanted);
        let words = meta.categories.iter().flat_map(|c| c.split(|c: char| !c.is_alphanumeric()));
        let mut keywords: Vec<String> = words.filter(|w| w.len() > 2).map(str::to_lowercase).collect();
        keywords.sort_unstable();
        keywords.dedup();
        Some(App {
            id: format!("{ANDROID}{package}"),
            name: if name.is_empty() { package.to_owned() } else { name },
            summary: text(&meta.summary, wanted),
            developer: meta.author_name.clone(),
            version: version.manifest.version_name.clone(),
            released: version.added / 1000,
            categories: meta.categories.clone(),
            keywords,
            license: meta.license.clone(),
            ..App::default()
        })
    }
}

impl Apps {
    fn add(&mut self, name: &str, package: &Package, from: &str, page: (u64, usize)) {
        let (Some(app), Some(offer)) = (package.app(name, &self.languages), package.offer(name, from)) else { return };
        let icon = best(&package.metadata.icon, &self.languages).map(|f| address(from, f)).unwrap_or_default();
        self.listed.insert(app.id.clone(), vec![Listed { offer, icon, file: 0, page }]);
        self.catalogue.apps.push(app);
    }

    fn of(mut self, from: &str, name: &str, file: File) -> Self {
        self.from = vec![(from.to_owned(), name.to_owned(), self.catalogue.apps.len())];
        self.catalogue = Catalogue::of(self.catalogue.apps);
        self.files = vec![file];
        self
    }

    /// The apps of both; of one that both have, this one's comes first.
    pub fn join(mut self, other: Self) -> Self {
        let shift = self.files.len();
        for (id, mut listed) in other.listed {
            for one in &mut listed {
                one.file += shift;
            }
            self.listed.entry(id).or_default().append(&mut listed);
        }
        let new = other.catalogue.apps.into_iter().filter(|app| self.catalogue.get(&app.id).is_none());
        let new: Vec<App> = new.collect();
        self.catalogue.apps.extend(new);
        self.catalogue = Catalogue::of(self.catalogue.apps);
        self.files.extend(other.files);
        self.from.extend(other.from);
        self.languages = other.languages;
        self
    }

    /// What the catalogues but the one at `address` have.
    pub fn without(&self, address: &str) -> Result<Self> {
        let others = |all: &Vec<Listed>| all.iter().filter(|l| l.offer.from != address).cloned().collect::<Vec<_>>();
        let listed: HashMap<_, _> = self.listed.iter().map(|(id, all)| (id.clone(), others(all))).collect();
        let listed: HashMap<_, _> = listed.into_iter().filter(|(_, all)| !all.is_empty()).collect();
        Ok(Self {
            catalogue: self.catalogue.only(|app| listed.contains_key(&app.id)),
            listed,
            files: self.files.iter().map(File::try_clone).collect::<std::io::Result<_>>()?,
            languages: self.languages.clone(),
            from: self.from.iter().filter(|(from, ..)| from != address).cloned().collect(),
        })
    }

    /// The app as the first catalogue that has it lists it.
    pub fn first(&self, id: &str) -> Option<&Listed> {
        self.listed.get(id).and_then(|listed| listed.first())
    }

    /// What an install of `id` brings.
    pub fn offer(&self, id: &str) -> Option<&Offer> {
        self.first(id).map(|listed| &listed.offer)
    }

    /// The one an install over `here` brings: the newest by the same makers, else the first.
    pub fn over(&self, id: &str, here: Option<&Signed>) -> Option<&Listed> {
        let all = self.listed.get(id).into_iter().flatten();
        let same = |here| all.filter(|l| l.offer.same_maker(here)).rev().max_by_key(|l| l.offer.code);
        here.and_then(same).or_else(|| self.first(id))
    }

    /// What the catalogue at `address` calls itself, or "".
    pub fn named(&self, address: &str) -> &str {
        self.from.iter().find(|(from, ..)| from == address).map_or("", |(_, name, _)| name)
    }

    /// What the page of an app shows, from the disk. Blocking.
    pub fn details(&self, listed: &Listed) -> Result<Details> {
        let file = self.files.get(listed.file).context("no catalogue on disk")?;
        let (at, length) = listed.page;
        let mut bytes = vec![0; length];
        file.read_exact_at(&mut bytes, at).context("the catalogue on disk")?;
        Ok(serde_json::from_slice::<Package>(&bytes)?.details(&self.languages, &listed.offer.from))
    }

    /// Whether `address` is a file of one of the catalogues.
    pub fn has_file(&self, address: &str) -> bool {
        self.from.iter().any(|(from, ..)| address.strip_prefix(from.as_str()).is_some_and(|rest| rest.starts_with('/')))
    }
}

fn address(from: &str, file: &Remote) -> String {
    format!("{from}{}", file.name)
}

impl Repository {
    /// F-Droid's own, kept in `cache`.
    pub fn new(cache: &Path, languages: &[String]) -> Self {
        let (dir, languages) = (cache.join("fdroid"), languages.to_owned());
        Self { base: REPO.to_owned(), dir, languages, fingerprint: FINGERPRINT.to_owned(), open: signed_entry }
    }

    /// One the user added, kept in `cache`.
    pub fn added(cache: &Path, languages: &[String], added: &Added) -> Self {
        let Added { address, fingerprint } = added.clone();
        let own = sha256(format!("{address} {fingerprint}").as_bytes());
        let dir = cache.join("catalogues").join(own);
        Self { base: address, dir, languages: languages.to_owned(), fingerprint, open: signed_entry }
    }

    pub fn address(&self) -> &str {
        &self.base
    }

    /// Whether it is F-Droid's own.
    pub fn is_fdroid(&self) -> bool {
        self.base == REPO
    }

    /// Blocking.
    pub fn forget(&self) {
        if let Err(e) = fs::remove_dir_all(&self.dir)
            && e.kind() != ErrorKind::NotFound
        {
            log::warn!("{}: {e}", self.dir.display());
        }
    }

    fn file(&self) -> PathBuf {
        self.dir.join("index.json")
    }

    /// How long ago F-Droid was last asked; `None` when nothing is kept in these languages.
    pub fn age(&self) -> Option<Duration> {
        let asked = fs::metadata(self.file()).and_then(|m| m.modified()).ok()?;
        Some(SystemTime::now().duration_since(asked).unwrap_or_default())
    }

    fn bytes(&self) -> Result<Option<(File, Vec<u8>)>> {
        let mut bytes = Vec::new();
        let read = File::open(self.file()).and_then(|mut file| {
            file.read_to_end(&mut bytes)?;
            Ok(file)
        });
        match read {
            Ok(file) => Ok(Some((file, bytes))),
            Err(e) if e.kind() == ErrorKind::NotFound => Ok(None),
            Err(e) => Err(e).context("the catalogue on disk"),
        }
    }

    /// `None` when it is kept in other languages.
    fn kept<'a>(&self, bytes: &'a [u8]) -> Result<Option<Kept<'a>>> {
        let kept: Kept = serde_json::from_slice(bytes).context("the catalogue on disk")?;
        Ok(Some(kept).filter(|kept| kept.languages == self.languages))
    }

    /// `kept` lies in `bytes`, all of `file`.
    fn apps(&self, kept: &Kept, file: File, bytes: &[u8]) -> Apps {
        let mut apps = Apps { languages: self.languages.clone(), ..Apps::default() };
        for (name, text) in &kept.packages {
            let text = text.get();
            if let Some(package) = self.read(name, serde_json::from_str(text)) {
                let at = text.as_ptr().addr() - bytes.as_ptr().addr();
                apps.add(name, &package, &self.base, (at as u64, text.len()));
            }
        }
        apps.of(&self.base, kept.name.as_deref().unwrap_or_default(), file)
    }

    /// The catalogue on disk. Blocking.
    pub fn load(&self) -> Result<Option<Apps>> {
        let Some((file, bytes)) = self.bytes()? else { return Ok(None) };
        Ok(self.kept(&bytes)?.map(|kept| self.apps(&kept, file, &bytes)))
    }

    /// Brings the catalogue on disk up to date. Blocking.
    pub fn refresh(&self) -> Result<Apps> {
        let mut jar = Vec::new();
        self.get("/entry.jar", ENTRY_TIME)?.take(MAX_ENTRY).read_to_end(&mut jar).map_err(network)?;
        let entry: Entry =
            serde_json::from_slice(&(self.open)(&jar, &self.fingerprint)?).context("the catalogue's entry")?;
        let Some((file, bytes)) = self.bytes()? else { return self.whole(&entry) };
        let kept = self.kept(&bytes).unwrap_or_else(|e| {
            log::warn!("{e:#}; fetching it again");
            None
        });
        let Some(kept) = kept else { return self.whole(&entry) };
        ensure!(entry.timestamp >= kept.timestamp, "{} answers with an older catalogue than the one here", self.base);
        if kept.name.is_none() {
            return self.whole(&entry);
        }
        if entry.timestamp == kept.timestamp {
            File::options().append(true).open(self.file())?.set_modified(SystemTime::now())?;
            return Ok(self.apps(&kept, file, &bytes));
        }
        let Some(diff) = entry.diffs.get(&kept.timestamp.to_string()) else { return self.whole(&entry) };
        self.changed(diff, &kept, entry.timestamp).or_else(|e| {
            log::warn!("{e:#}; fetching the whole catalogue");
            self.whole(&entry)
        })
    }

    fn whole(&self, entry: &Entry) -> Result<Apps> {
        #[derive(Deserialize)]
        struct Index<'a> {
            #[serde(default)]
            repo: About,
            #[serde(borrow)]
            packages: BTreeMap<String, &'a RawValue>,
        }
        let bytes = self.checked(&entry.index)?;
        let index: Index = serde_json::from_slice(&bytes).context("the catalogue")?;
        ensure!(!index.packages.is_empty(), "the catalogue has no apps");
        let packages = index.packages.into_iter().filter_map(|(name, text)| {
            let package = self.read(&name, serde_json::from_str(text.get()))?;
            Some((name, package))
        });
        self.keep(entry.timestamp, &text(&index.repo.name, &self.languages), packages)
    }

    /// One app that F-Droid describes in a new way takes no other with it.
    fn read(&self, name: &str, package: serde_json::Result<Package>) -> Option<Package> {
        match package {
            Ok(mut package) => {
                package.prune(&self.languages);
                Some(package)
            }
            Err(e) => {
                log::warn!("{}: {name}: {e}", self.base);
                None
            }
        }
    }

    fn changed(&self, diff: &Remote, kept: &Kept, timestamp: i64) -> Result<Apps> {
        #[derive(Deserialize)]
        struct Diff {
            #[serde(default)]
            repo: BTreeMap<String, serde_json::Value>,
            #[serde(default)]
            packages: BTreeMap<String, serde_json::Value>,
        }
        let bytes = self.checked(diff)?;
        let mut diff: Diff = serde_json::from_slice(&bytes).with_context(|| format!("{}{}", self.base, diff.name))?;
        // In which language the kept name is, nothing tells.
        ensure!(!diff.repo.contains_key("name"), "it has a new name");
        let new: Vec<String> =
            diff.packages.keys().filter(|name| !kept.packages.contains_key(*name)).cloned().collect();
        let old = kept.packages.iter().map(|(name, text)| (name.clone(), text.get()));
        let packages = old.chain(new.into_iter().map(|name| (name, "{}"))).filter_map(|(name, text)| {
            let Some(patch) = diff.packages.remove(&name) else {
                let package = self.read(&name, serde_json::from_str(text))?;
                return Some((name, package));
            };
            if patch.is_null() {
                return None;
            }
            let patched = serde_json::from_str(text).and_then(|mut value| {
                merge(&mut value, patch);
                serde_json::from_value(value)
            });
            let package = self.read(&name, patched)?;
            Some((name, package))
        });
        self.keep(timestamp, kept.name.as_deref().unwrap_or_default(), packages)
    }

    /// Writes the catalogue, whole or not at all: it is read again at the next start.
    fn keep(&self, timestamp: i64, name: &str, packages: impl Iterator<Item = (String, Package)>) -> Result<Apps> {
        fs::create_dir_all(&self.dir).with_context(|| self.dir.display().to_string())?;
        let mut part = tempfile::NamedTempFile::new_in(&self.dir)?;
        let mut out = BufWriter::new(part.as_file_mut());
        let languages = serde_json::to_string(&self.languages)?;
        let mut apps = Apps { languages: self.languages.clone(), ..Apps::default() };
        let named = serde_json::to_string(name)?;
        write!(out, r#"{{"timestamp":{timestamp},"name":{named},"languages":{languages},"packages":{{"#)?;
        for (at, (own, package)) in packages.enumerate() {
            if at > 0 {
                out.write_all(b",\n")?;
            }
            serde_json::to_writer(&mut out, &own)?;
            out.write_all(b":")?;
            let at = out.stream_position()?;
            serde_json::to_writer(&mut out, &package)?;
            apps.add(&own, &package, &self.base, (at, usize::try_from(out.stream_position()? - at)?));
        }
        out.write_all(b"}}")?;
        out.flush()?;
        drop(out);
        Ok(apps.of(&self.base, name, part.persist(self.file())?))
    }

    /// The bytes of `name`, unpacked when they come packed.
    fn get(&self, name: &str, time: Duration) -> Result<Box<dyn Read + Send>> {
        // No redirect leaves F-Droid.
        let ask = web::agent(time, 0).get(format!("{}{name}", self.base)).header("Accept-Encoding", "gzip");
        let answer = proxy::follow(ask).and_then(ureq::RequestBuilder::call).map_err(network)?;
        let packed = answer.headers().get("Content-Encoding").is_some_and(|v| v.as_bytes() == b"gzip");
        let body = answer.into_body().into_reader();
        Ok(if packed { Box::new(GzDecoder::new(body)) } else { Box::new(body) })
    }

    /// A file of the catalogue, when it is the one that is named.
    fn checked(&self, file: &Remote) -> Result<Vec<u8>> {
        ensure!(file.size <= MAX_INDEX, "{}{} is too large", self.base, file.name);
        let mut bytes = Vec::with_capacity(usize::try_from(file.size)?);
        self.get(&file.name, INDEX_TIME)?.take(file.size + 1).read_to_end(&mut bytes).map_err(network)?;
        ensure!(sha256(&bytes) == file.sha256, "{}{} is not the file it signed", self.base, file.name);
        Ok(bytes)
    }

    /// A folder for one download, gone when it is dropped.
    pub fn room(&self) -> Result<tempfile::TempDir> {
        let dir = self.dir.join("installs");
        fs::create_dir_all(&dir)?;
        tempfile::tempdir_in(&dir).with_context(|| dir.display().to_string())
    }

    /// At start: the downloads that a crash or a power cut left go.
    pub fn tidy(&self) {
        if let Err(e) = fs::remove_dir_all(self.dir.join("installs"))
            && e.kind() != ErrorKind::NotFound
        {
            log::warn!("old downloads: {e}");
        }
    }

    /// Fetches the app file of `offer` into `dir`. Blocking, until `stopped`.
    pub fn download(
        &self,
        offer: &Offer,
        dir: &Path,
        stopped: impl Fn() -> bool,
        progress: impl Fn(u64, u64),
    ) -> Result<PathBuf> {
        let file = &offer.file;
        ensure!((1..=MAX_APP).contains(&file.size), "{}{} has no size to go by", self.base, file.name);
        progress(0, file.size);
        let mut body = self.get(&file.name, APP_TIME)?;
        let (send, pieces) = sync_channel::<std::io::Result<Vec<u8>>>(8);
        // On a thread of its own: a read that waits for the network can't be stopped.
        std::thread::spawn(move || {
            loop {
                let mut piece = vec![0; 128 << 10];
                let read = match body.read(&mut piece) {
                    Ok(0) => return,
                    Ok(n) => {
                        piece.truncate(n);
                        Ok(piece)
                    }
                    Err(e) => Err(e),
                };
                let failed = read.is_err();
                if send.send(read).is_err() || failed {
                    return;
                }
            }
        });
        let path = dir.join(format!("{}.apk", offer.package));
        let mut out = File::create_new(&path).with_context(|| path.display().to_string())?;
        let (mut hash, mut done, mut heard) = (Sha256::new(), 0, Instant::now());
        loop {
            if stopped() {
                bail!("stopped");
            }
            match pieces.recv_timeout(LOOK) {
                Ok(piece) => {
                    let piece = piece.map_err(network)?;
                    heard = Instant::now();
                    done += piece.len() as u64;
                    ensure!(done <= file.size, "{}{} is larger than it says", self.base, file.name);
                    hash.update(&piece);
                    out.write_all(&piece)?;
                    progress(done, file.size);
                }
                Err(RecvTimeoutError::Timeout) if heard.elapsed() > STALL => return Err(network("nothing comes")),
                Err(RecvTimeoutError::Timeout) => {}
                Err(RecvTimeoutError::Disconnected) => break,
            }
        }
        if done < file.size {
            return Err(network("the download ended early"));
        }
        ensure!(
            format!("{:x}", hash.finalize()) == file.sha256,
            "{}{} is not the file it signed",
            self.base,
            file.name
        );
        Ok(path)
    }
}

#[cfg(test)]
mod tests {
    use std::cell::Cell;
    use std::net::TcpListener;
    use std::sync::{Arc, Mutex, PoisonError};

    use serde_json::{Value, json};

    use super::*;

    const ENTRY: &[u8] = include_bytes!("../tests/fixtures/fdroid-entry.jar");

    /// F-Droid's answers by path, and the paths that were asked for.
    #[derive(Clone, Default)]
    struct Site(Arc<Mutex<Served>>);

    type Served = (HashMap<String, Vec<u8>>, Vec<String>);

    impl Site {
        fn with<T>(&self, work: impl FnOnce(&mut Served) -> T) -> T {
            work(&mut self.0.lock().unwrap_or_else(PoisonError::into_inner))
        }

        fn open(self) -> Result<String> {
            let listener = TcpListener::bind("127.0.0.1:0")?;
            let address = format!("http://{}", listener.local_addr()?);
            std::thread::spawn(move || {
                for mut peer in listener.incoming().flatten() {
                    let (mut head, mut byte) = (Vec::new(), [0; 1]);
                    while !head.ends_with(b"\r\n\r\n") && peer.read(&mut byte).is_ok_and(|n| n == 1) {
                        head.extend(byte);
                    }
                    let path = String::from_utf8_lossy(&head).split(' ').nth(1).unwrap_or_default().to_owned();
                    let body = self.with(|(files, asked)| {
                        asked.push(path.clone());
                        files.get(&path).cloned().unwrap_or_default()
                    });
                    let head =
                        format!("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: {}\r\n\r\n", body.len());
                    let _ = peer.write_all(head.as_bytes()).and_then(|()| peer.write_all(&body));
                }
            });
            Ok(address)
        }

        fn put(&self, name: &str, body: &[u8]) -> Value {
            self.with(|(files, _)| files.insert(name.to_owned(), body.to_vec()));
            json!({ "name": name, "sha256": sha256(body), "size": body.len() })
        }

        fn asked(&self) -> Vec<String> {
            self.with(|(_, asked)| std::mem::take(asked))
        }
    }

    fn version(code: i64, native: &[&str], signer: &str) -> Value {
        json!({
            "added": code * 1000,
            "file": { "name": format!("/{code}.apk"), "sha256": "", "size": 1 },
            "manifest": {
                "versionName": format!("{code}.0"), "versionCode": code, "nativecode": native,
                "usesSdk": { "minSdkVersion": 26 }, "signer": { "sha256": [signer] },
            },
            "whatsNew": { "en-US": format!("News of {code}"), "de-DE": format!("Neu in {code}") },
        })
    }

    fn package(name: &str, versions: &[Value]) -> Value {
        let versions: HashMap<String, &Value> =
            versions.iter().enumerate().map(|(at, v)| (format!("v{at}"), v)).collect();
        json!({
            "metadata": {
                "name": { "en-US": name }, "preferredSigner": "a", "categories": ["Calendar & Agenda"],
                "summary": { "en-US": "Plan", "de-DE": "Planen", "fr-FR": "Planifier" },
                "description": { "en-US": "Plans", "de-DE": "Plant" }, "webSite": "javascript:1",
                "sourceCode": "https://a.b/c",
                "screenshots": { "phone": { "en-US": [{ "name": "/a/1.png" }] }, "tenInch": {} },
            },
            "versions": versions,
        })
    }

    #[test]
    fn only_what_fdroid_signed_is_an_entry() -> Result<()> {
        let entry: Entry = serde_json::from_slice(&signed_entry(ENTRY, FINGERPRINT)?)?;
        assert!(entry.index.name == "/index-v2.json" && entry.index.size > 1 << 20 && !entry.diffs.is_empty());

        let with = |name: &str, change: &dyn Fn(Vec<u8>) -> Vec<u8>| -> Result<Vec<u8>> {
            let mut old = zip::ZipArchive::new(Cursor::new(ENTRY))?;
            let mut new = zip::ZipWriter::new(Cursor::new(Vec::new()));
            for at in 0..old.len() {
                let mut file = old.by_index(at)?;
                let (own, mut bytes) = (file.name()?.into_owned(), Vec::new());
                file.read_to_end(&mut bytes)?;
                new.start_file(own.as_str(), zip::write::SimpleFileOptions::default())?;
                new.write_all(&if own == name { change(bytes) } else { bytes })?;
            }
            Ok(new.finish()?.into_inner())
        };
        signed_entry(&with("", &|bytes| bytes)?, FINGERPRINT)?;
        assert!(signed_entry(ENTRY, &FINGERPRINT.replace("43", "44")).is_err(), "another catalogue's");
        for name in ["entry.json", "META-INF/MANIFEST.MF", "META-INF/CIARANG.SF", "META-INF/CIARANG.RSA"] {
            let other = |mut bytes: Vec<u8>| {
                if let Some(byte) = bytes.iter_mut().rfind(|b| b.is_ascii_alphanumeric()) {
                    *byte ^= 1;
                }
                bytes
            };
            assert!(signed_entry(&with(name, &other)?, FINGERPRINT).is_err(), "{name}");
            assert!(signed_entry(&with(name, &|_| Vec::new())?, FINGERPRINT).is_err(), "{name}");
        }
        Ok(())
    }

    #[test]
    fn the_newest_version_that_runs_here_is_offered() -> Result<()> {
        let newest = |versions: &[Value]| -> Result<Option<(i64, bool)>> {
            let package: Package = serde_json::from_value(package("A", versions))?;
            Ok(package.newest().map(|(v, phone)| (v.manifest.version_code, phone)))
        };
        let here = if cfg!(target_arch = "aarch64") { "arm64-v8a" } else { std::env::consts::ARCH };
        let mixed = [version(1, &[], "a"), version(3, &["mips"], "a"), version(2, &[here, "mips"], "a")];
        assert_eq!(newest(&mixed)?, Some((2, false)));
        assert_eq!(newest(&[version(1, &[], "a"), version(2, &[], "other")])?, Some((1, false)), "another maker's");
        assert_eq!(newest(&[version(2, &[], "other")])?, Some((2, false)), "the only maker");
        assert_eq!(newest(&[version(1, &["mips"], "a")])?, None);
        let mut beta = version(2, &[], "a");
        beta["releaseChannels"] = json!(["Beta"]);
        let mut later = version(3, &[], "a");
        later["manifest"]["usesSdk"]["minSdkVersion"] = json!(SDK + 1);
        assert_eq!(newest(&[version(1, &[], "a"), beta, later])?, Some((1, false)));
        if here != "arm64-v8a" {
            assert_eq!(newest(&[version(1, &["arm64-v8a"], "a")])?, Some((1, true)), "a phone's");
        }
        Ok(())
    }

    #[test]
    fn the_catalogue_comes_once_and_then_only_what_changed() -> Result<()> {
        let (site, tmp) = (Site::default(), tempfile::tempdir()?);
        let repository = |languages: &[&str]| -> Result<Repository> {
            let languages = languages.iter().map(|l| (*l).to_owned()).collect();
            let (base, dir) = (site.clone().open()?, tmp.path().to_owned());
            Ok(Repository { base, dir, languages, fingerprint: String::new(), open: |jar, _| Ok(jar.to_vec()) })
        };
        let german = repository(&["de_DE", "de"])?;
        let entry = |timestamp: i64, index: &Value, diffs: Value| {
            let entry = json!({ "timestamp": timestamp, "index": index, "diffs": diffs });
            site.put("/entry.jar", entry.to_string().as_bytes());
        };
        let ids = |apps: &Apps| apps.catalogue.apps.iter().map(|a| a.id.clone()).collect::<Vec<_>>();

        assert!(german.age().is_none() && german.load()?.is_none());
        let packages = json!({ "repo": { "name": { "en-US": "Mine" } }, "packages": {
            "a.a": package("A", &[version(1, &[], "a")]), "b.b": package("B", &[version(1, &[], "a")]),
            "odd.one": { "versions": 5 }, "../x": package("X", &[version(1, &[], "a")]),
        } });
        let index = site.put("/index-v2.json", packages.to_string().as_bytes());
        entry(10, &index, json!({}));
        let apps = german.refresh()?;
        assert_eq!(ids(&apps), ["apk/a.a", "apk/b.b"]);
        assert_eq!(apps.from, [(german.base.clone(), "Mine".to_owned(), 2)]);
        assert_eq!(apps.catalogue.get("apk/a.a").map(|a| a.summary.as_str()), Some("Planen"));
        assert!(!fs::read_to_string(german.file())?.contains("Planifier"), "a language nobody here reads");
        site.asked();
        german.refresh()?;
        assert_eq!(site.asked(), ["/entry.jar"], "nothing is new");

        // b.b goes, a.a has a new version in the place of the old one, c.c is new.
        let diff = json!({ "packages": {
            "a.a": { "metadata": { "name": { "en-US": "A2" } }, "versions": { "v0": null, "v9": version(2, &[], "a") } },
            "b.b": null, "c.c": package("C", &[version(7, &[], "a")]),
        } });
        let diff = site.put("/diff/10.json", diff.to_string().as_bytes());
        entry(20, &index, json!({ "10": diff }));
        let apps = german.refresh()?;
        assert_eq!(site.asked(), ["/entry.jar", "/diff/10.json"]);
        let a = apps.catalogue.get("apk/a.a").context("a.a")?;
        assert_eq!((a.name.as_str(), a.version.as_str(), a.summary.as_str()), ("A2", "2.0", "Planen"));
        assert_eq!(ids(&german.load()?.context("kept")?), ["apk/a.a", "apk/c.c"]);

        let page = Details {
            description: "Plant".to_owned(),
            news: "Neu in 2".to_owned(),
            pictures: vec![format!("{}/a/1.png", german.base)],
            links: vec![("source", "https://a.b/c".to_owned())],
        };
        let details = |apps: &Apps| apps.details(apps.first("apk/a.a").context("a.a")?);
        assert_eq!(details(&apps)?, page);
        assert!(apps.first("apk/b.b").is_none());
        let before = german.load()?.context("kept")?;

        let renamed = site.put("/diff/20.json", b"{\"repo\":{\"name\":{\"en-US\":\"New\"}}}");
        let index = site.put("/index-v2.json", packages.to_string().replace("Mine", "New").as_bytes());
        entry(25, &index, json!({ "20": renamed }));
        assert_eq!(german.refresh()?.named(&german.base), "New");
        fs::write(
            german.file(),
            fs::read_to_string(german.file())?.replace(r#""name":"New","languages""#, r#""languages""#),
        )?;
        assert_eq!(german.load()?.context("kept")?.named(&german.base), "");
        entry(15, &index, json!({}));
        assert!(german.refresh().is_err(), "an older catalogue, by one kept before names were");
        entry(25, &index, json!({}));
        assert_eq!(german.refresh()?.named(&german.base), "New", "kept before names were");

        entry(15, &index, json!({}));
        assert!(german.refresh().is_err(), "an older catalogue");
        site.put("/diff/25.json", b"{}");
        entry(30, &index, json!({ "25": { "name": "/diff/25.json", "sha256": sha256(b"other"), "size": 2 } }));
        assert_eq!(ids(&german.refresh()?), ["apk/a.a", "apk/b.b"], "a changed difference: the whole instead");
        site.put("/index-v2.json", b"{\"packages\":{}}");
        entry(40, &index, json!({}));
        assert!(german.refresh().is_err(), "a changed catalogue");
        assert_eq!(ids(&german.load()?.context("kept")?), ["apk/a.a", "apk/b.b"], "the last good one stays");
        assert_eq!(details(&before)?, page, "a list and its pages stay together");
        assert!(repository(&["fr_FR", "fr"])?.load()?.is_none(), "kept in other languages");
        Ok(())
    }

    #[test]
    fn an_app_file_is_whole_and_the_one_that_was_named() -> Result<()> {
        let (site, tmp) = (Site::default(), tempfile::tempdir()?);
        let bytes: Vec<u8> = (0..300_000_u32).flat_map(u32::to_le_bytes).collect();
        let mut app = package("A", &[version(1, &[], "a")]);
        app["versions"]["v0"]["file"] = site.put("/1.apk", &bytes);
        let mut apps = Apps::default();
        apps.add("a.a", &serde_json::from_value(app)?, REPO, (0, 0));
        let offer = apps.offer("apk/a.a").context("no offer")?;
        let (base, dir) = (site.clone().open()?, tmp.path().to_owned());
        let repository =
            Repository { base, dir, languages: Vec::new(), fingerprint: String::new(), open: |_, _| bail!("none") };
        let fetch = |stopped: bool| -> Result<(PathBuf, u64)> {
            let (dir, last) = (tempfile::tempdir_in(tmp.path())?.keep(), Cell::new(0));
            let path = repository.download(offer, &dir, || stopped, |done, _| last.set(done))?;
            Ok((path, last.get()))
        };
        let (path, last) = fetch(false)?;
        assert!(fs::read(&path)? == bytes && last == bytes.len() as u64 && path.ends_with("a.a.apk"));
        assert!(fetch(true).is_err());
        for body in [vec![1; 1000], [&bytes[..], b"more"].concat(), [b"x", &bytes[1..]].concat()] {
            site.put("/1.apk", &body);
            assert!(fetch(false).is_err(), "{} bytes", body.len());
        }
        Ok(())
    }

    #[test]
    fn only_a_newer_version_by_the_same_signers_updates() {
        let here = Signed { package: "org.a".into(), code: 7, running: false, signers: vec!["aa".into(), "bb".into()] };
        let offer = |code: i64, signers: &[&str]| Offer {
            package: "org.a".into(),
            version: "1".into(),
            code,
            file: Remote { name: "/a.apk".into(), sha256: String::new(), size: 1 },
            signers: signers.iter().map(ToString::to_string).collect(),
            phone_only: false,
            warnings: Vec::new(),
            from: REPO.into(),
        };
        assert!(offer(8, &["BB", "aa"]).updates(&here));
        assert!(!offer(7, &["aa", "bb"]).updates(&here), "the same version");
        assert!(!offer(8, &["aa"]).updates(&here), "another maker");
        assert!(!offer(8, &[]).updates(&Signed { signers: Vec::new(), ..here.clone() }), "nobody signed either");
        assert!(!offer(8, &["aa", "bb"]).updates(&Signed { package: "org.b".into(), ..here }));
    }

    #[test]
    fn a_catalogue_is_added_only_with_its_fingerprint() -> Result<()> {
        let print = "3BF0D6ABFEAE2F401707B6D966BE743BF0EEE49C2561B9BA39073711F628937A";
        let added = Added::parse(&format!(" https://a.b/fdroid/repo/?fingerprint={print}\n"))?;
        assert_eq!(added.address, "https://a.b/fdroid/repo");
        assert_eq!(added.fingerprint, print.to_lowercase());
        assert_eq!(Added::parse(&format!("fdroidrepos://a.b/fdroid/repo?fingerprint={print}"))?, added);
        for link in ["https://a.b/repo", "https://a.b/repo?fingerprint=12", "", "https:///repo"] {
            assert!(Added::parse(link).is_err(), "{link}");
        }
        for place in ["http://a.b/repo", "https://a@b/repo", "https://a.b/../x", "https://a.b/re po"] {
            assert!(Added::parse(&format!("{place}?fingerprint={print}")).is_err(), "{place}");
        }
        Ok(())
    }

    #[test]
    fn an_app_of_two_catalogues_is_fdroids_and_updates_from_its_own_maker() -> Result<()> {
        let shelf = |from: &str, name: &str, apps: &[(&str, i64, &str)]| -> Result<Apps> {
            let mut shelf = Apps::default();
            for (app, code, signer) in apps {
                shelf.add(app, &serde_json::from_value(package(app, &[version(*code, &[], signer)]))?, from, (0, 0));
            }
            Ok(shelf.of(from, name, tempfile::tempfile()?))
        };
        let own = "https://a.b/repo";
        let both = shelf(REPO, "F-Droid", &[("a.a", 1, "fdroid"), ("b.b", 1, "x")])?;
        let both = both.join(shelf(own, "Mine", &[("a.a", 9, "maker"), ("c.c", 3, "y")])?);
        let ids: Vec<&str> = both.catalogue.apps.iter().map(|a| a.id.as_str()).collect();
        assert_eq!(ids, ["apk/a.a", "apk/b.b", "apk/c.c"]);
        let from = |id: &str, here: Option<&Signed>| both.over(id, here).map(|l| (l.offer.from.as_str(), l.offer.code));
        assert_eq!(from("apk/a.a", None), Some((REPO, 1)), "a newer one elsewhere takes no app of F-Droid's");
        let mut here = Signed { package: "a.a".into(), code: 1, running: false, signers: vec!["maker".into()] };
        assert_eq!(from("apk/a.a", Some(&here)), Some((own, 9)));
        here.signers = vec!["nobody".into()];
        assert_eq!(from("apk/a.a", Some(&here)), Some((REPO, 1)));
        assert_eq!((from("apk/c.c", None), both.named(own)), (Some((own, 3)), "Mine"));
        assert!(both.has_file("https://a.b/repo/icon.png") && !both.has_file("https://a.b/repository/icon.png"));
        let mine = both.without(REPO)?;
        let ids: Vec<&str> = mine.catalogue.apps.iter().map(|a| a.id.as_str()).collect();
        assert_eq!(ids, ["apk/a.a", "apk/c.c"]);
        assert_eq!(
            mine.first("apk/a.a").map(|l| l.offer.from.as_str()),
            Some(own),
            "the own catalogue's, with F-Droid off"
        );
        Ok(())
    }
}
