//! The models on `rten`: detection over a whole picture, then one line at a time, each on one thread.

use crate::geom::{self, Quad};
use crate::picture::Picture;
use crate::proto::{Reader, Reading, Word};
use crate::recognize::Decoded;
use crate::script::Script;
use crate::{detect, models, order, recognize, script};
use andromeda_service::rten::{load, options};
use anyhow::{Context, Result, anyhow, ensure};
use rten::{Model, ThreadPool};
use rten_tensor::prelude::*;
use rten_tensor::{NdTensor, NdTensorView};
use std::path::PathBuf;
use std::sync::{Arc, OnceLock};

/// A line is cut this much of its height wider than detected, so that marks above and below its letters stay in it.
const PAD: f32 = 0.06;
/// The classifier proposes to turn a line only when this sure; else it turns good lines.
const TURN_SURE: f32 = 0.9;
/// It misjudges short lines such as "9 x" with more confidence than that.
const TURN_SURE_SHORT: f32 = 0.99;
/// A proposed turn is taken when the line reads at least this surely that way, and surer than as it stands.
const TURNED_READS: f32 = 0.8;
const TURN_SIZE: (usize, usize) = (160, 80);
const MEAN: [f32; 3] = [0.485, 0.456, 0.406];
const STD: [f32; 3] = [0.229, 0.224, 0.225];

struct Recognizer {
    model: Model,
    keys: Vec<String>,
}

impl Recognizer {
    fn decode(&self, line: &Picture, pool: &Arc<ThreadPool>) -> Result<Decoded> {
        let input = recognize::input(line);
        let (shape, scores) = run(&self.model, [1, 3, recognize::HEIGHT, input.width], input.data, pool)?;
        let classes = self.keys.len() + 2;
        ensure!(shape.len() == 3 && shape[2] == classes, "the keys do not fit the model: {shape:?}");
        Ok(recognize::decode(&scores, &self.keys, input.width, input.used))
    }
}

fn straighten(picture: &Picture, quad: &Quad) -> Picture {
    picture.straighten(&geom::padded(quad, PAD))
}

/// Each model is loaded when it is first needed.
pub struct Engine {
    /// The folder of the shipped list.
    shipped: PathBuf,
    /// The downloads.
    data: PathBuf,
    detector: OnceLock<Model>,
    turner: OnceLock<Model>,
    recognizers: [OnceLock<Recognizer>; 5],
}

fn kept<T>(slot: &OnceLock<T>, make: impl FnOnce() -> Result<T>) -> Result<&T> {
    if let Some(value) = slot.get() {
        return Ok(value);
    }
    // Two lines may load the same model at once; the first kept is used.
    let loaded = make()?;
    Ok(slot.get_or_init(|| loaded))
}

fn run(model: &Model, shape: [usize; 4], data: Vec<f32>, pool: &Arc<ThreadPool>) -> Result<(Vec<usize>, Vec<f32>)> {
    let input: NdTensor<f32, 4> = NdTensor::from_data(shape, data);
    let view: NdTensorView<f32, 4> = input.view();
    let output = model.run_one(view.into(), Some(options(pool))).map_err(|e| anyhow!("run: {e}"))?;
    let output = output.into_tensor::<f32>().context("output is not f32")?;
    Ok((output.shape().to_vec(), output.to_vec()))
}

/// The classifier's input: the line at its size, red first.
fn turn_input(line: &Picture) -> Vec<f32> {
    let (width, height) = TURN_SIZE;
    let resized = line.resize(width, height);
    let mut data = Vec::with_capacity(3 * width * height);
    for c in 0..3 {
        let value = |p: &[u8; 3]| (f32::from(p[2 - c]) / 255.0 - MEAN[c]) / STD[c];
        data.extend(resized.data.as_chunks().0.iter().map(value));
    }
    data
}

impl Engine {
    pub fn new(shipped: PathBuf, data: PathBuf) -> Self {
        Self { shipped, data, detector: OnceLock::new(), turner: OnceLock::new(), recognizers: Default::default() }
    }

    fn included(&self, file: &str) -> PathBuf {
        self.shipped.join(Script::Latin.name()).join(file)
    }

    fn recognizer(&self, reader: Reader) -> Result<&Recognizer> {
        let (slot, path, keys) = match reader {
            Reader::Fast => (0, self.included(models::FAST), "fast"),
            Reader::Accurate | Reader::Script(Script::Latin) => (1, self.included(models::ACCURATE), "latin"),
            Reader::Script(script) => {
                let slot = match script {
                    Script::ChineseJapanese => 2,
                    Script::Devanagari => 3,
                    Script::Cyrillic | Script::Latin => 4,
                };
                (slot, models::downloaded(&self.data, script), script.name())
            }
        };
        kept(&self.recognizers[slot], || {
            let keys = models::keys(&self.shipped, keys);
            let keys = std::fs::read_to_string(&keys).with_context(|| format!("read {}", keys.display()))?;
            let keys = keys.split('\n').filter(|key| !key.is_empty()).map(str::to_owned).collect();
            Ok(Recognizer { model: load(&path)?, keys })
        })
    }

    /// The picture's lines in reading order, each with its block.
    pub fn detect(&self, picture: &Picture, pool: &Arc<ThreadPool>) -> Result<Vec<(u32, Quad)>> {
        let model = kept(&self.detector, || load(&self.included(models::DETECT)))?;
        let input = detect::input(picture);
        let (width, height) = (input.width, input.height);
        let (shape, map) = run(model, [1, 3, height, width], input.data, pool)?;
        ensure!(shape == [1, 1, height, width], "unexpected detection output {shape:?}");
        let quads = detect::boxes(&map, width, height, (picture.width, picture.height));
        Ok(order::order(&quads).into_iter().map(|(line, block)| (block, quads[line])).collect())
    }

    /// Whether the classifier takes the line for upside down.
    fn upside_down(&self, line: &Picture, pool: &Arc<ThreadPool>) -> Result<bool> {
        let turner = kept(&self.turner, || load(&self.included(models::TURN)))?;
        let (width, height) = TURN_SIZE;
        let (shape, scores) = run(turner, [1, 3, height, width], turn_input(line), pool)?;
        ensure!(shape == [1, 2], "unexpected classifier output {shape:?}");
        let sure = if line.width < 2 * line.height { TURN_SURE_SHORT } else { TURN_SURE };
        Ok(scores[1] > sure)
    }

    pub fn read(&self, picture: &Picture, quad: &Quad, reader: Reader, pool: &Arc<ThreadPool>) -> Result<Reading> {
        let recognizer = self.recognizer(reader)?;
        let (mut start, mut line) = (*quad, straighten(picture, quad));
        // A line that runs down the picture.
        if line.height as f32 >= 1.5 * line.width as f32 {
            start = geom::turned(&start, 1);
            line = straighten(picture, &start);
        }
        let mut decoded = recognizer.decode(&line, pool)?;
        // The classifier takes upright Cyrillic and Devanagari for upside down, so the reader has the last word.
        if self.upside_down(&line, pool)? {
            let other = geom::turned(&start, 2);
            let turned = straighten(picture, &other);
            let again = recognizer.decode(&turned, pool)?;
            if again.confidence >= TURNED_READS && again.confidence > decoded.confidence {
                (start, line, decoded) = (other, turned, again);
            }
        }
        let [width, height] = geom::size(&start);
        let pad = PAD * height;
        // A place along the cut line, on the line as detected.
        let along = |at: f32| ((at * (width + 2.0 * pad) - pad) / width.max(1.0)).clamp(0.0, 1.0);
        let words = decoded
            .words
            .iter()
            .map(|w| Word {
                start: w.start as u32,
                end: w.end as u32,
                quad: geom::part(&start, along(w.from), along(w.to)),
            })
            .collect();
        let headline = if reader == Reader::Fast { script::headline(&line) } else { 0.0 };
        Ok(Reading { text: decoded.text, confidence: decoded.confidence, headline, words })
    }
}
