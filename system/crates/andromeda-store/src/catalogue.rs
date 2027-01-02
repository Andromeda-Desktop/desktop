//! Flathub's catalogue: the `AppStream` file Flatpak keeps on disk. Finding an app needs no network; only what the list
//! and the search show stays in memory, the rest of one app is read from the file when its page opens.

use std::collections::HashMap;
use std::fs::File;
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};

use anyhow::{Context, Result, bail};
use flate2::bufread::GzDecoder;
use quick_xml::Reader;
use quick_xml::events::{BytesStart, Event};

use crate::queue::ANDROID;
use crate::stand_ins;

/// Flathub's file unpacks to about 50 MB; a file far beyond it is broken or hostile.
const MAX_XML: u64 = 512 * 1024 * 1024;
const MAX_DEPTH: usize = 32;
const VERIFIED: &str = "flathub::verification::verified";

/// What a list or a search result shows.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct App {
    pub id: String,
    /// As Flatpak writes it: `app/org.gimp.GIMP/x86_64/stable`.
    pub reference: String,
    pub name: String,
    pub summary: String,
    pub developer: String,
    pub version: String,
    /// The newest release, unix seconds; 0 when the file has none.
    pub released: i64,
    pub categories: Vec<String>,
    /// Lower case, one per search word.
    pub keywords: Vec<String>,
    /// Flathub checked that the app comes from its own makers.
    pub verified: bool,
    pub license: String,
}

/// The rest of one app's page.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Details {
    /// Paragraphs; a list item starts with "• ".
    pub description: Vec<String>,
    pub release_notes: Vec<String>,
    /// Image addresses, the default one first.
    pub screenshots: Vec<String>,
    /// (homepage, donation, bugtracker, …; address)
    pub links: Vec<(String, String)>,
}

#[derive(Debug, Default)]
pub struct Catalogue {
    pub apps: Vec<App>,
    /// The folder with `appstream.xml.gz` and `icons/`.
    dir: PathBuf,
}

/// One XML element with everything in it.
#[derive(Debug, Default)]
struct Node {
    name: String,
    attributes: Vec<(String, String)>,
    children: Vec<Node>,
    text: String,
}

impl Node {
    fn open(start: &BytesStart) -> Result<Self> {
        let mut attributes = Vec::new();
        for a in start.attributes() {
            let a = a?;
            let key = String::from_utf8_lossy(a.key.as_ref()).into_owned();
            let raw = String::from_utf8_lossy(&a.value).into_owned();
            let value = quick_xml::escape::unescape(&raw).map_or_else(|_| raw.clone(), std::borrow::Cow::into_owned);
            attributes.push((key, value));
        }
        Ok(Self { name: String::from_utf8_lossy(start.name().as_ref()).into_owned(), attributes, ..Self::default() })
    }

    fn attribute(&self, key: &str) -> Option<&str> {
        self.attributes.iter().find(|(k, _)| k == key).map(|(_, v)| v.as_str())
    }

    fn all<'a>(&'a self, name: &'a str) -> impl Iterator<Item = &'a Node> {
        self.children.iter().filter(move |c| c.name == name)
    }

    fn first(&self, name: &str) -> Option<&Node> {
        self.children.iter().find(|c| c.name == name)
    }

    /// The text with every run of white space as one space.
    fn line(&self) -> String {
        let mut text = String::new();
        self.collect(&mut text);
        text.split_whitespace().collect::<Vec<_>>().join(" ")
    }

    /// Text first, then the children's: inline marks (`<em>`, `<code>`) are rare and lose only their place.
    fn collect(&self, into: &mut String) {
        into.push_str(&self.text);
        for child in &self.children {
            into.push(' ');
            child.collect(into);
        }
    }

    fn lang(&self) -> &str {
        self.attribute("xml:lang").unwrap_or("")
    }
}

/// How well an element's language fits: 0 not at all, 1 the untranslated text, more for the user's own languages.
pub fn fit(lang: &str, wanted: &[String]) -> usize {
    if lang.is_empty() || lang == "C" || lang == "en" {
        return 1;
    }
    let lang = lang.replace('-', "_");
    wanted.iter().position(|w| *w == lang).map_or(0, |at| 2 + wanted.len() - at)
}

/// The child `name` in the best language.
fn translated<'a>(node: &'a Node, name: &'a str, wanted: &[String]) -> Option<&'a Node> {
    let mut best: Option<(usize, &Node)> = None;
    for child in node.all(name) {
        let fits = fit(child.lang(), wanted);
        if fits > best.map_or(0, |(f, _)| f) {
            best = Some((fits, child));
        }
    }
    best.map(|(_, child)| child)
}

fn line(node: &Node, name: &str, wanted: &[String]) -> String {
    translated(node, name, wanted).map(Node::line).unwrap_or_default()
}

/// `ne_NP.UTF-8` gives `ne_NP`, then `ne`; the untranslated text stands in for English.
pub fn languages(locale: &str) -> Vec<String> {
    let base = locale.split(['.', '@']).next().unwrap_or("");
    if base.is_empty() || base == "C" || base == "POSIX" {
        return Vec::new();
    }
    let mut wanted = vec![base.to_owned()];
    if let Some((language, _)) = base.split_once('_') {
        wanted.push(language.to_owned());
    }
    wanted
}

/// `LC_ALL`, `LC_MESSAGES`, `LANG`: the first that is set decides, as for every other program.
pub fn user_languages() -> Vec<String> {
    let locale = ["LC_ALL", "LC_MESSAGES", "LANG"].iter().find_map(|v| std::env::var(v).ok().filter(|v| !v.is_empty()));
    languages(&locale.unwrap_or_default())
}

/// A Flatpak application id: also a folder name under ~/.var/app, so nothing in it may leave that folder.
pub fn valid_id(id: &str) -> bool {
    id.len() <= 255
        && id.split('.').count() >= 2
        && id
            .split('.')
            .all(|part| !part.is_empty() && part.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-'))
}

/// Calls `each` with every `<component>` of the file, and the address its pictures are relative to, until it returns
/// false.
fn components(xml: impl BufRead, mut each: impl FnMut(&Node, &str) -> bool) -> Result<()> {
    let mut reader = Reader::from_reader(xml);
    let mut pictures = String::new();
    let mut stack: Vec<Node> = Vec::new();
    let mut buffer = Vec::new();
    loop {
        buffer.clear();
        match reader.read_event_into(&mut buffer).context("app catalogue")? {
            Event::Start(e) if stack.is_empty() && e.name().as_ref() == b"components" => {
                Node::open(&e)?.attribute("media_baseurl").unwrap_or("").clone_into(&mut pictures);
            }
            Event::Start(e) if !stack.is_empty() || e.name().as_ref() == b"component" => {
                if stack.len() == MAX_DEPTH {
                    bail!("app catalogue: elements nest too deep");
                }
                stack.push(Node::open(&e)?);
            }
            Event::Empty(e) => {
                if let Some(parent) = stack.last_mut() {
                    parent.children.push(Node::open(&e)?);
                }
            }
            Event::End(_) => {
                let Some(done) = stack.pop() else { continue };
                if let Some(parent) = stack.last_mut() {
                    parent.children.push(done);
                } else if !each(&done, &pictures) {
                    return Ok(());
                }
            }
            Event::Text(t) => {
                if let Some(node) = stack.last_mut() {
                    node.text.push_str(&t.decode().context("app catalogue text")?);
                }
            }
            Event::CData(t) => {
                if let Some(node) = stack.last_mut() {
                    node.text.push_str(&String::from_utf8_lossy(&t));
                }
            }
            Event::GeneralRef(r) => {
                let Some(node) = stack.last_mut() else { continue };
                if let Some(c) = r.resolve_char_ref().ok().flatten() {
                    node.text.push(c);
                } else {
                    let name = String::from_utf8_lossy(&r).into_owned();
                    node.text.push_str(quick_xml::escape::resolve_xml_entity(&name).unwrap_or(""));
                }
            }
            Event::Eof if stack.is_empty() => return Ok(()),
            // A half-written file: an empty catalogue would read as "Flathub has no apps".
            Event::Eof => bail!("app catalogue: the file ends inside an app"),
            _ => {}
        }
    }
}

/// `None` for what is not an app a person starts: runtimes, add-ons, fonts.
fn app(component: &Node, wanted: &[String]) -> Option<App> {
    if !matches!(component.attribute("type"), Some("desktop" | "desktop-application")) {
        return None;
    }
    let reference = component.all("bundle").find(|b| b.attribute("type") == Some("flatpak"))?.line();
    // The id Flatpak installs by; older files write the component id with ".desktop".
    let mut parts = reference.split('/');
    let (Some("app"), Some(id), Some(_arch), Some(_branch), None) =
        (parts.next(), parts.next(), parts.next(), parts.next(), parts.next())
    else {
        return None;
    };
    if !valid_id(id) {
        return None;
    }
    let id = id.to_owned();
    let developer = component
        .first("developer")
        .map(|d| line(d, "name", wanted))
        .filter(|name| !name.is_empty())
        .unwrap_or_else(|| line(component, "developer_name", wanted));
    let release = newest_release(component);
    let values = || component.children.iter().filter(|c| matches!(c.name.as_str(), "custom" | "metadata"));
    let verified =
        values().flat_map(|c| c.all("value")).any(|v| v.attribute("key") == Some(VERIFIED) && v.line() == "true");
    let mut keywords: Vec<String> = Vec::new();
    for group in component.all("keywords").filter(|k| fit(k.lang(), wanted) > 0) {
        for keyword in group.all("keyword").filter(|k| fit(k.lang(), wanted) > 0) {
            keywords.extend(keyword.line().to_lowercase().split_whitespace().map(str::to_owned));
        }
    }
    keywords.sort_unstable();
    keywords.dedup();
    let name = line(component, "name", wanted);
    Some(App {
        name: if name.is_empty() { id.clone() } else { name },
        id,
        summary: line(component, "summary", wanted),
        developer,
        version: release.and_then(|r| r.attribute("version")).unwrap_or("").to_owned(),
        released: release.map_or(0, released),
        categories: component.first("categories").into_iter().flat_map(|c| c.all("category")).map(Node::line).collect(),
        keywords,
        verified,
        license: line(component, "project_license", wanted),
        reference,
    })
}

fn released(release: &Node) -> i64 {
    release.attribute("timestamp").and_then(|t| t.parse().ok()).unwrap_or(0)
}

fn newest_release(component: &Node) -> Option<&Node> {
    // Development releases are not what Install gives.
    component
        .first("releases")?
        .all("release")
        .filter(|r| r.attribute("type") != Some("development"))
        // The file lists the newest first, which decides between equal times.
        .reduce(|best, r| if released(r) > released(best) { r } else { best })
}

/// `<description>` as paragraphs. Flathub writes one block per language or a language on every paragraph.
fn paragraphs(node: &Node, wanted: &[String]) -> Vec<String> {
    let Some(description) = translated(node, "description", wanted) else { return Vec::new() };
    let mut out: Vec<String> = Vec::new();
    let best = description.children.iter().map(|c| fit(c.lang(), wanted)).max().unwrap_or(0);
    for block in description.children.iter().filter(|c| fit(c.lang(), wanted) == best) {
        match block.name.as_str() {
            "ul" | "ol" => {
                let best = block.all("li").map(|c| fit(c.lang(), wanted)).max().unwrap_or(0);
                let items = block.all("li").filter(|c| fit(c.lang(), wanted) == best);
                out.extend(items.map(|item| format!("• {}", item.line())));
            }
            _ => out.push(block.line()),
        }
    }
    out.retain(|p| !p.is_empty());
    out
}

fn details(component: &Node, pictures: &str, wanted: &[String]) -> Details {
    let mut shots: Vec<&Node> = component.first("screenshots").into_iter().flat_map(|s| s.all("screenshot")).collect();
    shots.sort_by_key(|s| s.attribute("type") != Some("default"));
    let width = |image: &&Node| image.attribute("width").and_then(|w| w.parse::<u32>().ok()).unwrap_or(0);
    Details {
        description: paragraphs(component, wanted),
        release_notes: newest_release(component).map(|r| paragraphs(r, wanted)).unwrap_or_default(),
        screenshots: shots
            .iter()
            .filter_map(|s| s.all("image").filter(|i| fit(i.lang(), wanted) > 0).max_by_key(width))
            .map(Node::line)
            .map(|url| if url.contains("://") { url } else { format!("{}/{url}", pictures.trim_end_matches('/')) })
            .filter(|url| url.starts_with("https://") || url.starts_with("http://127.0.0.1:"))
            .collect(),
        links: component
            .all("url")
            .map(|u| (u.attribute("type").unwrap_or("").to_owned(), u.line()))
            .filter(|(_, url)| url.starts_with("https://") || url.starts_with("http://"))
            .collect(),
    }
}

fn open(dir: &Path) -> Result<impl BufRead + use<>> {
    let file = dir.join("appstream.xml.gz");
    let packed = File::open(&file).with_context(|| file.display().to_string())?;
    Ok(BufReader::new(GzDecoder::new(BufReader::new(packed)).take(MAX_XML)))
}

impl Catalogue {
    /// Reads the file in `dir`. Blocking: call it off the runtime thread.
    pub fn load(dir: &Path, wanted: &[String]) -> Result<Self> {
        Ok(Self { apps: apps(open(dir)?, wanted)?, dir: dir.to_owned() })
    }

    /// These apps without their files.
    pub fn of(mut apps: Vec<App>) -> Self {
        apps.sort_by(|a, b| a.id.cmp(&b.id));
        Self { apps, dir: PathBuf::new() }
    }

    /// The apps that `keep` takes, with the same files.
    pub fn only(&self, keep: impl Fn(&App) -> bool) -> Self {
        Self { apps: self.apps.iter().filter(|app| keep(app)).cloned().collect(), dir: self.dir.clone() }
    }

    pub fn get(&self, id: &str) -> Option<&App> {
        self.apps.binary_search_by(|a| a.id.as_str().cmp(id)).ok().and_then(|at| self.apps.get(at))
    }

    pub fn dir(&self) -> &Path {
        &self.dir
    }

    /// The apps to use instead of a program Linux has no version of, when `query` names one, with that program's name.
    /// `None` when an app has the very name that was typed.
    pub fn instead_of(&self, query: &str) -> Option<(&'static str, Vec<&App>)> {
        let program = stand_ins::program_for(query)?;
        let query = query.trim().to_lowercase();
        if self.apps.iter().any(|a| a.name.to_lowercase() == query) {
            return None;
        }
        let apps: Vec<&App> = program.apps.iter().filter_map(|id| self.get(id)).collect();
        (!apps.is_empty()).then_some((program.name, apps))
    }
}

/// The best matches first, at most `limit`. Of two that match alike, the one made for Linux.
pub fn search<'a>(apps: impl IntoIterator<Item = &'a App>, query: &str, limit: usize) -> Vec<&'a App> {
    let query = query.trim().to_lowercase();
    let words: Vec<&str> = query.split_whitespace().collect();
    if words.is_empty() {
        return Vec::new();
    }
    let mut found: Vec<(u32, &App)> =
        apps.into_iter().filter_map(|app| score(app, &query, &words).map(|s| (s, app))).collect();
    let android = |app: &App| app.id.starts_with(ANDROID);
    found.sort_by(|(a, x), (b, y)| {
        b.cmp(a)
            .then(android(x).cmp(&android(y)))
            .then(y.verified.cmp(&x.verified))
            .then(x.name.len().cmp(&y.name.len()))
            .then(x.id.cmp(&y.id))
    });
    found.into_iter().take(limit).map(|(_, app)| app).collect()
}

/// The rest of the app `id`, read from the file in `dir`. Blocking.
pub fn read_details(dir: &Path, id: &str, wanted: &[String]) -> Result<Details> {
    let mut found = None;
    components(open(dir)?, |component, pictures| {
        if app(component, &[]).is_some_and(|a| a.id == id) {
            found = Some(details(component, pictures, wanted));
        }
        found.is_none()
    })?;
    found.with_context(|| format!("{id} is not in the catalogue"))
}

impl Catalogue {
    /// What the newest version of each app changed, for the apps that say so. Blocking.
    pub fn news(&self, ids: &[&str], wanted: &[String]) -> HashMap<String, Vec<String>> {
        let mut news = HashMap::new();
        if ids.is_empty() || self.dir().as_os_str().is_empty() {
            return news;
        }
        let read = open(self.dir()).and_then(|xml| {
            components(xml, |component, _| {
                if let Some(app) = app(component, &[]).filter(|a| ids.contains(&a.id.as_str())) {
                    let text = newest_release(component).map(|r| paragraphs(r, wanted)).unwrap_or_default();
                    news.insert(app.id, text);
                }
                news.len() < ids.len()
            })
        });
        if let Err(e) = read {
            log::warn!("what is new: {e:#}");
        }
        news
    }
}

/// The app's icon file, 128 px where there is one. Blocking.
pub fn icon(dir: &Path, id: &str) -> Option<PathBuf> {
    ["icons/flatpak/128x128", "icons/128x128", "icons/flatpak/64x64", "icons/64x64"]
        .iter()
        .map(|size| dir.join(size).join(format!("{id}.png")))
        .find(|file| file.is_file())
}

fn apps(xml: impl BufRead, wanted: &[String]) -> Result<Vec<App>> {
    let mut apps = Vec::new();
    components(xml, |component, _| {
        apps.extend(app(component, wanted));
        true
    })?;
    apps.sort_by(|a, b| a.id.cmp(&b.id));
    apps.dedup_by(|a, b| a.id == b.id);
    Ok(apps)
}

/// How well `app` answers the query; every word has to be somewhere in it.
fn score(app: &App, query: &str, words: &[&str]) -> Option<u32> {
    let name = app.name.to_lowercase();
    if name == query {
        return Some(1000);
    }
    let summary = app.summary.to_lowercase();
    let last = app.id.rsplit('.').next().unwrap_or("").to_lowercase();
    let starts = |text: &str, word: &str| text.split(|c: char| !c.is_alphanumeric()).any(|w| w.starts_with(word));
    let mut total = if name.starts_with(query) { 400 } else { 0 };
    for word in words {
        total += if starts(&name, word) {
            100
        } else if last.starts_with(word) || name.contains(word) {
            60
        } else if app.keywords.iter().any(|k| k == word) {
            50
        } else if app.keywords.iter().any(|k| k.starts_with(word)) || starts(&summary, word) {
            30
        } else {
            return None;
        };
    }
    Some(total)
}

#[cfg(test)]
mod tests {
    use super::*;

    const XML: &str = r#"<?xml version="1.0"?><components version="0.14" origin="flatpak" media_baseurl="https://m/">
<component type="desktop-application"><id>org.gimp.GIMP</id><name>GIMP</name>
<name xml:lang="ne">जिम्प</name><summary>Create images &amp; edit photographs</summary>
<summary xml:lang="de">Bilder erstellen</summary>
<developer id="org.gimp"><name>The GIMP team</name></developer>
<description><p>First &lt;paragraph&gt;.</p><p xml:lang="de">Erster Absatz.</p><ul><li>One</li><li>Two</li></ul></description>
<categories><category>Graphics</category></categories>
<keywords><keyword>Photo editor</keyword><keyword xml:lang="fr">retouche</keyword></keywords>
<project_license>GPL-3.0+</project_license><url type="homepage">https://www.gimp.org/</url>
<url type="donation">javascript:alert(1)</url>
<bundle type="flatpak" runtime="org.gnome.Platform/x86_64/48">app/org.gimp.GIMP/x86_64/stable</bundle>
<releases><release type="development" version="3.3" timestamp="1800000000"/>
<release version="3.0.6" timestamp="1700000000"><description><p>Fixes.</p></description></release>
<release version="3.0.4" timestamp="1600000000"/></releases>
<screenshots><screenshot><image type="source">org/b.png</image></screenshot>
<screenshot type="default"><image type="thumbnail" width="224">https://x/s.png</image>
<image type="thumbnail" width="1248">https://x/a.png</image></screenshot></screenshots>
<custom><value key="flathub::verification::verified">true</value></custom></component>
<component type="desktop-application"><id>org.kde.krita.desktop</id><name>Krita</name>
<summary>Digital painting, photo touch-ups</summary><developer_name>Krita Foundation</developer_name>
<bundle type="flatpak">app/org.kde.krita/x86_64/stable</bundle></component>
<component type="desktop-application"><id>evil</id><name>Evil</name>
<bundle type="flatpak">app/../x86_64/stable</bundle></component>
<component type="runtime"><id>org.gnome.Platform</id><name>GNOME runtime</name>
<bundle type="flatpak">runtime/org.gnome.Platform/x86_64/48</bundle></component></components>"#;

    fn catalogue() -> Catalogue {
        Catalogue::of(apps(XML.as_bytes(), &[]).unwrap())
    }

    fn component(id: &str, wanted: &[String]) -> Details {
        let mut found = None;
        components(XML.as_bytes(), |c, pictures| {
            if app(c, &[]).is_some_and(|a| a.id == id) {
                found = Some(details(c, pictures, wanted));
            }
            true
        })
        .unwrap();
        found.unwrap()
    }

    #[test]
    fn only_apps_with_a_safe_id_are_listed() {
        let ids: Vec<String> = catalogue().apps.into_iter().map(|a| a.id).collect();
        assert_eq!(ids, ["org.gimp.GIMP", "org.kde.krita"]);
    }

    #[test]
    fn one_app_reads_whole() {
        let catalogue = catalogue();
        let gimp = catalogue.get("org.gimp.GIMP").unwrap();
        assert_eq!(gimp.reference, "app/org.gimp.GIMP/x86_64/stable");
        assert_eq!((gimp.name.as_str(), gimp.summary.as_str()), ("GIMP", "Create images & edit photographs"));
        assert_eq!((gimp.developer.as_str(), gimp.license.as_str()), ("The GIMP team", "GPL-3.0+"));
        assert_eq!((gimp.version.as_str(), gimp.released), ("3.0.6", 1_700_000_000), "never a development release");
        assert!(gimp.verified);
        assert_eq!(gimp.keywords, ["editor", "photo"]);
        let krita = catalogue.get("org.kde.krita").unwrap();
        assert_eq!((krita.developer.as_str(), krita.verified, krita.released), ("Krita Foundation", false, 0));
    }

    #[test]
    fn details_keep_order_and_drop_unsafe_addresses() {
        let d = component("org.gimp.GIMP", &[]);
        assert_eq!(d.description, ["First <paragraph>.", "• One", "• Two"]);
        assert_eq!(d.release_notes, ["Fixes."]);
        assert_eq!(d.screenshots, ["https://x/a.png", "https://m/org/b.png"], "one of them stands under media_baseurl");
        assert_eq!(d.links, [("homepage".to_owned(), "https://www.gimp.org/".to_owned())]);
    }

    #[test]
    fn the_users_language_wins_and_english_stands_in() {
        let apps = apps(XML.as_bytes(), &languages("ne_NP.UTF-8")).unwrap();
        assert_eq!(apps[0].name, "जिम्प");
        assert_eq!(apps[0].summary, "Create images & edit photographs");
        assert_eq!(component("org.gimp.GIMP", &languages("de_DE.UTF-8")).description, ["Erster Absatz."]);
        assert_eq!(languages("ne_NP.UTF-8"), ["ne_NP", "ne"]);
        assert!(languages("C.UTF-8").is_empty());
    }

    #[test]
    fn search_ranks_names_over_words_in_the_summary() {
        let catalogue = catalogue();
        let find = |q: &str| search(&catalogue.apps, q, 10).iter().map(|a| a.id.as_str()).collect::<Vec<_>>();
        assert_eq!(find("krita"), ["org.kde.krita"]);
        assert_eq!(find("GI"), ["org.gimp.GIMP"]);
        assert_eq!(find("photo"), ["org.gimp.GIMP", "org.kde.krita"], "a keyword beats a word of the summary");
        assert_eq!(find("photo edit"), ["org.gimp.GIMP"], "every word counts");
        assert!(find("  ").is_empty() && find("zzz").is_empty());
    }

    #[test]
    fn a_program_without_a_linux_version_names_the_apps_that_do_its_work() {
        let mut catalogue = catalogue();
        let (program, apps) = catalogue.instead_of("photoshop").unwrap();
        let ids: Vec<&str> = apps.iter().map(|a| a.id.as_str()).collect();
        assert_eq!((program, ids), ("Photoshop", vec!["org.gimp.GIMP", "org.kde.krita"]), "only those Flathub has");
        assert!(catalogue.instead_of("illustrator").is_none(), "Flathub has none of them");
        assert!(catalogue.instead_of("krita").is_none());
        catalogue.apps[0].name = "Photoshop".to_owned();
        assert!(catalogue.instead_of("photoshop").is_none(), "the app itself exists");
    }

    #[test]
    fn a_half_written_file_is_an_error() {
        assert!(apps(&XML.as_bytes()[..XML.len() / 3], &[]).is_err());
    }

    #[test]
    fn ids_never_leave_their_folder() {
        for good in ["org.gimp.GIMP", "io.github.some-one.App_2", "a.b"] {
            assert!(valid_id(good), "{good}");
        }
        for bad in ["", "gimp", "..", "org..x", ".org.x", "org.x/../y", "org.x y", "org.x\n"] {
            assert!(!valid_id(bad), "{bad:?}");
        }
    }
}
