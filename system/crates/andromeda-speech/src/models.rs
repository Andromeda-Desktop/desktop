//! The models: the list the package ships, the files under the user's data folder, their checksums and downloads.

use anyhow::{Context, Result, ensure};
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::fmt::Write as _;
use std::fs::File;
use std::io::{ErrorKind, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::{Duration, UNIX_EPOCH};

const LIST: &str = "andromeda/speech/models.toml";
/// One line per file whose checksum was right, so a large model is hashed once and not at every start.
const STAMP: &str = "verified";
const NETWORK_WAIT: Duration = Duration::from_secs(30);

#[derive(Clone, Copy, Debug, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    Voice,
    Listen,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Self::Voice => "voice",
            Self::Listen => "listen",
        }
    }
}

#[derive(Clone, Debug, Deserialize)]
pub struct ModelFile {
    pub file: String,
    pub size: u64,
    pub sha256: String,
    pub url: String,
}

#[derive(Clone, Debug, Deserialize)]
pub struct Model {
    pub name: String,
    pub kind: Kind,
    pub language: String,
    pub title: String,
    pub licence: String,
    pub author: String,
    #[serde(rename = "file")]
    pub files: Vec<ModelFile>,
}

impl Model {
    pub fn size(&self) -> u64 {
        self.files.iter().map(|f| f.size).sum()
    }

    /// Whether `language` is one of its tags, which stand apart by spaces.
    pub fn speaks(&self, language: &str) -> bool {
        self.language.split_whitespace().any(|tag| tag == language)
    }
}

#[derive(Deserialize)]
struct List {
    #[serde(default, rename = "model")]
    models: Vec<Model>,
}

/// A name that stays inside the folder it is joined to.
fn plain(name: &str) -> bool {
    !name.is_empty() && !name.starts_with('.') && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
}

pub fn parse(text: &str) -> Result<Vec<Model>> {
    let list: List = toml::from_str(text)?;
    for model in &list.models {
        ensure!(plain(&model.name) && !model.files.is_empty(), "bad model {:?}", model.name);
        for file in &model.files {
            let sha = file.sha256.len() == 64 && file.sha256.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'));
            ensure!(plain(&file.file) && file.file != STAMP && sha, "bad file {:?} of {}", file.file, model.name);
        }
    }
    Ok(list.models)
}

/// The shipped list, from the first data folder of the system that has it.
pub fn shipped() -> Result<Vec<Model>> {
    let dirs = std::env::var("XDG_DATA_DIRS").ok().filter(|v| !v.is_empty());
    let dirs = dirs.as_deref().unwrap_or("/usr/local/share:/usr/share");
    let path = dirs
        .split(':')
        .map(|dir| Path::new(dir).join(LIST))
        .find(|path| path.is_file())
        .with_context(|| format!("no {LIST} under {dirs}"))?;
    parse(&std::fs::read_to_string(&path)?).with_context(|| path.display().to_string())
}

/// `~/.local/share/andromeda/speech`.
pub fn data_dir() -> Result<PathBuf> {
    let base = match std::env::var_os("XDG_DATA_HOME").filter(|v| !v.is_empty()) {
        Some(dir) => PathBuf::from(dir),
        None => PathBuf::from(std::env::var_os("HOME").context("no HOME")?).join(".local/share"),
    };
    Ok(base.join("andromeda/speech"))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Absent,
    Ready,
    /// A file is not what the list says.
    Broken,
}

/// What the files look like without reading them.
pub fn state(root: &Path, model: &Model) -> State {
    let folder = root.join(&model.name);
    let mut state = State::Ready;
    for file in &model.files {
        match std::fs::metadata(folder.join(&file.file)) {
            Ok(meta) if meta.len() == file.size => {}
            Ok(_) => return State::Broken,
            Err(_) => state = State::Absent,
        }
    }
    state
}

/// The stamp line of the file as it is now.
fn line(path: &Path, file: &ModelFile) -> Result<String> {
    let meta = std::fs::metadata(path)?;
    let changed = meta.modified()?.duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos();
    Ok(format!("{} {} {changed} {}", file.file, meta.len(), file.sha256))
}

fn hex(digest: &[u8]) -> String {
    digest.iter().fold(String::new(), |mut text, byte| {
        // Writing to a string cannot fail.
        let _ = write!(text, "{byte:02x}");
        text
    })
}

fn checksum(path: &Path) -> Result<String> {
    let mut file = File::open(path)?;
    let mut hash = Sha256::new();
    let mut piece = vec![0; 1 << 16];
    loop {
        let n = file.read(&mut piece)?;
        if n == 0 {
            return Ok(hex(&hash.finalize()));
        }
        hash.update(&piece[..n]);
    }
}

/// Whether every file has its checksum. A file is read once; later calls go by its size and time.
pub fn verify(root: &Path, model: &Model) -> Result<bool> {
    let folder = root.join(&model.name);
    let stamped = std::fs::read_to_string(folder.join(STAMP)).unwrap_or_default();
    let mut stamp = String::new();
    for file in &model.files {
        let path = folder.join(&file.file);
        let now = line(&path, file)?;
        if !stamped.lines().any(|line| line == now) && checksum(&path)? != file.sha256 {
            return Ok(false);
        }
        stamp += &now;
        stamp.push('\n');
    }
    if stamp != stamped {
        std::fs::write(folder.join(STAMP), stamp)?;
    }
    Ok(true)
}

pub fn remove(root: &Path, model: &Model) -> Result<()> {
    match std::fs::remove_dir_all(root.join(&model.name)) {
        Err(error) if error.kind() != ErrorKind::NotFound => Err(error.into()),
        _ => Ok(()),
    }
}

/// Why a download ended without the model.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Failure {
    Offline,
    NoSpace,
    Checksum,
    Failed,
    /// The user ended it.
    Cancelled,
}

impl Failure {
    pub fn reason(self) -> &'static str {
        match self {
            Self::Offline => "offline",
            Self::NoSpace => "no-space",
            Self::Checksum => "checksum",
            Self::Failed => "failed",
            Self::Cancelled => "",
        }
    }
}

fn disk(error: &std::io::Error) -> Failure {
    log::warn!("speech model: {error}");
    match error.kind() {
        ErrorKind::StorageFull | ErrorKind::QuotaExceeded => Failure::NoSpace,
        _ => Failure::Failed,
    }
}

fn network(error: &ureq::Error) -> Failure {
    log::warn!("speech model download: {error}");
    match error {
        ureq::Error::Io(_) | ureq::Error::HostNotFound | ureq::Error::ConnectionFailed | ureq::Error::Timeout(_) => {
            Failure::Offline
        }
        _ => Failure::Failed,
    }
}

/// The file at `url` to `part`, whose checksum and size must then be the list's.
fn fetch(file: &ModelFile, part: &Path, cancel: &AtomicBool, progress: &dyn Fn(u64)) -> Result<(), Failure> {
    let config = ureq::Agent::config_builder()
        .timeout_connect(Some(NETWORK_WAIT))
        .timeout_recv_response(Some(NETWORK_WAIT))
        .build();
    let response = ureq::Agent::from(config).get(&file.url).call().map_err(|e| network(&e))?;
    let mut body = response.into_body().into_reader();
    let mut out = File::create(part).map_err(|e| disk(&e))?;
    let mut hash = Sha256::new();
    let mut piece = vec![0; 1 << 16];
    let mut got = 0;
    loop {
        let n = body.read(&mut piece).map_err(|error| {
            log::warn!("speech model download: {error}");
            Failure::Offline
        })?;
        if cancel.load(Ordering::Relaxed) {
            return Err(Failure::Cancelled);
        }
        if n == 0 {
            break;
        }
        got += n as u64;
        if got > file.size {
            return Err(Failure::Checksum);
        }
        hash.update(&piece[..n]);
        out.write_all(&piece[..n]).map_err(|e| disk(&e))?;
        progress(got);
    }
    if got < file.size {
        return Err(Failure::Offline);
    }
    if hex(&hash.finalize()) != file.sha256 {
        return Err(Failure::Checksum);
    }
    out.sync_all().map_err(|e| disk(&e))
}

/// Downloads what of `model` is not there yet, each file through a temporary one. `progress` gets the bytes of the
/// model that are here.
pub fn download(root: &Path, model: &Model, cancel: &AtomicBool, progress: &dyn Fn(u64)) -> Result<(), Failure> {
    static PARTS: AtomicU64 = AtomicU64::new(0);
    let folder = root.join(&model.name);
    std::fs::create_dir_all(&folder).map_err(|e| disk(&e))?;
    let mut done = 0;
    for file in &model.files {
        let path = folder.join(&file.file);
        let here = std::fs::metadata(&path).is_ok_and(|m| m.len() == file.size)
            && checksum(&path).is_ok_and(|sha| sha == file.sha256);
        if !here {
            let number = PARTS.fetch_add(1, Ordering::Relaxed);
            let part = folder.join(format!("{}.part-{}-{number}", file.file, std::process::id()));
            let fetched = fetch(file, &part, cancel, &|got| progress(done + got))
                .and_then(|()| std::fs::rename(&part, &path).map_err(|e| disk(&e)));
            if fetched.is_err() {
                // Absent when the request failed before the file was made.
                let _ = std::fs::remove_file(&part);
            }
            fetched?;
        }
        done += file.size;
        progress(done);
    }
    match verify(root, model) {
        Ok(true) => Ok(()),
        Ok(false) => Err(Failure::Checksum),
        Err(error) => {
            log::warn!("speech model {}: {error:#}", model.name);
            Err(Failure::Failed)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader};
    use std::net::TcpListener;

    /// Answers one request with `length` promised and `sent` delivered, then closes.
    fn serve(length: usize, sent: Vec<u8>) -> String {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/model", listener.local_addr().unwrap());
        std::thread::spawn(move || {
            let (mut stream, _) = listener.accept().unwrap();
            let mut request = BufReader::new(stream.try_clone().unwrap());
            let mut header = String::new();
            while request.read_line(&mut header).unwrap() > 2 {
                header.clear();
            }
            write!(stream, "HTTP/1.1 200 OK\r\nContent-Length: {length}\r\n\r\n").unwrap();
            stream.write_all(&sent).unwrap();
        });
        url
    }

    fn model(url: String, content: &[u8]) -> Model {
        let sha256 = hex(&Sha256::digest(content));
        Model {
            name: "voice-test".into(),
            kind: Kind::Voice,
            language: "en".into(),
            title: "Test".into(),
            licence: "none".into(),
            author: "nobody".into(),
            files: vec![ModelFile { file: "model.onnx".into(), size: content.len() as u64, sha256, url }],
        }
    }

    fn fetched(model: &Model, root: &Path) -> Result<(), Failure> {
        download(root, model, &AtomicBool::new(false), &|_| {})
    }

    fn files(root: &Path) -> Vec<String> {
        let entries = std::fs::read_dir(root.join("voice-test")).unwrap();
        let mut names: Vec<_> = entries.map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
        names.sort();
        names
    }

    #[test]
    fn a_download_with_the_listed_checksum_is_ready() {
        let root = tempfile::tempdir().unwrap();
        let content = vec![7; 200_000];
        let model = model(serve(content.len(), content.clone()), &content);
        assert_eq!(state(root.path(), &model), State::Absent);
        fetched(&model, root.path()).unwrap();
        assert_eq!(state(root.path(), &model), State::Ready);
        assert_eq!(files(root.path()), ["model.onnx", STAMP]);
    }

    #[test]
    fn a_wrong_checksum_or_a_cut_connection_leaves_no_file() {
        let content = vec![7; 100_000];
        let other = vec![8; 100_000];
        let longer = vec![7; 100_001];
        for (length, sent, failure) in [
            (content.len(), other, Failure::Checksum),
            (longer.len(), longer, Failure::Checksum),
            (content.len(), content[..500].to_vec(), Failure::Offline),
        ] {
            let root = tempfile::tempdir().unwrap();
            let model = model(serve(length, sent), &content);
            assert_eq!(fetched(&model, root.path()), Err(failure));
            assert_eq!(files(root.path()), Vec::<String>::new());
        }
    }

    #[test]
    fn a_server_that_is_not_there_is_offline() {
        let root = tempfile::tempdir().unwrap();
        let address = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap();
        let model = model(format!("http://{address}/model"), b"model");
        assert_eq!(fetched(&model, root.path()), Err(Failure::Offline));
    }

    #[test]
    fn a_file_that_changed_after_its_check_is_broken() {
        let root = tempfile::tempdir().unwrap();
        let model = model(String::new(), b"the model");
        let path = root.path().join("voice-test/model.onnx");
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(&path, b"the model").unwrap();
        assert!(verify(root.path(), &model).unwrap());
        std::fs::write(&path, b"THE MODEL").unwrap();
        File::options().write(true).open(&path).unwrap().set_modified(UNIX_EPOCH).unwrap();
        assert!(!verify(root.path(), &model).unwrap());
        std::fs::write(&path, b"short").unwrap();
        assert_eq!(state(root.path(), &model), State::Broken);
    }

    #[test]
    fn a_list_cannot_name_files_outside_its_folder() {
        let list = |name: &str, file: &str| {
            format!(
                "[[model]]\nname='{name}'\nkind='voice'\nlanguage='en'\ntitle='t'\nlicence='l'\nauthor='a'\n\
                 [[model.file]]\nfile='{file}'\nsize=1\nsha256='{}'\nurl='u'\n",
                "0".repeat(64)
            )
        };
        assert_eq!(parse(&list("a", "model.onnx")).unwrap().len(), 1);
        for (name, file) in [("..", "x"), ("a/b", "x"), ("a", "../x"), ("a", ".hidden")] {
            assert!(parse(&list(name, file)).is_err(), "{name} {file}");
        }
    }

    #[test]
    fn the_shipped_list_is_valid_and_has_a_voice_and_a_listening_model() {
        let models = parse(include_str!("../../../data/speech-models.toml")).unwrap();
        for kind in [Kind::Voice, Kind::Listen] {
            assert!(models.iter().any(|m| m.kind == kind && m.speaks("en")));
        }
    }
}
