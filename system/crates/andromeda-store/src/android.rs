//! Android apps. droiduin installs and runs them, for this user and without a password. It tells what an app file is,
//! installing nothing, and takes the file from there; docs/install-window.md in its repository says how to ask.

use std::collections::HashMap;
use std::fs::File;
use std::io::{Read, Seek};
use std::os::unix::fs::{PermissionsExt, symlink};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use anyhow::{Context, Result, ensure};

use crate::flatpak::Failure;

const NAME: &str = "droiduin";
/// Shorter than a window waits for the answer about a file.
const ANSWER: Duration = Duration::from_secs(100);
/// A large app takes a minute, and a game brings gigabytes of files to copy.
const WORK: Duration = Duration::from_secs(20 * 60);
const MAX_SAID: u64 = 8 * 1024 * 1024;

/// What the person has to agree to, in the words of `accept`, and what droiduin calls it.
const CHANGED: (&str, &str) = ("unsigned", "--as-unsigned");
const OTHER_MAKER: (&str, &str) = ("other-maker", "--replace-signers");

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Signature {
    #[default]
    Good,
    /// Nobody signed the file.
    None,
    /// It was changed after it was signed.
    Broken,
}

/// What droiduin says of a file.
#[allow(clippy::struct_excessive_bools)]
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Inspected {
    pub package: String,
    pub name: String,
    pub version: String,
    /// Android's own number of the version, which grows with each one.
    pub code: i64,
    /// Without a window to open: a part for another app.
    pub no_app: bool,
    /// The version that is here, and its number.
    pub here: Option<(String, i64)>,
    /// Why it can't be installed, in droiduin's words; empty when it can.
    pub refused: String,
    /// Refused only because its code is made for a phone's processor, which an extra part of droiduin can run.
    pub phone_only: bool,
    pub signature: Signature,
    /// The one here is signed by somebody else.
    pub other_maker: bool,
    /// It looks out for being run anywhere but on a phone, and then often stops.
    pub guarded: bool,
}

impl Inspected {
    /// Lines of "key value"; one that is not known is left out. The app's maker wrote the name and the version, line
    /// breaks included, so of the keys before those the first one counts.
    fn read(text: &str) -> Result<Self> {
        let mut found = Self::default();
        let mut here = (None, None);
        let mut code = None;
        for line in text.lines() {
            let (key, value) = line.split_once(' ').unwrap_or((line, ""));
            let value = value.trim();
            match key {
                "package" if found.package.is_empty() => value.clone_into(&mut found.package),
                "version-code" => code = code.or_else(|| value.parse().ok()),
                "version-name" if found.version.is_empty() => value.clone_into(&mut found.version),
                "label" if found.name.is_empty() => value.clone_into(&mut found.name),
                "launchable" => found.no_app = value == "no",
                "installed-version-code" => here.1 = value.parse().ok(),
                "installed-version-name" => here.0 = Some(value.to_owned()),
                "refused" => value.clone_into(&mut found.refused),
                "native-code" => found.phone_only = value == "needs-arm-translation",
                "protection" => found.guarded = true,
                "signature" => {
                    found.signature = if value == "unsigned" { Signature::None } else { Signature::Broken };
                }
                "signers-differ" => found.other_maker = true,
                _ => {}
            }
        }
        ensure!(valid_package(&found.package), "no package name in droiduin's answer");
        found.code = code.unwrap_or_default();
        found.here = here.1.map(|code| (here.0.unwrap_or_default(), code));
        if found.name.is_empty() {
            found.name.clone_from(&found.package);
        }
        Ok(found)
    }

    /// Whether it runs here: "" or why not.
    pub fn fits(&self) -> &'static str {
        match (self.refused.is_empty(), self.phone_only) {
            (true, _) => "",
            (false, true) => "phone",
            (false, false) => "refused",
        }
    }

    /// The answers the person has to give before the file goes in.
    pub fn questions(&self) -> Vec<String> {
        let asks = [(self.signature == Signature::Broken, CHANGED), (self.other_maker, OTHER_MAKER)];
        asks.into_iter().filter(|(asked, _)| *asked).map(|(_, (word, _))| word.to_owned()).collect()
    }
}

/// An Android app that is here.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Installed {
    pub package: String,
    pub name: String,
    pub version: String,
    /// The desktop file that starts it, without ".desktop"; empty for a part of another app.
    pub launch: String,
    pub icon: PathBuf,
    /// The app on disk, and its own files; 0 when droiduin does not tell.
    pub bytes: u64,
    pub own: u64,
}

/// What decides whether a file can take the place of an app that is here.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Signed {
    pub package: String,
    /// Android's own number of the version.
    pub code: i64,
    pub running: bool,
    /// SHA-256 of the certificates it is signed with.
    pub signers: Vec<String>,
}

/// Android's rule for a package's name. It becomes a part of paths and arguments here.
pub fn valid_package(name: &str) -> bool {
    let part = |part: &str| !part.is_empty() && part.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_');
    name.len() <= 255 && name.contains('.') && name.split('.').all(part)
}

/// The desktop file that droiduin writes for an app, without ".desktop"; its icon has the same name.
pub fn launch(package: &str) -> String {
    format!("{NAME}-{package}")
}

/// The icon that droiduin wrote for an app that is here, the largest.
pub fn icon(package: &str) -> Option<PathBuf> {
    let (data, name) = (data_home()?, launch(package));
    let sizes = ["512x512", "192x192", "96x96", "48x48"];
    let icons = sizes.map(|size| data.join(format!("icons/hicolor/{size}/apps/{name}.png")));
    icons.into_iter().find(|icon| icon.is_file())
}

/// The droiduin of this computer.
#[derive(Clone, Debug)]
pub struct Runner(PathBuf);

impl Runner {
    /// `None` when it is not installed. The variable is only for tests.
    pub fn find() -> Option<Self> {
        if let Some(program) = std::env::var_os("ANDROMEDA_ANDROID_RUNNER") {
            return Some(PathBuf::from(program)).filter(|path| runs(path)).map(Self);
        }
        let path = std::env::var_os("PATH").unwrap_or_default();
        let home = std::env::var_os("HOME").map(PathBuf::from).filter(|home| home.is_absolute());
        // Built from source it lies in its own folder and unpacked in the user's, and a session need not look in either.
        let own = home.into_iter().flat_map(|home| [home.join(".droiduin/bin"), home.join(".local/bin")]);
        std::env::split_paths(&path).chain(own).map(|dir| dir.join(NAME)).find(|path| runs(path)).map(Self)
    }

    /// What it prints; a failure has the reason it gives. Blocking.
    fn ask(&self, args: &[&str], files: &[&Path], most: Duration) -> Result<String> {
        let (mut out, mut err) = (tempfile::tempfile()?, tempfile::tempfile()?);
        let mut child = Command::new(&self.0)
            .args(args)
            .args(files)
            .envs(andromeda_rt::proxy::own_variables())
            .stdin(Stdio::null())
            .stdout(out.try_clone()?)
            .stderr(err.try_clone()?)
            .spawn()
            .with_context(|| self.0.display().to_string())?;
        let begun = Instant::now();
        let status = loop {
            if let Some(status) = child.try_wait()? {
                break status;
            }
            if begun.elapsed() > most {
                let _ = child.kill();
                let _ = child.wait();
                return Err(Failure::error("android", format!("no answer in {} seconds", most.as_secs())));
            }
            std::thread::sleep(Duration::from_millis(20));
        };
        let said = |file: &mut File| -> Result<String> {
            let mut bytes = Vec::new();
            file.rewind()?;
            file.take(MAX_SAID).read_to_end(&mut bytes)?;
            Ok(String::from_utf8_lossy(&bytes).into_owned())
        };
        if status.success() {
            return said(&mut out);
        }
        let why = why(&said(&mut err)?, files);
        Err(Failure::error("android", if why.is_empty() { status.to_string() } else { why }))
    }

    /// What the file is. An icon it can hand over goes to `icon`. Installs nothing and starts nothing of the file.
    pub fn inspect(&self, file: &Path, bundle: bool, icon: &Path) -> Result<Inspected> {
        let named = Named::of(file, bundle)?;
        Inspected::read(&self.ask(&["inspect", "--icon"], &[icon, &named.path], ANSWER)?)
    }

    /// Installs the file, or puts it in the place of the version that is here. Blocking, up to a minute or more.
    pub fn install(&self, file: &Path, bundle: bool, accepted: &[String]) -> Result<()> {
        let named = Named::of(file, bundle)?;
        let agreed = |(word, _): &(&str, &str)| accepted.iter().any(|a| a == word);
        let mut args = vec!["install"];
        args.extend([CHANGED, OTHER_MAKER].iter().filter(|ask| agreed(ask)).map(|(_, flag)| *flag));
        self.ask(&args, &[&named.path], WORK).map(drop)
    }

    /// `data`: also the app's own files.
    pub fn remove(&self, package: &str, data: bool) -> Result<()> {
        ensure!(valid_package(package), "not a package: {package:?}");
        let args: &[&str] = if data { &["uninstall", package] } else { &["uninstall", "--keep-data", package] };
        self.ask(args, &[], WORK).map(drop)
    }

    pub fn has(&self, package: &str) -> bool {
        self.list().is_ok_and(|apps| apps.iter().any(|app| app.package == package))
    }

    fn list(&self) -> Result<Vec<Installed>> {
        Ok(read_list(&self.ask(&["list"], &[], ANSWER)?))
    }

    /// How each app here is signed; a droiduin that can't tell knows of none. Blocking.
    pub fn signed(&self) -> Vec<Signed> {
        let said = self.ask(&["list", "--signers"], &[], ANSWER);
        match said {
            Ok(said) => read_signed(&said),
            Err(e) => {
                log::warn!("who signed the Android apps: {e:#}");
                Vec::new()
            }
        }
    }

    /// The name of each app's version, by package. Blocking.
    pub fn versions(&self) -> Result<HashMap<String, String>> {
        Ok(self.list()?.into_iter().map(|app| (app.package, app.version)).collect())
    }

    /// The apps here with all that is known about them. Blocking.
    pub fn installed(&self) -> Result<Vec<Installed>> {
        // Another droiduin may not know the second question: then the sizes are missing.
        let (apps, sizes) = std::thread::scope(|scope| {
            let sizes = scope.spawn(|| self.sizes());
            (self.list(), sizes.join().unwrap_or_default())
        });
        let (mut apps, data) = (apps?, data_home());
        for app in &mut apps {
            (app.bytes, app.own) = sizes.get(&app.package).copied().unwrap_or_default();
            let Some(data) = &data else { continue };
            let name = launch(&app.package);
            app.icon = icon(&app.package).unwrap_or_default();
            if data.join(format!("applications/{name}.desktop")).is_file() {
                app.launch = name;
            }
        }
        Ok(apps)
    }

    /// Bytes of each app and of its own files.
    pub fn sizes(&self) -> HashMap<String, (u64, u64)> {
        self.ask(&["settings"], &[], ANSWER).map(|said| read_sizes(&said)).unwrap_or_default()
    }
}

fn runs(path: &Path) -> bool {
    path.metadata().is_ok_and(|meta| meta.is_file() && meta.permissions().mode() & 0o111 != 0)
}

fn data_home() -> Option<PathBuf> {
    let own = std::env::var_os("XDG_DATA_HOME").map(PathBuf::from).filter(|path| path.is_absolute());
    own.or_else(|| Some(PathBuf::from(std::env::var_os("HOME")?).join(".local/share")))
}

/// The last line it said, without its own name and without the names a file has only here.
fn why(said: &str, files: &[&Path]) -> String {
    let last = said.lines().rev().map(str::trim).find(|line| !line.is_empty()).unwrap_or_default();
    let mut why = last.strip_prefix(&format!("{NAME}: ")).unwrap_or(last).to_owned();
    for file in files {
        for start in [format!("{}: ", file.display()), file.display().to_string()] {
            why = why.replace(&start, "");
        }
    }
    why
}

/// droiduin tells a bundle by the end of its name, and a downloaded file can have any.
struct Named {
    path: PathBuf,
    _dir: tempfile::TempDir,
}

impl Named {
    fn of(file: &Path, bundle: bool) -> Result<Self> {
        let dir = tempfile::tempdir()?;
        let path = dir.path().join(if bundle { "app.apks" } else { "app.apk" });
        symlink(std::fs::canonicalize(file)?, &path)?;
        Ok(Self { path, _dir: dir })
    }
}

/// "package<tab>number<tab>running or -<tab>certificates, by commas" for each app.
fn read_signed(text: &str) -> Vec<Signed> {
    let app = |line: &str| {
        let mut parts = line.split('\t');
        let (package, code, state) = (parts.next()?, parts.next()?.parse().ok()?, parts.next()?);
        let signers = parts.next()?.split(',').filter(|s| !s.is_empty()).map(str::to_owned).collect();
        valid_package(package).then(|| Signed {
            package: package.to_owned(),
            code,
            running: state == "running",
            signers,
        })
    };
    text.lines().filter_map(app).collect()
}

/// "package<tab>version (number)<tab>name" for each app.
fn read_list(text: &str) -> Vec<Installed> {
    let app = |line: &str| {
        let mut parts = line.splitn(3, '\t');
        let (package, version, name) = (parts.next()?, parts.next()?, parts.next()?.trim());
        let version = version.rsplit_once(" (").map_or(version, |(version, _)| version);
        valid_package(package).then(|| Installed {
            package: package.to_owned(),
            name: if name.is_empty() { package } else { name }.to_owned(),
            version: version.to_owned(),
            ..Installed::default()
        })
    };
    text.lines().filter_map(app).collect()
}

fn read_sizes(text: &str) -> HashMap<String, (u64, u64)> {
    let said: serde_json::Value = serde_json::from_str(text).unwrap_or_default();
    let apps = said["apps"].as_array().into_iter().flatten();
    apps.filter_map(|app| {
        let bytes = |key: &str| app[key].as_u64().unwrap_or_default();
        Some((app["package"].as_str()?.to_owned(), (bytes("app_bytes"), bytes("data_bytes"))))
    })
    .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const NEW: &str = "package org.test.Notes\nversion-code 12\nversion-name 1.2-beta\nlabel Fine Notes\nlaunchable yes\n\
                       permission android.permission.CAMERA\nnative-code none\n";

    fn read(more: &str) -> Inspected {
        Inspected::read(&format!("{NEW}{more}")).unwrap()
    }

    #[test]
    fn an_answer_tells_what_the_file_is() {
        let new = read("something-new yes\n");
        assert_eq!((new.package.as_str(), new.name.as_str()), ("org.test.Notes", "Fine Notes"));
        assert_eq!((new.version.as_str(), new.code, new.here.clone(), new.no_app), ("1.2-beta", 12, None, false));
        assert_eq!((new.fits(), new.questions()), ("", vec![]));
        let update = read("installed-version-code 9\ninstalled-version-name 0.9\nprotection Guard\n");
        assert_eq!((update.here, update.guarded), (Some(("0.9".into(), 9)), true));
        assert!(Inspected::read("label Notes\n").is_err());
        assert!(Inspected::read("package ../../x\n").is_err());
    }

    #[test]
    fn a_warning_is_a_question_only_where_droiduin_asks() {
        assert_eq!(read("signature unsigned\n").signature, Signature::None);
        assert_eq!(read("signature unsigned\n").questions(), Vec::<String>::new(), "it goes in as it is");
        let both = read("signature broken base.apk: no digest\nsigners-differ yes\n");
        assert_eq!(
            (both.signature, both.questions()),
            (Signature::Broken, vec!["unsigned".into(), "other-maker".into()])
        );
    }

    #[test]
    fn a_refusal_says_whether_a_part_would_help() {
        let phone =
            Inspected::read(&NEW.replace("native-code none", "native-code needs-arm-translation\nrefused arm64"));
        assert_eq!(phone.unwrap().fits(), "phone");
        let refused = read("refused its libraries are not complete\n");
        assert_eq!((refused.fits(), refused.refused.as_str()), ("refused", "its libraries are not complete"));
    }

    #[test]
    fn a_name_with_line_breaks_does_not_become_another_app() {
        let text = NEW.replace("Fine Notes", "Fine\npackage org.bank.App\nversion-name 9");
        let found = Inspected::read(&text).unwrap();
        assert_eq!(
            (found.package.as_str(), found.name.as_str(), found.version.as_str()),
            ("org.test.Notes", "Fine", "1.2-beta")
        );
    }

    #[test]
    fn a_list_and_its_sizes_are_read() {
        let apps = read_list("org.test.Notes\t1.2 (b) (12)\tFine Notes\norg.test.part\t1 (1)\t\n../x\t1 (1)\tX\nodd\n");
        let told: Vec<_> =
            apps.iter().map(|app| (app.package.as_str(), app.version.as_str(), app.name.as_str())).collect();
        assert_eq!(told, [("org.test.Notes", "1.2 (b)", "Fine Notes"), ("org.test.part", "1", "org.test.part")]);
        let sizes =
            read_sizes(r#"{"apps": [{"package": "org.test.Notes", "app_bytes": 7, "data_bytes": 3}, {"name": "x"}]}"#);
        assert_eq!(sizes, HashMap::from([("org.test.Notes".to_owned(), (7, 3))]));
        assert_eq!(read_sizes("no such command"), HashMap::new());
    }

    #[test]
    fn a_reason_comes_without_names_nobody_gave() {
        let file = Path::new("/tmp/.tmpX/app.apk");
        assert_eq!(why("W/droiduin: hm\ndroiduin: /tmp/.tmpX/app.apk: not a zip\n\n", &[file]), "not a zip");
        assert_eq!(why("droiduin: can't read /tmp/.tmpX/app.apk\n", &[file]), "can't read ");
        assert_eq!(why("", &[file]), "");
    }

    #[test]
    fn who_signed_an_app_is_read() {
        let found = read_signed("org.a\t12\trunning\taa,bb\norg.b\t3\t-\t\n../x\t1\t-\taa\norg.c\tx\t-\taa\n");
        let signers = |list: &[&str]| list.iter().map(ToString::to_string).collect::<Vec<_>>();
        assert_eq!(
            found,
            [
                Signed { package: "org.a".into(), code: 12, running: true, signers: signers(&["aa", "bb"]) },
                Signed { package: "org.b".into(), code: 3, running: false, signers: Vec::new() },
            ]
        );
    }
}
