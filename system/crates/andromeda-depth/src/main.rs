//! `andromeda-depth <model>`: reads one picture on stdin (`ADP1`, width and height as little-endian u32, RGB bytes)
//! and writes its foreground mask on stdout (width x height bytes, 255 = in front of the clock), then exits.

use andromeda_depth::{Picture, foreground, model_size};
use anyhow::{Context, Result, ensure};
use rten::{Model, RunOptions, ThreadPool};
use rten_tensor::prelude::*;
use rten_tensor::{NdTensor, Tensor};
use rustix::process::{Resource, Rlimit, nice, setrlimit};
use std::io::Write;
use std::sync::Arc;

const THREADS: usize = 2;
const CPU_SECONDS: u64 = 60;

fn main() -> Result<()> {
    let path = std::env::args_os().nth(1).context("usage: andromeda-depth <model>")?;
    let model = std::fs::read(&path).with_context(|| format!("read {}", path.display()))?;
    nice(19).context("nice")?;
    setrlimit(Resource::Cpu, Rlimit { current: Some(CPU_SECONDS), maximum: Some(CPU_SECONDS) }).context("setrlimit")?;
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Document)?;

    let picture = Picture::read(&mut std::io::stdin().lock())?;
    let depth = infer(model, &picture)?;
    let mask = foreground(&picture, &depth);
    std::io::stdout().lock().write_all(&mask).context("write mask")
}

fn infer(model: Vec<u8>, picture: &Picture) -> Result<Vec<f32>> {
    let (w, h) = model_size(picture.width, picture.height);
    let model = Model::load(model).context("load model")?;
    let input = NdTensor::from_data([1, 3, h, w], picture.normalized(w, h));
    let options = RunOptions::default().with_thread_pool(Some(Arc::new(ThreadPool::with_num_threads(THREADS))));
    let output: Tensor<f32> = model.run_one(input.view().into(), Some(options))?.try_into()?;
    ensure!(output.len() == w * h, "model returned {} values for {w}x{h}", output.len());
    Ok(output.to_vec())
}
