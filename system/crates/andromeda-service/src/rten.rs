//! How the children run their models.

use ::rten::{Model, ModelOptions, RunOptions, ThreadPool};
use anyhow::{Context, Result, anyhow};
use std::path::Path;
use std::sync::Arc;

pub fn load(path: &Path) -> Result<Model> {
    // Not `load_file`: it resolves the path with `readlink`, which the sandbox refuses.
    let data = std::fs::read(path).with_context(|| format!("read {}", path.display()))?;
    // Without prepacking the weights are packed again at every run, which dominates on short chunks.
    ModelOptions::with_all_ops().prepack_weights(true).load(data).map_err(|e| anyhow!("load {}: {e}", path.display()))
}

pub fn options(pool: &Arc<ThreadPool>) -> RunOptions {
    RunOptions::default().with_thread_pool(Some(pool.clone()))
}
