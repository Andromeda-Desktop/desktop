//! Downloaded app files: what one is, whether it fits this computer, and which app of the catalogue it is. The reading is
//! done by andromeda-app-file in its sandbox; nothing of the file runs.

use std::cmp::Ordering;
use std::collections::VecDeque;
use std::fs::{self, File};
use std::io::{BufRead, BufReader, Read};
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};

use andromeda_app_file::{Kind, Look};
use anyhow::{Context, Result, bail};
use sha2::{Digest, Sha256};

use crate::android::{self, Inspected, Runner};
use crate::catalogue::{App, Catalogue};
use crate::flatpak::Failure;

/// Windows that are open at once have a file each; the oldest is forgotten first.
const KEEP: usize = 8;
const MAX_ICON: u64 = andromeda_app_file::MAX_ICON;

/// The file as it was when it was looked at. Another one under the same name is another file.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Stamp {
    device: u64,
    inode: u64,
    size: u64,
    changed: (i64, i64),
}

impl Stamp {
    pub fn of(file: &File) -> Result<Self> {
        let meta = file.metadata()?;
        if !meta.is_file() {
            bail!("not a file");
        }
        let changed = (meta.mtime(), meta.mtime_nsec());
        Ok(Self { device: meta.dev(), inode: meta.ino(), size: meta.len(), changed })
    }

    /// For a window that asks for the install of what it showed.
    pub fn text(&self) -> String {
        format!("{}-{}-{}-{}.{}", self.device, self.inode, self.size, self.changed.0, self.changed.1)
    }
}

/// A file that was looked at, for the install that may follow.
#[derive(Clone, Debug)]
pub struct Seen {
    pub path: PathBuf,
    pub stamp: Stamp,
    pub look: Look,
    /// Only of a Debian package: the helper installs exactly these bytes.
    pub sha256: String,
    /// The icon's file, or empty.
    pub icon: PathBuf,
    /// Only of an Android app, once droiduin was asked.
    pub android: Option<Inspected>,
}

impl Seen {
    /// The file again, if it is still the one that was looked at.
    pub fn open(&self) -> Result<File> {
        let file =
            File::open(&self.path).map_err(|e| Failure::error("gone", format!("{}: {e}", self.path.display())))?;
        if Stamp::of(&file)? != self.stamp {
            return Err(Failure::error("changed", format!("{} changed", self.path.display())));
        }
        Ok(file)
    }
}

/// Asks droiduin about an Android app and fills in what the file does not tell in the sandbox. What it can't read it can't
/// install either, and says why. Blocking.
pub fn ask_runner(seen: &mut Seen, runner: &Runner, icons: &Path) -> Result<()> {
    fs::create_dir_all(icons)?;
    let icon = tempfile::Builder::new().prefix("icon-").suffix(".png").tempfile_in(icons)?;
    let found = match runner.inspect(&seen.path, seen.look.bundle, icon.path()) {
        Ok(found) => found,
        Err(e) => {
            log::warn!("{}: {e:#}", seen.path.display());
            Inspected { refused: format!("{e:#}"), ..Inspected::default() }
        }
    };
    let mut head = [0; 8];
    if File::open(icon.path())?.read(&mut head)? == head.len() && head == *b"\x89PNG\r\n\x1a\n" {
        seen.icon = icon.keep()?.1;
    }
    let look = &mut seen.look;
    look.name.clone_from(&found.name);
    look.version.clone_from(&found.version);
    look.package.clone_from(&found.package);
    look.no_app = found.no_app;
    if !found.package.is_empty() {
        look.launch = android::launch(&found.package);
    }
    seen.android = Some(found);
    Ok(())
}

#[derive(Debug, Default)]
pub struct Files(VecDeque<Seen>);

impl Files {
    pub fn put(&mut self, seen: Seen) {
        self.0.retain(|other| other.path != seen.path);
        self.0.push_back(seen);
        while self.0.len() > KEEP {
            if let Some(old) = self.0.pop_front() {
                let _ = fs::remove_file(old.icon);
            }
        }
    }

    pub fn get(&self, path: &Path) -> Option<&Seen> {
        self.0.iter().find(|seen| seen.path == path)
    }
}

/// The program that reads the files; the variable is only for tests.
pub fn reader() -> Command {
    let program = std::env::var_os("ANDROMEDA_APP_FILE")
        .map_or_else(|| "/usr/lib/andromeda/andromeda-app-file".into(), PathBuf::from);
    let mut command = Command::new(program);
    command.env_clear().stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    command
}

/// A look that goes on: the first step is here, the second takes until the whole file is read.
pub struct Looking {
    path: PathBuf,
    stamp: Stamp,
    file: File,
    child: Child,
    out: BufReader<std::process::ChildStdout>,
}

/// Opens `path` and tells what its first bytes say. Blocking, a moment.
pub fn look(path: &Path, languages: &[String]) -> Result<(Look, Looking)> {
    let file = File::open(path).map_err(|e| Failure::error("gone", format!("{}: {e}", path.display())))?;
    let stamp = Stamp::of(&file)?;
    // A copy of the descriptor would share its place in the file.
    let input = File::open(path)?;
    let mut child = reader().arg("look").args(languages).stdin(input).spawn().context("andromeda-app-file")?;
    let mut out = BufReader::new(child.stdout.take().context("no output")?);
    let first = line(&mut out);
    let mut looking = Looking { path: path.to_owned(), stamp, file, child, out };
    match first {
        Ok(look) => Ok((look, looking)),
        Err(_) => Err(looking.trouble()),
    }
}

fn line(out: &mut impl BufRead) -> Result<Look> {
    let mut line = String::new();
    out.take(8 * 1024 * 1024).read_line(&mut line)?;
    serde_json::from_str(&line).context("the answer")
}

impl Looking {
    fn trouble(&mut self) -> anyhow::Error {
        let mut said = String::new();
        if let Some(err) = &mut self.child.stderr {
            let _ = err.take(4096).read_to_string(&mut said);
        }
        let _ = self.child.wait();
        Failure::error("broken", format!("{}: {}", self.path.display(), said.trim()))
    }

    /// Without the rest.
    pub fn only(self, look: Look) -> Seen {
        Seen {
            path: self.path.clone(),
            stamp: self.stamp,
            look,
            sha256: String::new(),
            icon: PathBuf::new(),
            android: None,
        }
    }

    /// The rest, with the icon in `icons`. Blocking, seconds for a large package.
    pub fn rest(mut self, icons: &Path) -> Result<Seen> {
        let Ok(look) = line(&mut self.out) else { return Err(self.trouble()) };
        let mut bytes = Vec::new();
        (&mut self.out).take(MAX_ICON).read_to_end(&mut bytes)?;
        self.child.wait()?;
        let mut icon = PathBuf::new();
        if !bytes.is_empty() && matches!(look.icon.as_str(), "png" | "svg") {
            fs::create_dir_all(icons)?;
            let kind = format!(".{}", look.icon);
            let mut file = tempfile::Builder::new().prefix("icon-").suffix(&kind).tempfile_in(icons)?;
            std::io::Write::write_all(&mut file, &bytes)?;
            icon = file.keep()?.1;
        }
        let sha256 = if look.kind == Kind::Deb && !look.cut { digest(&mut self.file)? } else { String::new() };
        Ok(Seen { path: self.path.clone(), stamp: self.stamp, look, sha256, icon, android: None })
    }
}

impl Drop for Looking {
    fn drop(&mut self) {
        // Ended already, unless nobody wanted the rest.
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn digest(file: &mut File) -> Result<String> {
    let mut hash = Sha256::new();
    std::io::copy(file, &mut hash)?;
    Ok(hash.finalize().iter().fold(String::new(), |text, byte| text + &format!("{byte:02x}")))
}

/// Where the looked-at icons lie until the service ends.
pub fn icons() -> PathBuf {
    let cache = std::env::var_os("XDG_CACHE_HOME").map(PathBuf::from).filter(|p| p.is_absolute());
    let cache = cache.or_else(|| Some(PathBuf::from(std::env::var_os("HOME")?).join(".cache")));
    cache.unwrap_or_else(std::env::temp_dir).join("andromeda/app-files")
}

/// The pictures of the files that were looked at before.
pub fn forget_icons() {
    let _ = fs::remove_dir_all(icons());
}

/// The way a Debian package names this computer's processor.
pub fn architecture() -> &'static str {
    match std::env::consts::ARCH {
        "x86_64" => "amd64",
        "aarch64" => "arm64",
        "x86" => "i386",
        "arm" => "armhf",
        other => other,
    }
}

/// Where the browser says the file came from: the address of the page or of the file, only http and https.
pub fn origin(path: &Path) -> Option<String> {
    ["user.xdg.referrer.url", "user.xdg.origin.url"].iter().find_map(|name| {
        let mut value = vec![0; 4096];
        let length = rustix::fs::getxattr(path, *name, &mut value).ok()?;
        value.truncate(length);
        let address = String::from_utf8(value).ok()?;
        host(&address).is_some().then_some(address)
    })
}

/// `www.example.org` of `https://www.example.org/x`.
pub fn host(address: &str) -> Option<&str> {
    let rest = address.strip_prefix("https://").or_else(|| address.strip_prefix("http://"))?;
    let host = rest.split(['/', '?', '#']).next()?.rsplit('@').next()?.split(':').next()?;
    let plain = |b: u8| b.is_ascii_alphanumeric() || b == b'.' || b == b'-';
    (host.contains('.') && host.bytes().all(plain)).then_some(host)
}

/// "Obsidian-1.15.1-x86_64.AppImage" is Obsidian, 1.15.1: for a file that tells nothing itself.
pub fn from_name(path: &Path) -> (String, String) {
    let stem = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let lower = stem.to_lowercase();
    let end = [".appimage", ".deb", ".apk", ".apks", ".apkm", ".xapk"]
        .iter()
        .find_map(|e| lower.strip_suffix(e))
        .map_or(stem.len(), str::len);
    let stem = stem.get(..end).unwrap_or(&stem);
    // "name (1)", the browser's second copy.
    let stem = stem.split(" (").next().unwrap_or(stem);
    let mut name = Vec::new();
    let mut version = String::new();
    for part in stem.split(['-', '_', ' ']) {
        let number = part.strip_prefix(['v', 'V']).unwrap_or(part);
        if number.starts_with(|c: char| c.is_ascii_digit()) && number.contains('.') {
            number.clone_into(&mut version);
            break;
        }
        let machine =
            ["x86", "x86_64", "x64", "amd64", "arm64", "aarch64", "linux", "64", "i386", "android", "universal"];
        if machine.contains(&part.to_lowercase().as_str()) {
            break;
        }
        name.push(part);
    }
    let name = name.join(" ");
    (if name.is_empty() { stem.to_owned() } else { name }, version)
}

/// "balena-etcher" as a title until the package's own name is read.
pub fn title(package: &str) -> String {
    let word = |word: &str| {
        let mut letters = word.chars();
        letters.next().map_or_else(String::new, |first| first.to_uppercase().chain(letters).collect())
    };
    package.split(['-', '_']).map(word).collect::<Vec<_>>().join(" ")
}

fn squeezed(text: &str) -> String {
    text.chars().filter(|c| c.is_alphanumeric()).flat_map(char::to_lowercase).collect()
}

/// The same app in the catalogue. An id that both have settles it. A name alone does not, because many apps are called
/// Notes: something else has to tie them together, the maker, the address of the project or the id.
pub fn same_app<'a>(catalogue: &'a Catalogue, look: &Look, origin: Option<&str>) -> Option<&'a App> {
    // An Android app of the same name has the package of its Linux version, where the makers use one id for both.
    let package = if look.kind == Kind::Apk { look.package.as_str() } else { "" };
    let ids = [&look.component, &look.launch, &look.window, package].map(andromeda_packages::plain);
    let by_id = |app: &&App| ids.iter().any(|id| id.contains('.') && *id == andromeda_packages::plain(&app.id));
    if let Some(app) = catalogue.apps.iter().find(by_id) {
        return Some(app);
    }
    let name = squeezed(&look.name);
    if name.len() < 3 {
        return None;
    }
    let mut named = catalogue.apps.iter().filter(|app| {
        let theirs = squeezed(&app.name);
        // "Joplin" and "Joplin Desktop".
        theirs == name || theirs.strip_suffix("desktop") == Some(&name) || name.strip_suffix("desktop") == Some(&theirs)
    });
    let app = named.next()?;
    if named.next().is_some() {
        return None;
    }
    let parts: Vec<String> = app.id.split('.').map(squeezed).collect();
    let project = |address: &str| {
        let Some(host) = host(address) else { return false };
        let site = host.trim_start_matches("www.");
        if site == "github.com" || site == "gitlab.com" {
            // github.com/owner/project: the owner stands in the id ("io.github.owner.Project", "com.owner.x").
            let owner = address.split('/').nth(3).map(squeezed).unwrap_or_default();
            return owner.len() > 2 && parts.contains(&owner);
        }
        let mut labels: Vec<String> = site.split('.').map(squeezed).collect();
        labels.reverse();
        labels.len() > 1 && parts.starts_with(&labels)
    };
    let maker = squeezed(&look.maker);
    let tied = project(&look.homepage)
        || origin.is_some_and(project)
        || (maker.len() > 2 && maker == squeezed(&app.developer))
        || (!look.package.is_empty() && parts.last() == Some(&squeezed(&look.package)) && parts.len() > 2);
    tied.then_some(app)
}

/// Which of two versions is newer, number by number: "1.10" after "1.9". `None` when they cannot be compared. The number of
/// a build, as in "1.19.1+66" or "1.4.0-2", counts only when both have one.
pub fn compare(a: &str, b: &str) -> Option<Ordering> {
    let (mut a, mut b) = (a, b);
    for mark in ['+', '-'] {
        if a.contains(mark) != b.contains(mark) {
            a = a.split(mark).next().unwrap_or(a);
            b = b.split(mark).next().unwrap_or(b);
        }
    }
    let numbers = |text: &str| {
        let text = text.trim_start_matches(['v', 'V']);
        let numbers: Vec<u64> = text.split(['.', '-', '+', '_']).map_while(|part| part.parse().ok()).collect();
        (!numbers.is_empty()).then_some(numbers)
    };
    let (mut a, mut b) = (numbers(a)?, numbers(b)?);
    let length = a.len().max(b.len());
    a.resize(length, 0);
    b.resize(length, 0);
    Some(a.cmp(&b))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn app(id: &str, name: &str, developer: &str) -> App {
        App { id: id.into(), name: name.into(), developer: developer.into(), ..App::default() }
    }

    #[test]
    fn a_name_alone_never_makes_it_the_same_app() {
        let catalogue = Catalogue::of(vec![
            app("org.gnome.Weather", "Weather", "The GNOME Project"),
            app("md.obsidian.Obsidian", "Obsidian", "Obsidian"),
            app("com.vscodium.codium", "VSCodium", "VSCodium Team"),
            app("org.localsend.localsend_app", "LocalSend", "Tien Do Nam"),
            app("com.rustdesk.RustDesk", "RustDesk", "RustDesk"),
        ]);
        let look = |name: &str| Look { name: name.into(), ..Look::default() };
        let same = |look: &Look, origin| same_app(&catalogue, look, origin).map(|app| app.id.as_str());
        assert_eq!(same(&look("Weather"), None), None);
        assert_eq!(same(&look("Weather"), Some("https://github.com/someone/weather")), None);
        let id = Look { launch: "md.obsidian.Obsidian".into(), ..look("Something") };
        assert_eq!(same(&id, None), Some("md.obsidian.Obsidian"));
        let window = Look { window: "org.localsend.localsend_app".into(), ..look("LocalSend") };
        assert_eq!(same(&window, None), Some("org.localsend.localsend_app"));
        let site = Look { homepage: "https://vscodium.com/".into(), ..look("VSCodium") };
        assert_eq!(same(&site, None), Some("com.vscodium.codium"));
        let origin = Some("https://github.com/rustdesk/rustdesk/releases/download/x");
        assert_eq!(same(&look("rustdesk"), origin), Some("com.rustdesk.RustDesk"));
        assert_eq!(same(&look("Etcher"), None), None);
        let android = Look { kind: Kind::Apk, package: "com.rustdesk.rustdesk".into(), ..look("Remote") };
        assert_eq!(same(&android, None), Some("com.rustdesk.RustDesk"));
        assert_eq!(same(&Look { kind: Kind::Deb, ..android }, None), None);
    }

    #[test]
    fn a_file_name_stands_in_for_what_the_file_does_not_tell() {
        let name = |name: &str| from_name(Path::new(name));
        assert_eq!(name("/d/Ghostty-1.4.0-x86_64.AppImage"), ("Ghostty".into(), "1.4.0".into()));
        assert_eq!(name("My_Paint_v2.0 (1).appimage"), ("My Paint".into(), "2.0".into()));
        assert_eq!(name("tool-x86_64.AppImage"), ("tool".into(), String::new()));
        assert_eq!(name("1.2.AppImage"), ("1.2".into(), "1.2".into()));
        assert_eq!(name("LocalSend-1.17.0-android-arm64v8.apk"), ("LocalSend".into(), "1.17.0".into()));
        assert_eq!(name("notes-android.xapk"), ("notes".into(), String::new()));
        assert_eq!(title("balena-etcher"), "Balena Etcher");
    }

    #[test]
    fn versions_compare_as_numbers() {
        assert_eq!(compare("1.10.0", "1.9"), Some(Ordering::Greater));
        assert_eq!(compare("v2.0", "2"), Some(Ordering::Equal));
        assert_eq!(compare("1.19.1+66", "1.19.1"), Some(Ordering::Equal));
        assert_eq!(compare("1.19.1+66", "1.19.1+70"), Some(Ordering::Less));
        assert_eq!(compare("1.4.0-2", "1.4.0"), Some(Ordering::Equal));
        assert_eq!(compare("nightly", "2"), None);
    }

    #[test]
    fn an_address_shows_its_host_and_nothing_made_up() {
        assert_eq!(host("https://user@github.com:443/a/b"), Some("github.com"));
        assert_eq!(host("ftp://a.org"), None);
        assert_eq!(host("https://a.org\u{202e}gro.b/x"), None);
    }
}
