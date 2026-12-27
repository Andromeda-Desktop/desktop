//! `andromeda-photo-parts state`: one line, `ready`, `absent` or `broken`, and the bytes of the download.
//! `andromeda-photo-parts download`: lines of `have <bytes>`, then `done` or `failed <reason>`; ends when stdin closes.
//! `andromeda-photo-parts serve`: writes one byte 2 and ends when too little memory is free. Otherwise reads a photo on
//! stdin (`Photo::read`), writes one byte 1 once it has looked at it, then answers each press (`next_press`) with a byte 1 and the grid of scores, or a byte 0 for no thing there.

use andromeda_models::State;
use andromeda_photo_parts::{INPUT, Photo, Said, enough_free, next_press, point};
use anyhow::{Context, Result, bail, ensure};
use rten::{Model, NodeId, RunOptions, ThreadPool, Value};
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
/// What `serve` needs at its most, in kilobytes, and a little for the desktop beside it.
const NEEDED: u64 = 800_000;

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
    if !enough_free(&std::fs::read_to_string("/proc/meminfo").unwrap_or_default(), NEEDED) {
        std::io::stdout().write_all(&[2])?;
        return Ok(());
    }
    ensure!(andromeda_models::verify(&root, &model)?, "the model is not what the list says");
    let read = |file: &str| std::fs::read(root.join(&model.name).join(file)).with_context(|| format!("read {file}"));
    let (look, find) = (read(LOOK)?, read(FIND)?);
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Model)?;

    let threads = std::thread::available_parallelism().map_or(1, std::num::NonZero::get).min(THREADS);
    let pool = Arc::new(ThreadPool::with_num_threads(threads));
    let options = || Some(RunOptions::default().with_thread_pool(Some(Arc::clone(&pool))));
    let photo = Photo::read(&mut std::io::stdin().lock())?;
    let seen = look_at(&Model::load(look).context("load")?, &photo, &options)?;
    drop(photo);

    let find = Model::load(find).context("load")?;
    let node = |name: &str| node(&find, name);
    let given = [node(SEEN[0])?, node(SEEN[1])?, node(SEEN[2])?];
    let (points, labels) = (node("points")?, node("labels")?);
    let answers = [node("masks")?, node("scores")?];
    let ask = |places: &[(f32, f32)]| -> Result<Said> {
        // The model wants one more, empty point after the presses.
        let mut at: Vec<f32> = places.iter().flat_map(|&(u, v)| point(u, v)).collect();
        at.extend([0.0, 0.0]);
        let mut kinds = vec![1.0_f32; places.len()];
        kinds.push(-1.0);
        let at = NdTensor::from_data([1, kinds.len(), 2], at);
        let kinds = NdTensor::from_data([1, kinds.len()], kinds);
        let mut question = vec![(points, at.view().into()), (labels, kinds.view().into())];
        question.extend(given.iter().zip(&seen).map(|(&id, value)| (id, value.view().into())));
        let [masks, sure] = tensors(find.run(question, &answers, options())?)?;
        Said::new(masks.to_vec(), sure.to_vec())
    };

    let mut out = std::io::stdout().lock();
    let mut presses = std::io::stdin().lock();
    out.write_all(&[1])?;
    out.flush()?;
    while let Some(press) = next_press(&mut presses)? {
        let first = ask(&[press])?;
        let scores = match first.meant() {
            None => None,
            Some(answer) if first.wavers(answer) => {
                let again = ask(&[press, first.surest(answer)])?;
                Some(again.better(&first, answer).map_or_else(|| first.scores(answer), |i| again.scores(i)))
            }
            Some(answer) => Some(first.scores(answer)),
        };
        out.write_all(&[u8::from(scores.is_some())])?;
        out.write_all(&scores.unwrap_or_default())?;
        out.flush()?;
    }
    Ok(())
}

/// What the model keeps of a photo, by the names its two files share.
const SEEN: [&str; 3] = ["features", "s1", "s0"];

/// Looks at the photo in steps, from one `stop` of the model to the next: each step lets go of the memory it worked in, so
/// all of them together need no more than the largest.
fn look_at(look: &Model, photo: &Photo, options: &dyn Fn() -> Option<RunOptions>) -> Result<[Tensor<f32>; 3]> {
    let mut at = node(look, "image")?;
    let mut now = NdTensor::from_data([1, 3, INPUT, INPUT], photo.planes()).into_dyn();
    let [features, s1, s0] = [node(look, SEEN[0])?, node(look, SEEN[1])?, node(look, SEEN[2])?];
    let mut step = |to: &str, also: Option<NodeId>| -> Result<Option<Tensor<f32>>> {
        let to = node(look, to)?;
        let wanted: Vec<_> = std::iter::once(to).chain(also).collect();
        let mut said = look.run(vec![(at, now.view().into())], &wanted, options())?.into_iter();
        let next: Tensor<f32> = said.next().context("no answer")?.try_into()?;
        let also = said.next().map(TryInto::try_into).transpose()?;
        (at, now) = (to, next);
        Ok(also)
    };
    let s0 = step("stop0", Some(s0))?.context("no answer")?;
    step("stop1", None)?;
    let s1 = step("stop2", Some(s1))?.context("no answer")?;
    for stop in 3..STOPS {
        step(&format!("stop{stop}"), None)?;
    }
    let to = [features];
    let [features] = tensors(look.run(vec![(at, now.view().into())], &to, options())?)?;
    Ok([features, s1, s0])
}
/// Places between the blocks of the model where it can stop.
const STOPS: usize = 10;

fn node(model: &Model, name: &str) -> Result<NodeId> {
    model.node_id(name).with_context(|| format!("the model has no {name}"))
}

fn tensors<const N: usize>(values: Vec<Value>) -> Result<[Tensor<f32>; N]> {
    let all = values.into_iter().map(Tensor::<f32>::try_from).collect::<Result<Vec<_>, _>>()?;
    all.try_into().ok().context("the model answered in another shape")
}
