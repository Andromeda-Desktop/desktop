//! Debian packages that a person downloaded: what installing one changes on this computer, asked of apt before anything
//! happens, and the ones that were installed this way. andromeda-update-helper does the work and asks for the password.

use std::fs;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};
use std::process::Command;

use andromeda_app_file::{Look, desktop::Entry};
use andromeda_packages::files::Record;
use anyhow::{Context, Result};

/// What apt would do.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Plan {
    /// Packages that come with it, without itself.
    pub adds: Vec<String>,
    /// Packages here that get a newer version for it.
    pub renews: Vec<String>,
    pub removes: Vec<String>,
    /// What it needs and no source of this computer has.
    pub missing: Vec<String>,
    /// Bytes to download for all of that.
    pub download: u64,
    /// The version that is here; empty when it is not.
    pub here: String,
    /// The one here is newer.
    pub older: bool,
    /// apt could not answer: its lists are not there yet, or its own state is broken. The helper asks it again.
    pub unknown: bool,
}

fn run(program: &str, args: &[&str]) -> Result<std::process::Output> {
    Command::new(program).args(args).env("LC_ALL", "C").output().with_context(|| program.to_owned())
}

/// Blocking, about a second.
pub fn plan(file: &Path, package: &str) -> Result<Plan> {
    let found = run("dpkg-query", &["-W", "-f=${db:Status-Status} ${Version}", package])?;
    let found = String::from_utf8_lossy(&found.stdout).into_owned();
    let here = found.strip_prefix("installed ").unwrap_or_default().to_owned();
    // apt takes a file for a package only by its name, and this one can have any.
    let dir = tempfile::tempdir()?;
    let link = dir.path().join("app.deb");
    symlink(fs::canonicalize(file)?, &link)?;
    let link = link.to_string_lossy().into_owned();
    // Both questions at once: each takes apt a second.
    let (sim, uris) = std::thread::scope(|scope| {
        let uris =
            scope.spawn(|| run("apt-get", &["-qq", "-y", "--allow-downgrades", "--print-uris", "install", &link]));
        let sim = run("apt-get", &["-s", "--allow-downgrades", "install", &link]);
        (sim, uris.join().unwrap_or_else(|_| Err(anyhow::anyhow!("apt-get: no answer"))))
    });
    let sim = sim?;
    let (said, trouble) = (String::from_utf8_lossy(&sim.stdout), String::from_utf8_lossy(&sim.stderr));
    let mut plan = read(&format!("{said}\n{trouble}"), package);
    plan.here = here;
    if sim.status.success() {
        plan.download = andromeda_packages::apt::uri_bytes(&String::from_utf8_lossy(&uris?.stdout));
    } else {
        let lists = fs::read_dir("/var/lib/apt/lists").into_iter().flatten().flatten();
        let empty = !lists.into_iter().any(|e| e.file_name().to_string_lossy().contains("_Packages"));
        plan.unknown = plan.missing.is_empty() || empty;
        log::warn!("{package}: {}", trouble.trim());
    }
    Ok(plan)
}

fn read(text: &str, package: &str) -> Plan {
    let mut plan = Plan::default();
    for line in text.lines() {
        let mut words = line.split_whitespace();
        match (words.next(), words.next()) {
            (Some("Inst"), Some(name)) if name != package => {
                let renews = words.next().is_some_and(|word| word.starts_with('['));
                if renews { &mut plan.renews } else { &mut plan.adds }.push(name.to_owned());
            }
            (Some("Remv"), Some(name)) => plan.removes.push(name.to_owned()),
            _ => {}
        }
        plan.older |= line.trim() == "The following packages will be DOWNGRADED:";
    }
    plan.missing = andromeda_packages::apt::missing(text);
    plan
}

/// The name of an app that a package brings, for a list of what goes: `RustDesk` for rustdesk, or the package's own.
pub fn app_name(package: &str, languages: &[String]) -> String {
    let entry = entry_of(package).map(|(_, entry)| entry.text("Name", languages));
    entry.filter(|name| !name.is_empty()).unwrap_or_else(|| package.to_owned())
}

/// The desktop file that starts an installed package's app, without ".desktop"; empty when it has none.
pub fn launch(package: &str) -> String {
    entry_of(package).map(|(stem, _)| stem).unwrap_or_default()
}

/// The desktop file of an installed package: (its name without ".desktop", what is in it).
fn entry_of(package: &str) -> Option<(String, Entry)> {
    let files = run("dpkg-query", &["-L", package]).ok()?;
    let files = String::from_utf8_lossy(&files.stdout).into_owned();
    let entries =
        files.lines().filter(|path| path.starts_with("/usr/share/applications/") && path.ends_with(".desktop"));
    let mut entries: Vec<(String, Entry)> = entries
        .filter_map(|path| {
            let stem = Path::new(path).file_stem()?.to_string_lossy().into_owned();
            Some((stem, Entry::read(&fs::read_to_string(path).ok()?)))
        })
        .filter(|(_, entry)| entry.is_app())
        .collect();
    entries.sort_by_key(|(stem, entry)| std::cmp::Reverse(andromeda_app_file::desktop::rank(stem, entry, package)));
    entries.into_iter().next()
}

/// A package that was installed from a file and is still here.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Installed {
    pub package: String,
    pub name: String,
    pub summary: String,
    pub version: String,
    pub maker: String,
    pub launch: String,
    pub icon: PathBuf,
    pub bytes: u64,
    pub since: i64,
}

/// Blocking.
pub fn installed(languages: &[String]) -> Vec<Installed> {
    let records = Record::all(&Record::folder());
    records.into_iter().filter_map(|record| describe(record, languages)).collect()
}

fn describe(record: Record, languages: &[String]) -> Option<Installed> {
    let format = "-f=${db:Status-Status}\n${Version}\n${Installed-Size}\n${Maintainer}\n${binary:Summary}";
    let about = run("dpkg-query", &["-W", format, &record.package]).ok()?;
    let about = String::from_utf8_lossy(&about.stdout).into_owned();
    let mut lines = about.lines();
    // Another program took it away.
    if lines.next() != Some("installed") {
        return None;
    }
    let version = lines.next()?.to_owned();
    let bytes = lines.next()?.parse::<u64>().unwrap_or(0) * 1024;
    let maker = lines.next()?.split(" <").next()?.to_owned();
    let summary = lines.next().unwrap_or_default().to_owned();
    let mut app = Installed { version, bytes, maker, summary, since: record.since, ..Installed::default() };
    app.name = crate::app_files::title(&record.package);
    if let Some((stem, entry)) = entry_of(&record.package) {
        app.name = entry.text("Name", languages);
        app.launch = stem;
        app.icon = icon(entry.get("Icon")).unwrap_or_default();
    }
    app.package = record.package;
    Some(app)
}

fn icon(name: &str) -> Option<PathBuf> {
    if name.starts_with('/') {
        return Some(PathBuf::from(name)).filter(|path| path.is_file());
    }
    let sizes = ["256x256", "512x512", "scalable", "128x128", "96x96", "64x64", "48x48"];
    let themed = sizes.iter().flat_map(|size| {
        ["png", "svg"].map(|end| PathBuf::from(format!("/usr/share/icons/hicolor/{size}/apps/{name}.{end}")))
    });
    let mut paths = themed.chain(["png", "svg"].map(|end| PathBuf::from(format!("/usr/share/pixmaps/{name}.{end}"))));
    paths.find(|path| !name.is_empty() && path.is_file())
}

/// Two versions as dpkg orders them: 0 the same, below it when `a` is older.
pub fn compare(a: &str, b: &str) -> i32 {
    let is = |how: &str| run("dpkg", &["--compare-versions", a, how, b]).is_ok_and(|out| out.status.success());
    if is("lt") { -1 } else { i32::from(is("gt")) }
}

/// The answers the person has to give before the file goes in, as the helper asks them.
pub fn questions(plan: &Plan) -> Vec<String> {
    let mut asks: Vec<String> = plan.removes.iter().map(|name| format!("remove {name}")).collect();
    if plan.older {
        asks.push("downgrade".to_owned());
    }
    asks
}

/// Whether the file is for this computer at all: "" or why not.
pub fn fits(look: &Look, apt: bool) -> &'static str {
    if !apt {
        return "distribution";
    }
    let foreign = || {
        let out = run("dpkg", &["--print-foreign-architectures"]).ok();
        out.is_some_and(|out| String::from_utf8_lossy(&out.stdout).lines().any(|line| line == look.architecture))
    };
    let own = ["", "all", crate::app_files::architecture()].contains(&look.architecture.as_str());
    if own || foreign() { "" } else { "architecture" }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_plan_tells_what_comes_and_what_goes() {
        let text = "The following packages will be DOWNGRADED:\n  notes\n\
                    Remv notes-old [1.0]\nInst libnew (2.0 Ubuntu:26.04/resolute [amd64])\n\
                    Inst libhere [1.0] (1.1 Ubuntu:26.04/resolute [amd64])\nInst notes [3.0] (2.0 local-deb [amd64])\n\
                    Conf notes (2.0 local-deb [amd64])\n";
        let plan = read(text, "notes");
        assert_eq!(
            (plan.adds.as_slice(), plan.renews.as_slice()),
            (&["libnew".to_owned()][..], &["libhere".to_owned()][..])
        );
        assert_eq!(plan.removes, ["notes-old"]);
        assert_eq!(questions(&plan), ["remove notes-old", "downgrade"]);
    }

    #[test]
    fn what_is_missing_is_named_once() {
        let text = "The following packages have unmet dependencies:\n \
                    notes : Depends: libold (>= 1) but it is not installable\n         \
                    Depends: libc6 (>= 9) but 2.42-1 is to be installed\n";
        assert_eq!(read(text, "notes").missing, ["libold", "libc6"]);
    }
}
