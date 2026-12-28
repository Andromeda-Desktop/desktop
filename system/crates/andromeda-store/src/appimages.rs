//! `AppImage`s that a person installed or opens once. Each installed one has a folder of its own with all it needs and one
//! desktop file, so taking it away leaves nothing. For this user, so without a password.
//!
//! The first `AppImage`s start only with the FUSE 2 library, which today's distributions leave out. Those are unpacked
//! when they are installed and start from their folder; the others stay one file.

use std::fs::{self, File, OpenOptions, Permissions};
use std::io::{ErrorKind, Read, Write};
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, Instant};

use andromeda_app_file::{Look, desktop, unpack};
use anyhow::{Context, Result, bail, ensure};
use libflatpak::gio::Cancellable;
use libflatpak::gio::prelude::CancellableExt;
use serde::{Deserialize, Serialize};

use crate::app_files::{self, Seen};
use crate::flatpak::Failure;

const RECORD: &str = "about";
/// Stays free after an install.
const SPARE: u64 = 200 * 1024 * 1024;
/// How long a file that only it can read may take to unpack itself.
const OWN_UNPACK: Duration = Duration::from_secs(120);

/// An installed `AppImage`, as its folder tells.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Installed {
    /// The name of its folder.
    pub key: String,
    pub name: String,
    pub summary: String,
    pub version: String,
    pub maker: String,
    /// The desktop file that starts it, without ".desktop".
    pub launch: String,
    /// A file in its folder, or empty.
    pub icon: String,
    pub bytes: u64,
    /// Unix seconds.
    pub since: i64,
}

/// The folders of one person; tests have their own.
#[derive(Clone, Debug)]
pub struct Place {
    apps: PathBuf,
    entries: PathBuf,
    once: PathBuf,
    /// Desktop files of everyone, whose names must not be taken.
    shared: Vec<PathBuf>,
}

impl Place {
    pub fn get() -> Result<Self> {
        let home = std::env::var_os("HOME").map(PathBuf::from).filter(|p| p.is_absolute()).context("no HOME")?;
        let folder = |name: &str, other: &str| {
            std::env::var_os(name).map(PathBuf::from).filter(|p| p.is_absolute()).unwrap_or_else(|| home.join(other))
        };
        let data = folder("XDG_DATA_HOME", ".local/share");
        let shared = std::env::var("XDG_DATA_DIRS").ok().filter(|dirs| !dirs.is_empty());
        let shared = shared.unwrap_or_else(|| "/usr/local/share:/usr/share".to_owned());
        Ok(Self {
            apps: data.join("andromeda/apps"),
            entries: data.join("applications"),
            once: folder("XDG_CACHE_HOME", ".cache").join("andromeda/open-once"),
            shared: shared.split(':').map(|dir| Path::new(dir).join("applications")).collect(),
        })
    }

    /// The installed ones, by folder. One without a record was never finished.
    pub fn installed(&self) -> Vec<Installed> {
        let Ok(folders) = fs::read_dir(&self.apps) else { return Vec::new() };
        let mut found: Vec<Installed> = folders
            .flatten()
            .filter(|entry| !entry.file_name().to_string_lossy().starts_with('.'))
            .filter_map(|entry| {
                let app: Installed = serde_json::from_slice(&fs::read(entry.path().join(RECORD)).ok()?).ok()?;
                (entry.file_name().to_string_lossy() == app.key.as_str()).then_some(app)
            })
            .collect();
        found.sort_by(|a, b| a.key.cmp(&b.key));
        found
    }

    /// The installed one that `look` is a version of.
    pub fn version_of(&self, look: &Look, name: &str) -> Option<Installed> {
        let wanted = key(look, name);
        self.installed().into_iter().find(|app| app.key == wanted && (look.name.is_empty() || app.name == look.name))
    }

    /// Clears what an install that was cut off, a removal of an open app or a power cut left. Blocking.
    pub fn tidy(&self) {
        for entry in fs::read_dir(&self.apps).into_iter().flatten().flatten() {
            if entry.file_name().to_string_lossy().starts_with('.') && !in_use(&entry.path()) {
                let _ = fs::remove_dir_all(entry.path());
            }
        }
        for entry in fs::read_dir(&self.once).into_iter().flatten().flatten() {
            let unit = unit(&entry.file_name().to_string_lossy());
            let running = Command::new("systemctl").args(["--user", "is-active", "--quiet", &unit]).status();
            if running.is_ok_and(|status| !status.success()) {
                let _ = fs::remove_dir_all(entry.path());
            }
        }
    }

    /// Installs the file, or puts it in the place of the version that is here. Until the last step nothing of it shows, and
    /// a failure or a cancel leaves everything as it was. Blocking.
    pub fn install(
        &self,
        seen: &Seen,
        cancel: &Cancellable,
        progress: &dyn Fn(u64, u64),
        now: i64,
    ) -> Result<Installed> {
        let (from_name, version) = app_files::from_name(&seen.path);
        let mut look = seen.look.clone();
        let mut icon = fs::read(&seen.icon).unwrap_or_default();
        fs::create_dir_all(&self.apps).context("the folder for apps")?;
        let work = tempfile::Builder::new().prefix(".new-").tempdir_in(&self.apps)?;
        let run = bring(seen, work.path(), cancel, progress)?;
        if look.closed {
            match own_words(&run, work.path(), cancel) {
                Ok((found, picture)) => (look, icon) = (found, picture),
                Err(e) if cancel.is_cancelled() => return Err(e),
                Err(e) => log::warn!("{}: {e:#}", seen.path.display()),
            }
        }
        if look.name.is_empty() {
            look.name = from_name;
        }
        if look.version.is_empty() {
            look.version = version;
        }
        let mut key = key(&look, &look.name);
        let here = self.installed();
        // Another app that has the same file name keeps its place.
        while here.iter().any(|app| app.key == key && app.name != look.name) {
            key.push_str("-2");
        }
        let before = here.into_iter().find(|app| app.key == key);
        let home = self.apps.join(&key);
        let launch = before.as_ref().map_or_else(|| self.free_entry(&look, &key), |app| app.launch.clone());

        let mut kept_icon = String::new();
        if !icon.is_empty() {
            let name = format!("icon.{}", if look.icon == "svg" { "svg" } else { "png" });
            write(&work.path().join(&name), &icon, 0o644)?;
            kept_icon = home.join(name).to_string_lossy().into_owned();
        }
        let program = home.join(run.strip_prefix(work.path())?);
        let entry = entry(&look, &program, &kept_icon, &key);
        let app = Installed {
            key,
            name: look.name,
            summary: look.summary,
            version: look.version,
            maker: look.maker,
            launch,
            icon: kept_icon,
            bytes: size(work.path()),
            since: before.as_ref().map_or(now, |app| app.since),
        };
        write(&work.path().join(RECORD), &serde_json::to_vec_pretty(&app)?, 0o644)?;
        rustix::fs::sync();
        if cancel.is_cancelled() {
            bail!("cancelled");
        }
        self.settle(work, &home, &app, &entry)?;
        Ok(app)
    }

    /// The new folder takes the old one's place, then the desktop file. If the second fails, the first goes back.
    fn settle(&self, work: tempfile::TempDir, home: &Path, app: &Installed, entry: &str) -> Result<()> {
        let old = self.apps.join(format!(".old-{}-{}", app.key, std::process::id()));
        let _ = fs::remove_dir_all(&old);
        let had = home.exists();
        if had {
            fs::rename(home, &old)?;
        }
        let new = work.keep();
        let placed = fs::set_permissions(&new, Permissions::from_mode(0o700))
            .and_then(|()| fs::rename(&new, home))
            .map_err(anyhow::Error::from)
            .and_then(|()| self.write_entry(&app.launch, entry));
        if let Err(e) = placed {
            let _ = fs::remove_dir_all(home);
            let _ = fs::remove_dir_all(&new);
            if had {
                let _ = fs::rename(&old, home);
            }
            return Err(e);
        }
        if had && !in_use(&old) {
            let _ = fs::remove_dir_all(&old);
        }
        self.tell_desktop();
        Ok(())
    }

    fn write_entry(&self, launch: &str, text: &str) -> Result<()> {
        fs::create_dir_all(&self.entries)?;
        let mut file = tempfile::NamedTempFile::new_in(&self.entries)?;
        file.write_all(text.as_bytes())?;
        file.as_file().set_permissions(Permissions::from_mode(0o644))?;
        file.persist(self.entries.join(format!("{launch}.desktop")))?;
        Ok(())
    }

    /// The app's own name for its desktop file, so its windows find it, unless another app has that name.
    fn free_entry(&self, look: &Look, key: &str) -> String {
        let name = if look.launch.is_empty() { key.to_owned() } else { file_name(&look.launch) };
        let file = format!("{name}.desktop");
        let taken = self.entries.join(&file).exists() || self.shared.iter().any(|dir| dir.join(&file).exists());
        if taken { format!("{name}-appimage") } else { name }
    }

    /// The types of files that the apps open.
    fn tell_desktop(&self) {
        let _ = Command::new("update-desktop-database").arg("-q").arg(&self.entries).status();
    }

    /// Takes the app away. One that is open keeps its files until it is closed. Blocking.
    pub fn remove(&self, key: &str) -> Result<()> {
        let app = self.installed().into_iter().find(|app| app.key == key);
        let app = app.ok_or_else(|| Failure::error("gone", format!("{key} is not installed")))?;
        let entry = self.entries.join(format!("{}.desktop", file_name(&app.launch)));
        // Only the one that was written for it.
        if fs::read_to_string(&entry).is_ok_and(|text| text.contains(&format!("\n{MARK}={key}\n"))) {
            fs::remove_file(&entry)?;
        }
        let old = self.apps.join(format!(".old-{key}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&old);
        fs::rename(self.apps.join(key), &old)?;
        if !in_use(&old) {
            let _ = fs::remove_dir_all(&old);
        }
        self.tell_desktop();
        Ok(())
    }

    /// Opens the file without installing it: a copy that systemd runs, and deletes when the app is closed. Blocking until
    /// it is started.
    pub fn open_once(&self, seen: &Seen, environment: &[(String, String)]) -> Result<()> {
        fs::create_dir_all(&self.once)?;
        let work = tempfile::Builder::new().prefix("a").tempdir_in(&self.once)?;
        let run = bring(seen, work.path(), &Cancellable::new(), &|_, _| {})?;
        let id = work.path().file_name().context("no name")?.to_string_lossy().into_owned();
        let mut start = Command::new("systemd-run");
        start.args(["--user", "--collect", "--quiet", "--slice=app.slice", &format!("--unit={}", unit(&id))]);
        // An app may start another process and end; it is closed when the last one is.
        start.args(["--property=ExitType=cgroup"]);
        let folder = work.path().to_string_lossy().replace('\\', "\\\\").replace('"', "\\\"");
        // systemd-run writes a "%" of it for systemd itself; the ":" is for a "$".
        start.arg(format!("--property=ExecStopPost=:/bin/rm -rf -- \"{folder}\""));
        for (name, value) in environment {
            start.arg(format!("--setenv={name}={value}"));
        }
        start.arg("--").arg(&run).args(arguments(&seen.look.desktop));
        let done = start.output().context("systemd-run")?;
        ensure!(done.status.success(), "systemd-run: {}", String::from_utf8_lossy(&done.stderr).trim());
        // It is systemd's to delete now.
        let _ = work.keep();
        Ok(())
    }
}

/// Written into every desktop file made here.
const MARK: &str = "X-Andromeda-AppFile";

fn unit(id: &str) -> String {
    format!("app-andromeda-once-{id}.service")
}

/// Letters, digits, ".", "_" and "-", and never a hidden or an empty name.
fn file_name(name: &str) -> String {
    let plain = |c: char| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '-' };
    let name: String = name.chars().map(plain).take(120).collect();
    let name = name.trim_start_matches(['.', '-']);
    if name.is_empty() { "app".to_owned() } else { name.to_owned() }
}

fn key(look: &Look, name: &str) -> String {
    file_name(if look.launch.is_empty() { name } else { &look.launch }).to_lowercase()
}

/// The folder an install of the file goes to, as far as the file tells before it.
pub fn key_of(seen: &Seen) -> String {
    let named = seen.look.name.is_empty().then(|| app_files::from_name(&seen.path).0);
    key(&seen.look, named.as_deref().unwrap_or(&seen.look.name))
}

fn write(path: &Path, bytes: &[u8], mode: u32) -> Result<()> {
    let mut file = OpenOptions::new().write(true).create_new(true).mode(mode).open(path)?;
    Ok(file.write_all(bytes)?)
}

fn size(folder: &Path) -> u64 {
    let entries = fs::read_dir(folder).into_iter().flatten().flatten();
    let bytes = |entry: fs::DirEntry| match entry.metadata() {
        Ok(meta) if meta.is_dir() => size(&entry.path()),
        Ok(meta) => meta.len(),
        Err(_) => 0,
    };
    entries.map(bytes).sum()
}

/// A program runs from `folder`.
fn in_use(folder: &Path) -> bool {
    let folder = folder.to_string_lossy();
    let processes = fs::read_dir("/proc").into_iter().flatten().flatten();
    processes
        .filter(|entry| entry.file_name().to_string_lossy().starts_with(|c: char| c.is_ascii_digit()))
        .any(|entry| fs::read_to_string(entry.path().join("maps")).is_ok_and(|maps| maps.contains(&*folder)))
}

/// `AppImage`s mount themselves through FUSE; without it only an unpacked one starts.
fn fuse_works() -> bool {
    let path = std::env::var_os("PATH").unwrap_or_default();
    let has = |name: &str| std::env::split_paths(&path).any(|dir| dir.join(name).is_file());
    Path::new("/dev/fuse").exists() && (has("fusermount3") || has("fusermount"))
}

/// Brings the app into `folder` and returns the program that starts it.
fn bring(seen: &Seen, folder: &Path, cancel: &Cancellable, progress: &dyn Fn(u64, u64)) -> Result<PathBuf> {
    let mut source = seen.open()?;
    let look = &seen.look;
    let unpacks = !look.closed && (look.old_runtime || !fuse_works());
    let need = if unpacks { look.installed } else { look.size };
    let free = rustix::fs::statvfs(folder).map_or(u64::MAX, |fs| fs.f_bavail.saturating_mul(fs.f_frsize));
    if need.saturating_add(SPARE) > free {
        return Err(Failure::error("space", format!("{need} bytes are needed and {free} are free")));
    }
    progress(0, need);
    if !unpacks {
        let name = seen.path.file_name().map(|n| file_name(&n.to_string_lossy())).unwrap_or_default();
        let program = folder.join(name);
        copy(&mut source, &program, cancel, &|done| progress(done, need))?;
        return Ok(program);
    }
    let files = folder.join("files");
    fs::create_dir(&files)?;
    let mut child = app_files::reader().arg("unpack").stdin(File::open(&seen.path)?).spawn()?;
    let mut out = child.stdout.take().context("no output")?;
    let mut more = |done: u64| {
        progress(done.min(need), need);
        !cancel.is_cancelled()
    };
    let received = unpack::receive(&mut out, &files, &mut more);
    drop(out);
    if received.is_err() {
        let _ = child.kill();
    }
    let mut said = String::new();
    if let Some(err) = &mut child.stderr {
        let _ = err.take(4096).read_to_string(&mut said);
    }
    child.wait()?;
    received.with_context(|| said.trim().to_owned()).map_err(no_space)?;
    let start = files.join("AppRun");
    let real = fs::canonicalize(&start).map_err(|_| Failure::error("broken", "it has no AppRun"))?;
    ensure!(real.starts_with(fs::canonicalize(&files)?), "AppRun leads out of the app's folder");
    fs::set_permissions(&real, Permissions::from_mode(0o755))?;
    // What the runtime tells the program about itself.
    let script = folder.join("start");
    write(
        &script,
        b"#!/bin/sh\nAPPDIR=$(dirname \"$(readlink -f \"$0\")\")/files\nexport APPDIR\nexec \"$APPDIR/AppRun\" \"$@\"\n",
        0o755,
    )?;
    Ok(script)
}

fn no_space(e: anyhow::Error) -> anyhow::Error {
    let full = e.chain().filter_map(|c| c.downcast_ref::<std::io::Error>()).any(|e| e.kind() == ErrorKind::StorageFull);
    if full { Failure::error("space", format!("{e:#}")) } else { e }
}

fn copy(source: &mut File, target: &Path, cancel: &Cancellable, progress: &dyn Fn(u64)) -> Result<()> {
    let mut file = OpenOptions::new().write(true).create_new(true).mode(0o755).open(target)?;
    // A disk that can share the bytes needs no time and no space.
    if rustix::fs::ioctl_ficlone(&file, &*source).is_ok() {
        return Ok(());
    }
    let mut part = vec![0; 1024 * 1024];
    let mut done = 0;
    loop {
        let got = source.read(&mut part)?;
        if got == 0 {
            return Ok(());
        }
        file.write_all(&part[..got]).map_err(|e| no_space(e.into()))?;
        done += got as u64;
        progress(done);
        ensure!(!cancel.is_cancelled(), "cancelled");
    }
}

/// What a file that only it can read says of itself: it unpacks itself into a folder of its own, which goes again. Only
/// after the person asked for the install, because this runs the file.
fn own_words(program: &Path, folder: &Path, cancel: &Cancellable) -> Result<(Look, Vec<u8>)> {
    let own = tempfile::Builder::new().prefix("own-").tempdir_in(folder)?;
    let mut child = Command::new(program)
        .arg("--appimage-extract")
        .current_dir(own.path())
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .spawn()?;
    let begun = Instant::now();
    while child.try_wait()?.is_none() {
        if cancel.is_cancelled() || begun.elapsed() > OWN_UNPACK {
            let _ = child.kill();
            let _ = child.wait();
            bail!("it did not unpack itself");
        }
        std::thread::sleep(Duration::from_millis(50));
    }
    let files = fs::canonicalize(own.path().join("squashfs-root"))?;
    let inside = |path: PathBuf| fs::canonicalize(path).ok().filter(|p| p.starts_with(&files) && p.is_file());
    let mut entries: Vec<PathBuf> = fs::read_dir(&files)?.flatten().map(|entry| entry.path()).collect();
    entries.sort();
    entries.retain(|path| path.extension().is_some_and(|e| e == "desktop"));
    for path in entries {
        let Some(real) = inside(path.clone()) else { continue };
        let text = fs::read_to_string(real)?;
        let entry = desktop::Entry::read(&text);
        if !entry.is_app() {
            continue;
        }
        let languages = crate::catalogue::user_languages();
        let icon = entry.get("Icon").to_owned();
        let pictures = [format!("{icon}.png"), format!("{icon}.svg"), ".DirIcon".to_owned()];
        let picture = pictures.iter().find_map(|name| fs::read(inside(files.join(name))?).ok()).unwrap_or_default();
        let svg = !picture.starts_with(b"\x89PNG");
        let look = Look {
            name: entry.text("Name", &languages),
            summary: entry.text("Comment", &languages),
            version: entry.get("X-AppImage-Version").to_owned(),
            launch: path.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default(),
            icon: if svg { "svg" } else { "png" }.to_owned(),
            desktop: text,
            ..Look::default()
        };
        return Ok((look, picture));
    }
    bail!("it has no desktop file")
}

/// `text` as one argument of an Exec line.
fn quoted(text: &str) -> String {
    let mut out = String::from("\"");
    for c in text.chars() {
        match c {
            // The value itself is a string with escapes, so each of these is written twice over.
            '"' | '`' | '$' => out.extend(["\\\\", c.encode_utf8(&mut [0; 4])]),
            '\\' => out.push_str("\\\\\\\\"),
            '%' => out.push_str("%%"),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

/// What stands after the program in an Exec line, "env NAME=value" before it left out.
fn after_program(exec: &str) -> &str {
    let mut rest = exec.trim_start();
    loop {
        let quoted = rest.strip_prefix('"').and_then(|inner| inner.find('"')).map(|at| at + 2);
        let end = quoted.or_else(|| rest.find(char::is_whitespace)).unwrap_or(rest.len());
        let (word, next) = rest.split_at(end);
        rest = next.trim_start();
        let name = |c: char| c.is_ascii_alphanumeric() || c == '_';
        let sets = word.split_once('=').is_some_and(|(left, _)| !left.is_empty() && left.chars().all(name));
        if word != "env" && !sets {
            return rest;
        }
    }
}

/// The arguments the desktop file gives its program, without the places for files.
fn arguments(entry: &str) -> Vec<String> {
    let entry = desktop::Entry::read(entry);
    let words = after_program(entry.get("Exec")).split_whitespace();
    words
        .filter(|word| !(word.len() == 2 && word.starts_with('%')))
        .map(|word| word.trim_matches('"').to_owned())
        .collect()
}

/// The app's own desktop file with the program and the icon where they are now.
fn entry(look: &Look, program: &Path, icon: &str, key: &str) -> String {
    let program = quoted(&program.to_string_lossy());
    let mark = format!("{MARK}={key}\nX-AppImage-Version={}\n", look.version.replace(['\n', '\r'], " "));
    if look.desktop.is_empty() {
        let line = |text: &str| text.replace(['\n', '\r', '\\'], " ");
        let icon = if icon.is_empty() { String::new() } else { format!("Icon={icon}\n") };
        return format!(
            "[Desktop Entry]\nType=Application\nName={}\nExec={program}\n{icon}Terminal=false\n{mark}",
            line(&look.name)
        );
    }
    let mut out = String::new();
    let mut had_icon = icon.is_empty();
    for line in look.desktop.lines() {
        let name = line.split_once('=').map_or("", |(name, _)| name.trim());
        match name {
            "Exec" => {
                let rest = after_program(line.split_once('=').map_or("", |(_, value)| value));
                out.push_str(format!("Exec={program} {rest}").trim_end());
            }
            "Icon" if !icon.is_empty() => {
                had_icon = true;
                out.push_str("Icon=");
                out.push_str(icon);
            }
            // They name a program and a bus service that are not on this computer.
            "TryExec" | "DBusActivatable" | "X-AppImage-Version" | "X-AppImage-Integrate" | MARK => continue,
            _ => out.push_str(line),
        }
        out.push('\n');
        if line.trim() == "[Desktop Entry]" {
            out.push_str(&mark);
        }
    }
    if !had_icon {
        out = out.replacen("[Desktop Entry]\n", &format!("[Desktop Entry]\nIcon={icon}\n"), 1);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_desktop_file_starts_the_app_where_it_is() {
        let desktop = "[Desktop Entry]\nName=Notes\nExec=AppRun --no-sandbox %U\nTryExec=notes\nIcon=notes\n\
                       DBusActivatable=true\nActions=new;\n[Desktop Action new]\nName=New\nExec=notes --new\n";
        let look = Look { desktop: desktop.into(), version: "2.0".into(), ..Look::default() };
        let text = entry(&look, Path::new("/home/a b/50%/$x/run"), "/home/a b/icon.png", "notes");
        assert_eq!(
            text,
            "[Desktop Entry]\nX-Andromeda-AppFile=notes\nX-AppImage-Version=2.0\nName=Notes\n\
             Exec=\"/home/a b/50%%/\\\\$x/run\" --no-sandbox %U\nIcon=/home/a b/icon.png\nActions=new;\n\
             [Desktop Action new]\nName=New\nExec=\"/home/a b/50%%/\\\\$x/run\" --new\n"
        );
        let bare = entry(&Look { name: "A\nExec=evil".into(), ..Look::default() }, Path::new("/x"), "", "a");
        assert_eq!(bare.lines().filter(|l| l.starts_with("Exec=")).count(), 1);
    }

    #[test]
    fn arguments_come_without_the_places_for_files() {
        let words = |exec: &str| arguments(&format!("[Desktop Entry]\nExec={exec}\n"));
        assert_eq!(words("AppRun --no-sandbox %U"), ["--no-sandbox"]);
        assert_eq!(words("env GDK_BACKEND=x11 AppRun --a=b"), ["--a=b"]);
        assert_eq!(words("\"/opt/a b/run\" x"), ["x"]);
        assert!(words("notes").is_empty());
    }

    #[test]
    fn names_never_leave_the_folder() {
        assert_eq!(file_name("../../etc/x"), "etc-x");
        assert_eq!(file_name(".hidden"), "hidden");
        assert_eq!(file_name("/"), "app");
    }

    fn place(dir: &Path) -> Place {
        Place {
            apps: dir.join("apps"),
            entries: dir.join("applications"),
            once: dir.join("once"),
            shared: vec![dir.join("shared")],
        }
    }

    /// A file that is no `AppImage`, but gets installed as one that stays whole.
    fn seen(dir: &Path, version: &str) -> Result<Seen> {
        let path = dir.join(format!("Notes-{version}.AppImage"));
        fs::write(&path, format!("#!/bin/sh\necho {version}\n"))?;
        let look = Look {
            name: "Notes".into(),
            launch: "org.a.Notes".into(),
            desktop: "[Desktop Entry]\nName=Notes\nExec=AppRun\n".into(),
            version: version.into(),
            closed: false,
            size: 20,
            ..Look::default()
        };
        let stamp = app_files::Stamp::of(&File::open(&path)?)?;
        Ok(Seen { path, stamp, look, sha256: String::new(), icon: PathBuf::new(), android: None })
    }

    #[test]
    fn an_app_comes_updates_and_goes_without_a_trace() -> Result<()> {
        if !fuse_works() {
            return Ok(());
        }
        let dir = tempfile::tempdir()?;
        let place = place(dir.path());
        let (go, quiet) = (Cancellable::new(), |_: u64, _: u64| {});
        let app = place.install(&seen(dir.path(), "1.0")?, &go, &quiet, 7)?;
        assert_eq!((app.launch.as_str(), app.version.as_str(), app.since), ("org.a.Notes", "1.0", 7));
        let entry = dir.path().join("applications/org.a.Notes.desktop");
        assert!(fs::read_to_string(&entry)?.contains("Notes-1.0.AppImage"));

        let next = place.install(&seen(dir.path(), "2.0")?, &go, &quiet, 9)?;
        assert_eq!((next.version.as_str(), next.since, place.installed().len()), ("2.0", 7, 1));
        assert!(fs::read_to_string(&entry)?.contains("Notes-2.0.AppImage"));

        go.cancel();
        assert!(place.install(&seen(dir.path(), "3.0")?, &go, &quiet, 9).is_err());
        assert_eq!(place.installed()[0].version, "2.0", "a cancel changes nothing");

        place.remove("org.a.notes")?;
        assert!(!entry.exists() && place.installed().is_empty());
        assert_eq!(fs::read_dir(dir.path().join("apps"))?.count(), 0);
        assert!(place.remove("org.a.notes").is_err());
        Ok(())
    }

    #[test]
    fn a_name_that_another_app_has_stays_its_own() -> Result<()> {
        if !fuse_works() {
            return Ok(());
        }
        let dir = tempfile::tempdir()?;
        fs::create_dir_all(dir.path().join("shared"))?;
        fs::write(dir.path().join("shared/org.a.Notes.desktop"), "")?;
        let app = place(dir.path()).install(&seen(dir.path(), "1.0")?, &Cancellable::new(), &|_, _| {}, 0)?;
        assert_eq!(app.launch, "org.a.Notes-appimage");
        Ok(())
    }
}
