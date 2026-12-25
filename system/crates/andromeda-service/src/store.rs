//! A service's models as its callers see them: the states, the downloads that run and what `ModelChanged` says.

use andromeda_models::{self as models, Failure, Model, State as Files};
use anyhow::Result;
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::{Duration, Instant};

const PROGRESS: Duration = Duration::from_millis(250);
/// A download that gets nothing for this long has lost its server.
const STALL: Duration = Duration::from_secs(60);

/// Sends the service's `ModelChanged`.
pub trait Announce: Send + Sync + 'static {
    fn model_changed(&self, name: &str, state: &str, loaded: u64, reason: &str) -> impl Future<Output = ()> + Send;
}

#[derive(Clone)]
struct Download {
    cancel: Arc<AtomicBool>,
    loaded: Arc<AtomicU64>,
}

struct Held {
    downloads: HashMap<String, Download>,
    /// Models whose checksum was found wrong.
    broken: HashSet<String>,
    /// When the last download ended.
    active: Instant,
}

pub struct Store<A, N> {
    models: Vec<Model<A>>,
    root: PathBuf,
    announce: N,
    held: Mutex<Held>,
}

impl<A: Clone + Send + Sync + 'static, N: Announce> Store<A, N> {
    pub fn new(models: Vec<Model<A>>, root: PathBuf, announce: N) -> Arc<Self> {
        let held = Held { downloads: HashMap::new(), broken: HashSet::new(), active: Instant::now() };
        Arc::new(Self { models, root, announce, held: Mutex::new(held) })
    }

    fn held(&self) -> MutexGuard<'_, Held> {
        self.held.lock().unwrap_or_else(PoisonError::into_inner)
    }

    pub fn models(&self) -> &[Model<A>] {
        &self.models
    }

    /// Where downloads go: one folder for each model.
    pub fn root(&self) -> &Path {
        &self.root
    }

    pub fn model(&self, name: &str) -> Option<&Model<A>> {
        self.models.iter().find(|m| m.name == name)
    }

    /// The state the caller sees, and the bytes of the model that are here.
    pub fn state(&self, model: &Model<A>) -> (&'static str, u64) {
        let (download, broken) = {
            let held = self.held();
            (held.downloads.get(&model.name).cloned(), held.broken.contains(&model.name))
        };
        if let Some(download) = download {
            return ("loading", download.loaded.load(Ordering::Relaxed));
        }
        match models::state(&self.root, model) {
            Files::Absent => ("absent", 0),
            Files::Broken => ("broken", 0),
            Files::Ready if broken => ("broken", 0),
            Files::Ready => ("ready", model.size()),
        }
    }

    /// Whether a ready model's files have their checksums. One that has not is broken from here on.
    pub async fn verify(&self, model: &Model<A>) -> Result<bool> {
        let (root, checked) = (self.root.clone(), model.clone());
        let right = tokio::task::spawn_blocking(move || models::verify(&root, &checked)).await??;
        if !right {
            self.held().broken.insert(model.name.clone());
            self.announce.model_changed(&model.name, "broken", 0, "checksum").await;
        }
        Ok(right)
    }

    /// Starts the download of a model that is not ready. Returns once it runs.
    pub async fn download(self: &Arc<Self>, model: &Model<A>) {
        if let ("ready", loaded) = self.state(model) {
            self.announce.model_changed(&model.name, "ready", loaded, "").await;
            return;
        }
        let download = Download { cancel: Arc::new(AtomicBool::new(false)), loaded: Arc::new(AtomicU64::new(0)) };
        {
            let mut held = self.held();
            if held.downloads.contains_key(&model.name) {
                return;
            }
            held.downloads.insert(model.name.clone(), download.clone());
        }
        tokio::spawn(self.clone().run(model.clone(), download));
    }

    /// Runs one download and tells how it goes, until it ends or `cancel` takes it away.
    async fn run(self: Arc<Self>, model: Model<A>, download: Download) {
        self.announce.model_changed(&model.name, "loading", 0, "").await;
        let (root, wanted, work) = (self.root.clone(), model.clone(), download.clone());
        let mut worker = tokio::task::spawn_blocking(move || {
            models::download(&root, &wanted, &work.cancel, &|got| work.loaded.store(got, Ordering::Relaxed))
        });
        let mut told = 0;
        let mut moved = Instant::now();
        let mut tick = tokio::time::interval(PROGRESS);
        let result = loop {
            tokio::select! {
                result = &mut worker => break result.unwrap_or(Err(Failure::Failed)),
                _ = tick.tick() => {
                    if download.cancel.load(Ordering::Relaxed) {
                        return;
                    }
                    let loaded = download.loaded.load(Ordering::Relaxed);
                    if loaded != told {
                        (told, moved) = (loaded, Instant::now());
                        self.announce.model_changed(&model.name, "loading", loaded, "").await;
                    } else if moved.elapsed() >= STALL {
                        // The thread is left in its read; its file is its own and goes when the read ends.
                        download.cancel.store(true, Ordering::Relaxed);
                        break Err(Failure::Offline);
                    }
                }
            }
        };
        {
            let mut held = self.held();
            let mine = held.downloads.get(&model.name).is_some_and(|d| Arc::ptr_eq(&d.cancel, &download.cancel));
            if !mine {
                return;
            }
            held.downloads.remove(&model.name);
            held.active = Instant::now();
            if result.is_ok() {
                held.broken.remove(&model.name);
            }
        }
        match result {
            Ok(()) => self.announce.model_changed(&model.name, "ready", model.size(), "").await,
            Err(failure) => {
                let (state, loaded) = self.state(&model);
                self.announce.model_changed(&model.name, state, loaded, failure.reason()).await;
            }
        }
    }

    /// Ends a download of `name` that runs, and forgets what was found wrong with its files.
    pub fn cancel(&self, name: &str) {
        let mut held = self.held();
        if let Some(download) = held.downloads.remove(name) {
            download.cancel.store(true, Ordering::Relaxed);
        }
        held.broken.remove(name);
    }

    /// Deletes the model's files, after `cancel`.
    pub async fn delete(&self, model: &Model<A>) -> Result<()> {
        models::remove(&self.root, model)?;
        self.announce.model_changed(&model.name, "absent", 0, "").await;
        Ok(())
    }

    /// Whether no download runs and none has ended within `limit`.
    pub fn idle(&self, now: Instant, limit: Duration) -> bool {
        let held = self.held();
        held.downloads.is_empty() && now.duration_since(held.active) >= limit
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Silent;

    impl Announce for Silent {
        async fn model_changed(&self, _: &str, _: &str, _: u64, _: &str) {}
    }

    #[test]
    fn a_download_that_runs_keeps_the_service() {
        let root = tempfile::tempdir().unwrap();
        let store = Store::<(), _>::new(Vec::new(), root.path().into(), Silent);
        let limit = Duration::from_secs(60);
        let later = Instant::now() + 2 * limit;
        assert!(store.idle(later, limit));
        let download = Download { cancel: Arc::new(AtomicBool::new(false)), loaded: Arc::new(AtomicU64::new(0)) };
        store.held().downloads.insert("voice".into(), download);
        assert!(!store.idle(later, limit));
        store.cancel("voice");
        assert!(store.idle(later, limit));
    }
}
