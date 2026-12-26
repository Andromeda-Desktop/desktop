//! `andromeda-photo-parts state`: one line, `ready`, `absent` or `broken`, and the bytes of the download.
//! `andromeda-photo-parts download`: lines of `have <bytes>`, then `done` or `failed <reason>`; ends when stdin closes.
//! `andromeda-photo-parts serve`: reads a photo on stdin (`Photo::read`), writes one byte 1 once it has looked at it, then
//! answers each press (`next_press`) with a byte 1 and the grid of scores, or a byte 0 for no thing there.

use andromeda_models::State;
use andromeda_photo_parts::{ANSWERS, GRID, INPUT, Photo, meant, next_press, scores};
use anyhow::{Context, Result, bail, ensure};
use rten::{Model, RunOptions, ThreadPool, Value};
use rten_tensor::prelude::*;
use rten_tensor::{NdTensor, Tensor};
use serde::Deserialize;
use std::io::Write;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

const FOLDER: &str = "photo-parts";
const LOOK: &str = "look.onnx";
const FIND: &str = "find.onnx";
/// More threads hardly help, and the editor and the desktop keep theirs.
const THREADS: usize = 4;

#[derive(Clone, Debug, Deserialize)]
struct About {}

fn listed() -> Result<(PathBuf, andromeda_models::Model<About>)> {
    let model = andromeda_models::shipped(FOLDER)?.into_iter().next().context("the list is empty")?;
    Ok((andromeda_models::data_dir(FOLDER)?, model))
}

fn main() -> Result<()> {
    env_logger::init();
    match std::env::args().nth(1).as_deref() {
        Some("state") => state(),
        Some("download") => download(),
        Some("serve") => serve(),
        _ => bail!("usage: andromeda-photo-parts state|download|serve"),
    }
}

fn state() -> Result<()> {
    let (root, model) = listed()?;
    let word = match andromeda_models::state(&root, &model) {
        State::Ready => "ready",
        State::Absent => "absent",
        State::Broken => "broken",
    };
    println!("{word} {}", model.size());
    Ok(())
}

fn download() -> Result<()> {
    let (root, model) = listed()?;
    let cancel = Arc::new(AtomicBool::new(false));
    std::thread::spawn({
        let cancel = Arc::clone(&cancel);
        move || {
            // The end of stdin or its error: whoever asked is gone or no longer wants it.
            let _ = std::io::copy(&mut std::io::stdin().lock(), &mut std::io::sink());
            cancel.store(true, Ordering::Relaxed);
        }
    });
    let told = AtomicU64::new(0);
    let step = (model.size() / 200).max(1);
    let result = andromeda_models::download(&root, &model, &cancel, &|have| {
        if have >= told.load(Ordering::Relaxed) + step || have == model.size() {
            told.store(have, Ordering::Relaxed);
            println!("have {have}");
        }
    });
    match result {
        Ok(()) => println!("done"),
        Err(failure) => println!("failed {}", failure.reason()),
    }
    Ok(())
}

fn serve() -> Result<()> {
    let (root, model) = listed()?;
    ensure!(andromeda_models::verify(&root, &model)?, "the model is not what the list says");
    let read = |file: &str| std::fs::read(root.join(&model.name).join(file)).with_context(|| format!("read {file}"));
    let (look, find) = (read(LOOK)?, read(FIND)?);
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Model)?;

    let photo = Photo::read(&mut std::io::stdin().lock())?;
    let threads = std::thread::available_parallelism().map_or(1, std::num::NonZero::get).min(THREADS);
    let pool = Arc::new(ThreadPool::with_num_threads(threads));
    let options = || Some(RunOptions::default().with_thread_pool(Some(Arc::clone(&pool))));
    let input = NdTensor::from_data([1, 3, INPUT, INPUT], photo.planes());
    let seen: Tensor<f32> = Model::load(look).context("load")?.run_one(input.view().into(), options())?.try_into()?;
    drop(input);
    let find = Model::load(find).context("load")?;
    let node = |name: &str| find.node_id(name).with_context(|| format!("the model has no {name}"));
    let (features, points, labels) = (node("features")?, node("points")?, node("labels")?);
    let answers = [node("masks")?, node("scores")?];

    let mut out = std::io::stdout().lock();
    let mut presses = std::io::stdin().lock();
    out.write_all(&[1])?;
    out.flush()?;
    while let Some((u, v)) = next_press(&mut presses)? {
        // The model wants a second, empty point beside a single press.
        let [x, y] = photo.point(u, v);
        let press = NdTensor::from_data([1, 2, 2], vec![x, y, 0.0, 0.0]);
        let kinds = NdTensor::from_data([1, 2], vec![1.0_f32, -1.0]);
        let given = vec![(features, seen.view().into()), (points, press.view().into()), (labels, kinds.view().into())];
        let mut said = find.run(given, &answers, options())?.into_iter();
        let mut next = || -> Result<Vec<f32>> {
            let value: Value = said.next().context("no answer")?;
            Ok(Tensor::<f32>::try_from(value)?.to_vec())
        };
        let (masks, sure) = (next()?, next()?);
        ensure!(masks.len() == ANSWERS * GRID * GRID && sure.len() == ANSWERS, "the model answered in another shape");
        match meant(&masks, &sure, &photo) {
            Some(answer) => {
                out.write_all(&[1])?;
                out.write_all(&scores(&masks, answer))?;
            }
            None => out.write_all(&[0])?,
        }
        out.flush()?;
    }
    Ok(())
}
