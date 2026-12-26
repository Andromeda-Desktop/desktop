//! `NeMo`'s cache-aware streaming `FastConformer` with greedy CTC on `rten`: chunk after chunk of one or more streams.

use super::fbank::{BINS, Fbank, Frames};
use crate::proto::Reply;
use andromeda_service::rten::{self as engine, options};
use anyhow::{Context, Result, ensure};
use rten::{Model, NodeId, ThreadPool, Value, ValueOrView};
use rten_tensor::prelude::*;
use rten_tensor::{NdTensor, Tensor};
use std::collections::HashMap;
use std::path::Path;
use std::sync::Arc;

const THREADS: usize = 1;
/// Captions and voice typing at once, with room to spare.
const STREAMS: usize = 8;
/// Loudness below this many decibels under full scale counts as silence.
const FLOOR_DB: f32 = 60.0;

struct Stream {
    frames: Frames,
    processed: usize,
    channel: Value,
    time: Value,
    channel_len: Value,
    previous: usize,
}

pub struct Listener {
    model: Model,
    pool: Arc<ThreadPool>,
    fbank: Fbank,
    symbols: Vec<String>,
    blank: usize,
    window: usize,
    shift: usize,
    first_window: usize,
    cache_channel: [usize; 3],
    cache_time: [usize; 3],
    inputs: Vec<NodeId>,
    outputs: Vec<NodeId>,
    streams: HashMap<u32, Stream>,
}

/// One symbol and its id per line; the word-start mark becomes a space.
fn symbols(path: &Path) -> Result<Vec<String>> {
    let text = std::fs::read_to_string(path).with_context(|| format!("read {}", path.display()))?;
    let mut symbols = Vec::new();
    for line in text.lines() {
        let (symbol, id) = line.rsplit_once(' ').context("bad tokens line")?;
        ensure!(id.parse::<usize>()? == symbols.len(), "token ids out of order");
        symbols.push(symbol.replacen('\u{2581}', " ", 1));
    }
    Ok(symbols)
}

/// 0 for silence, 1 for full scale, in steps of a hundredth.
fn loudness(samples: &[f32]) -> f32 {
    let power = samples.iter().map(|s| s * s).sum::<f32>() / samples.len().max(1) as f32;
    let level = ((10.0 * power.log10() + FLOOR_DB) / FLOOR_DB).clamp(0.0, 1.0);
    (level * 100.0).round() / 100.0
}

impl Listener {
    pub fn new(dir: &Path) -> Result<Self> {
        let model = engine::load(&dir.join("model.onnx"))?;
        let meta = |name: &str| -> Result<usize> {
            let value = model.metadata().get(name).with_context(|| format!("model has no {name}"))?;
            let value: usize = value.parse().with_context(|| format!("bad {name}"))?;
            ensure!((1..=100_000).contains(&value), "{name} out of range");
            Ok(value)
        };
        let symbols = symbols(&dir.join("tokens.txt"))?;
        let blank = meta("vocab_size")?;
        ensure!(symbols.len() == blank + 1 && symbols[blank] == "<blk>", "tokens do not fit the model");
        let dims = |p: &str| -> Result<[usize; 3]> {
            let dims = [meta(&format!("{p}_dim1"))?, meta(&format!("{p}_dim2"))?, meta(&format!("{p}_dim3"))?];
            ensure!(dims.iter().try_fold(1_usize, |n, &d| n.checked_mul(d)).is_some_and(|n| n <= 1 << 22), "huge {p}");
            Ok(dims)
        };
        let (window, shift, first_window) = (meta("window_size")?, meta("chunk_shift")?, meta("first_window_size")?);
        ensure!(first_window <= shift && shift <= window && window <= 4096, "chunk sizes do not fit each other");
        let (cache_channel, cache_time) = (dims("cache_last_channel")?, dims("cache_last_time")?);
        let inputs = model.input_ids().to_vec();
        let outputs = model.output_ids().to_vec();
        ensure!(inputs.len() == 5 && outputs.len() == 5, "unexpected model signature");
        Ok(Self {
            pool: Arc::new(ThreadPool::with_num_threads(THREADS)),
            fbank: Fbank::default(),
            symbols,
            blank,
            window,
            shift,
            first_window,
            cache_channel,
            cache_time,
            inputs,
            outputs,
            model,
            streams: HashMap::new(),
        })
    }

    pub fn forget(&mut self, id: u32) {
        self.streams.remove(&id);
    }

    /// Takes `channels` interleaved channels of 16 kHz sound and answers with its loudness and the new text.
    pub fn hear(&mut self, id: u32, channels: u8, samples: &[i16]) -> Result<Reply> {
        let channels = usize::from(channels);
        ensure!((1..=8).contains(&channels) && samples.len().is_multiple_of(channels), "bad channel count");
        let mono: Vec<f32> = samples
            .chunks_exact(channels)
            .map(|frame| frame.iter().map(|&s| f32::from(s)).sum::<f32>() / (32_768.0 * channels as f32))
            .collect();
        let mut stream = if let Some(stream) = self.streams.remove(&id) {
            stream
        } else {
            ensure!(self.streams.len() < STREAMS, "too many streams");
            let zeros = |[a, b, c]: [usize; 3]| Value::from(Tensor::<f32>::zeros(&[1, a, b, c]));
            Stream {
                frames: Frames::default(),
                processed: 0,
                channel: zeros(self.cache_channel),
                time: zeros(self.cache_time),
                channel_len: Value::from(Tensor::<i32>::zeros(&[1])),
                previous: self.blank,
            }
        };
        self.fbank.accept(&mut stream.frames, &mono);
        let mut text = String::new();
        while self.decode(&mut stream, &mut text)? {}
        // The next chunk reaches back no further than this.
        stream.frames.drop_before(stream.processed.saturating_sub(self.window - self.shift));
        self.streams.insert(id, stream);
        Ok(Reply::Heard { level: loudness(&mono), text })
    }

    /// Runs the model over the next whole chunk, when one is there.
    fn decode(&self, s: &mut Stream, text: &mut String) -> Result<bool> {
        // The first chunk is shorter and has nothing before it. Each later one repeats the `window - shift` frames
        // that precede it, whose output the graph drops once its cache is not empty; zeros stand where the sound has
        // fewer.
        let (frames, end) = match s.processed {
            0 => (self.first_window, self.first_window),
            done => (self.window, done + self.shift),
        };
        if end > s.frames.count() {
            return Ok(false);
        }
        let (from, zeros) = (end.saturating_sub(frames), frames.saturating_sub(end));
        // Frames by bins to bins by frames.
        let mut planes = vec![0.0_f32; BINS * frames];
        for (t, frame) in s.frames.range(from, end).as_chunks::<BINS>().0.iter().enumerate() {
            for (bin, &value) in frame.iter().enumerate() {
                planes[bin * frames + zeros + t] = value;
            }
        }
        s.processed = end;
        let audio = NdTensor::from_data([1, BINS, frames], planes);
        let length = Tensor::from_data(&[1], vec![i32::try_from(frames)?]);
        let inputs: Vec<(NodeId, ValueOrView)> = vec![
            (self.inputs[0], audio.view().into()),
            (self.inputs[1], length.view().into()),
            (self.inputs[2], s.channel.as_view().into()),
            (self.inputs[3], s.time.as_view().into()),
            (self.inputs[4], s.channel_len.as_view().into()),
        ];
        let wanted = [self.outputs[0], self.outputs[2], self.outputs[3], self.outputs[4]];
        let mut out = self.model.run(inputs, &wanted, Some(options(&self.pool)))?.into_iter();
        let mut next = || out.next().context("missing model output");
        let log_probs: Tensor<f32> = next()?.try_into()?;
        s.channel = next()?;
        s.time = next()?;
        s.channel_len = next()?;
        ensure!(log_probs.ndim() == 3 && log_probs.size(2) == self.symbols.len(), "unexpected output shape");
        for row in log_probs.to_vec().chunks_exact(self.symbols.len()) {
            // The first of equal values wins, as with `std::max_element`.
            let best = row.iter().enumerate().fold(0, |best, (i, &v)| if v > row[best] { i } else { best });
            if best != self.blank && best != s.previous && self.symbols[best] != "<unk>" {
                text.push_str(&self.symbols[best]);
            }
            s.previous = best;
        }
        Ok(true)
    }
}
