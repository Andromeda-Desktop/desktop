//! Which package of the distribution holds which app, from the `AppStream` files that the distribution signs and the
//! package manager puts on the disk: XML on Arch (`archlinux-appstream-data`), DEP-11 on Ubuntu (`apt update`, where
//! `appstream` is installed). The app store and andromeda-update-helper read the same files, so the helper can take an
//! app's id from the store and find the package by itself.

pub mod apt;
pub mod files;

use std::collections::HashMap;
use std::fs::File;
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use anyhow::{Result, bail};
use flate2::bufread::GzDecoder;
use quick_xml::Reader;
use quick_xml::events::Event;

/// Only root writes there.
const DIRS: [&str; 3] = ["/usr/share/swcatalog", "/var/lib/swcatalog", "/usr/share/app-info"];
/// Ubuntu's largest file unpacks to about 90 MB; one far beyond it is broken.
const MAX_BYTES: u64 = 512 * 1024 * 1024;

/// A desktop app of the distribution.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct App {
    pub package: String,
    /// Every id the app goes by, as `plain` writes them.
    pub ids: Vec<String>,
    /// Its desktop file, without ".desktop".
    pub launch: String,
}

/// The same app has "org.gimp.GIMP", "org.gimp.GIMP.desktop" or "gimp.desktop" in different catalogues.
pub fn plain(id: &str) -> String {
    id.strip_suffix(".desktop").unwrap_or(id).to_lowercase()
}

/// Finds the package that holds an app.
#[derive(Debug, Default)]
pub struct Index(HashMap<String, App>);

impl Index {
    pub fn new(apps: &[App]) -> Self {
        let mut index = HashMap::new();
        // An app's own id counts before one it only stands in for, and the first file before the next.
        let own = apps.iter().filter_map(|app| Some((app.ids.first()?, app)));
        let others = apps.iter().flat_map(|app| app.ids.iter().skip(1).map(move |id| (id, app)));
        for (id, app) in own.chain(others) {
            index.entry(id.clone()).or_insert_with(|| app.clone());
        }
        Self(index)
    }

    pub fn package(&self, id: &str) -> Option<&str> {
        self.app(id).map(|app| app.package.as_str())
    }

    pub fn app(&self, id: &str) -> Option<&App> {
        self.0.get(&plain(id))
    }

    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }
}

/// The distribution's catalogue files, and when the latest one was written.
pub fn files() -> (Vec<PathBuf>, Option<SystemTime>) {
    find(&DIRS.map(PathBuf::from))
}

fn find(roots: &[PathBuf]) -> (Vec<PathBuf>, Option<SystemTime>) {
    let mut files = Vec::new();
    for dir in roots.iter().flat_map(|root| ["xml", "xmls", "yaml"].map(|kind| root.join(kind))) {
        let Ok(entries) = std::fs::read_dir(dir) else { continue };
        files.extend(entries.filter_map(|e| Some(e.ok()?.path())).filter(|p| kind(p).is_some()));
    }
    files.sort();
    let newest = files.iter().filter_map(|f| std::fs::metadata(f).ok()?.modified().ok()).max();
    (files, newest)
}

/// Every desktop app in `files`. One that cannot be read is left out.
pub fn load(files: &[PathBuf]) -> Vec<App> {
    let mut apps = Vec::new();
    for file in files {
        if let Err(e) = read(file, &mut apps) {
            log::warn!("{}: {e:#}", file.display());
        }
    }
    apps
}

#[derive(Clone, Copy)]
enum Kind {
    Xml,
    Yaml,
}

fn kind(file: &Path) -> Option<(Kind, bool)> {
    let name = file.file_name()?.to_str()?;
    let (name, packed) = name.strip_suffix(".gz").map_or((name, false), |n| (n, true));
    match Path::new(name).extension()?.to_str()? {
        "xml" => Some((Kind::Xml, packed)),
        "yml" | "yaml" => Some((Kind::Yaml, packed)),
        _ => None,
    }
}

fn read(file: &Path, apps: &mut Vec<App>) -> Result<()> {
    let Some((kind, packed)) = kind(file) else { bail!("not a catalogue") };
    let raw = BufReader::new(File::open(file)?);
    let text: Box<dyn BufRead> = if packed {
        Box::new(BufReader::new(GzDecoder::new(raw).take(MAX_BYTES)))
    } else {
        Box::new(raw.take(MAX_BYTES))
    };
    match kind {
        Kind::Xml => xml(text, apps),
        Kind::Yaml => yaml(text, apps),
    }
}

/// One component while its file is read.
#[derive(Default)]
struct Entry {
    desktop: bool,
    id: String,
    package: String,
    provides: Vec<String>,
    launch: String,
}

impl Entry {
    fn finish(self, apps: &mut Vec<App>) {
        if !self.desktop || self.id.is_empty() || !valid_package(&self.package) {
            return;
        }
        let mut ids = vec![plain(&self.id)];
        for id in self.provides.iter().map(|id| plain(id)).filter(|id| !id.is_empty()) {
            if !ids.contains(&id) {
                ids.push(id);
            }
        }
        // An app that names no desktop file has its id for one.
        let launch = if self.launch.is_empty() { self.id } else { self.launch };
        let launch = launch.strip_suffix(".desktop").unwrap_or(&launch).to_owned();
        apps.push(App { package: self.package, ids, launch });
    }
}

/// What both pacman and dpkg allow, so a name is never read as an option or a pattern.
pub fn valid_package(name: &str) -> bool {
    name.starts_with(|c: char| c.is_ascii_alphanumeric())
        && name.chars().all(|c| c.is_ascii_alphanumeric() || "+-._@".contains(c))
}

fn xml(text: impl BufRead, apps: &mut Vec<App>) -> Result<()> {
    let mut reader = Reader::from_reader(text);
    let mut buffer = Vec::new();
    let mut path: Vec<Vec<u8>> = Vec::new();
    let mut entry = Entry::default();
    loop {
        match reader.read_event_into(&mut buffer)? {
            Event::Start(tag) => {
                path.push(tag.name().as_ref().to_vec());
                if path.len() == 2 {
                    let kind = tag.try_get_attribute("type")?;
                    let desktop = kind.is_some_and(|k| matches!(k.value.as_ref(), b"desktop-application" | b"desktop"));
                    entry = Entry { desktop, ..Entry::default() };
                }
            }
            Event::Text(words) => {
                let into = match path.iter().skip(2).map(Vec::as_slice).collect::<Vec<_>>()[..] {
                    [b"id"] => &mut entry.id,
                    [b"pkgname"] => &mut entry.package,
                    // Other kinds of launchable are services and addresses; the desktop file comes first.
                    [b"launchable"] if entry.launch.is_empty() => &mut entry.launch,
                    [b"provides", b"id"] => {
                        entry.provides.push(String::new());
                        let last = entry.provides.len() - 1;
                        &mut entry.provides[last]
                    }
                    _ => {
                        buffer.clear();
                        continue;
                    }
                };
                into.push_str(String::from_utf8_lossy(words.as_ref()).trim());
            }
            Event::End(_) => {
                path.pop();
                if path.len() == 1 {
                    std::mem::take(&mut entry).finish(apps);
                }
            }
            Event::Eof => return Ok(()),
            _ => {}
        }
        buffer.clear();
    }
}

/// DEP-11: a YAML document for each component. Only plain values at the first level and the lists `Provides: ids:` and
/// `Launchable: desktop-id:` are read, so no YAML reader is needed.
fn yaml(text: impl BufRead, apps: &mut Vec<App>) -> Result<()> {
    let value = |text: &str| text.trim().trim_matches(['\'', '"']).to_owned();
    let mut entry = Entry::default();
    let mut section = String::new();
    // The list inside a section.
    let mut list = String::new();
    for line in text.lines() {
        let line = line?;
        if line == "---" {
            std::mem::take(&mut entry).finish(apps);
            section.clear();
        } else if !line.starts_with([' ', '-', '#']) {
            let (key, rest) = line.split_once(':').unwrap_or((&line, ""));
            key.clone_into(&mut section);
            list.clear();
            match key {
                "Type" => entry.desktop = value(rest) == "desktop-application",
                "ID" => entry.id = value(rest),
                "Package" => entry.package = value(rest),
                _ => {}
            }
        } else if section == "Provides" || section == "Launchable" {
            match (line.trim_start().strip_prefix("- "), list.as_str()) {
                (Some(id), "ids:") => entry.provides.push(value(id)),
                (Some(id), "desktop-id:") if entry.launch.is_empty() => entry.launch = value(id),
                (Some(_), _) => {}
                (None, _) => line.trim().clone_into(&mut list),
            }
        }
    }
    entry.finish(apps);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    const XML: &str = r#"<?xml version="1.0"?><components version="0.16" origin="archlinux-arch-extra">
<component type="desktop-application"><id>org.gimp.GIMP</id><name>GIMP</name><pkgname>gimp</pkgname>
<launchable type="desktop-id">gimp.desktop</launchable><provides><id>gimp.desktop</id><binary>gimp</binary></provides><releases><release version="3"><description><p>id</p></description></release></releases></component>
<component type="addon"><id>org.gimp.GIMP.help</id><pkgname>gimp-help</pkgname></component>
<component type="desktop"><id>org.a.A.desktop</id><pkgname>--root=x</pkgname></component>
<component type="desktop"><id>org.b.B.desktop</id><pkgname>b++</pkgname></component></components>"#;
    const YAML: &str = "---\nFile: DEP-11\nVersion: '1.0'\nOrigin: ubuntu\n---\nType: desktop-application\nID: org.gimp.GIMP\n\
        Package: gimp\nName:\n  C: GIMP\n  de: 'ID: x'\nIcon:\n  cached:\n  - name: gimp.png\nProvides:\n  binaries:\n  \
        - gimp\n  ids:\n  - gimp.desktop\n  mediatypes:\n  - image/png\nLaunchable:\n  desktop-id:\n  - gimp.desktop\nReleases:\n- version: '3'\n---\nType: addon\n\
        ID: org.x.X\nPackage: x\n---\nType: desktop-application\nID: '0ad.desktop'\nPackage: 0ad\n";

    #[test]
    fn both_formats_name_the_package_of_an_app() -> Result<()> {
        let tmp = tempfile::tempdir()?;
        for (dir, name, text) in [("xml", "extra.xml", XML), ("yaml", "main.yml", YAML)] {
            std::fs::create_dir_all(tmp.path().join(dir))?;
            std::fs::write(tmp.path().join(dir).join(name), text)?;
        }
        std::fs::write(tmp.path().join("yaml/icons.tar"), "")?;
        let (files, newest) = find(&[tmp.path().to_owned()]);
        assert!(files.len() == 2 && newest.is_some());

        let arch = load(&files[..1]);
        assert_eq!(arch.len(), 2, "an add-on and a name that reads as an option are no apps: {arch:?}");
        let arch = Index::new(&arch);
        assert_eq!(arch.package("org.gimp.GIMP"), Some("gimp"));
        assert_eq!(arch.package("gimp"), Some("gimp"), "a name it stands in for");
        assert_eq!(arch.package("org.b.B"), Some("b++"));

        let ubuntu = load(&files[1..]);
        assert_eq!(ubuntu.len(), 2, "{ubuntu:?}");
        assert_eq!(ubuntu[0].ids, ["org.gimp.gimp", "gimp"], "neither a program nor a file type");
        let ubuntu = Index::new(&ubuntu);
        assert_eq!(ubuntu.package("org.gimp.GIMP.desktop"), Some("gimp"));
        assert_eq!(ubuntu.package("0ad"), Some("0ad"));
        for (index, id, launch) in
            [(&arch, "org.gimp.GIMP", "gimp"), (&arch, "org.b.B", "org.b.B"), (&ubuntu, "gimp", "gimp")]
        {
            assert_eq!(index.app(id).map(|a| a.launch.as_str()), Some(launch), "{id}");
        }
        assert_eq!(ubuntu.package("image/png"), None);
        Ok(())
    }
}
