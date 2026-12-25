//! A Piper (VITS) voice on `rten`, one sentence at a time: the sentence goes through the text half of the model once,
//! then the waveform half runs on a few frames after another, so sound starts early and a new speed needs no restart.

use super::align;
use super::espeak::Espeak;
use crate::proto::{Reply, Word};
use crate::text;
use andromeda_service::rten::{self as engine, options};
use anyhow::{Context, Result, ensure};
use rten::{Model, NodeId, ThreadPool, Value, ValueOrView};
use rten_tensor::Tensor;
use rten_tensor::prelude::*;
use serde::Deserialize;
use std::collections::HashMap;
use std::ops::Range;
use std::path::Path;
use std::sync::Arc;

const THREADS: usize = 2;
/// Waveform frames per chunk: a small first one for an early first sound.
const FIRST_CHUNK: usize = 20;
const CHUNK: usize = 40;
/// Frames of context on both sides of a chunk.
const OVERLAP: usize = 10;
/// The graph output the waveform half starts from, and the frames each input sound lasts.
const LATENT: &str = "vocoder_latent";
const DURATIONS: &str = "/Ceil_output_0";
const STRESS: [char; 2] = ['ˈ', 'ˌ'];

#[derive(Deserialize)]
pub struct Config {
    audio: Audio,
    pub espeak: EspeakConfig,
    inference: Inference,
    phoneme_id_map: HashMap<String, Vec<i64>>,
}

#[derive(Deserialize)]
struct Audio {
    sample_rate: u32,
}

#[derive(Deserialize)]
pub struct EspeakConfig {
    pub voice: String,
}

#[derive(Deserialize)]
struct Inference {
    noise_scale: f32,
    length_scale: f32,
    noise_w: f32,
}

impl Config {
    pub fn read(dir: &Path) -> Result<Self> {
        let path = dir.join("config.json");
        let text = std::fs::read_to_string(&path).with_context(|| format!("read {}", path.display()))?;
        let config: Self = serde_json::from_str(&text).context("voice config")?;
        ensure!((8_000..=48_000).contains(&config.audio.sample_rate), "unsupported sample rate");
        Ok(config)
    }
}

struct Encoded {
    /// Channels by frames.
    latent: Vec<f32>,
    channels: usize,
    /// The frame each input id begins at, then the number of frames.
    starts: Vec<usize>,
}

impl Encoded {
    fn frames(&self) -> usize {
        self.starts.last().copied().unwrap_or(0)
    }

    /// Where `frame` of `self` is in `other`, a run of the same ids at another speed.
    fn carry(&self, frame: usize, other: &Self) -> usize {
        let id = self.starts.partition_point(|&start| start <= frame).saturating_sub(1);
        match (self.starts.get(id + 1), other.starts.get(id + 1)) {
            (Some(&end), Some(&other_end)) => {
                let share = (frame - self.starts[id]) as f32 / (end - self.starts[id]).max(1) as f32;
                other.starts[id] + (share * (other_end - other.starts[id]) as f32).round() as usize
            }
            _ => other.frames(),
        }
    }
}

/// A sentence as the model takes it: its ids, and each word's bytes in it with the id the word begins with.
type Sounds = (Vec<i32>, Vec<(Range<usize>, usize)>);

struct Sentence {
    ids: Vec<i32>,
    /// Each word's bytes in the sentence and the id it begins with.
    words: Vec<(Range<usize>, usize)>,
    encoded: Encoded,
    rate: f32,
    /// The next frame to make, and the next word to report.
    frame: usize,
    word: usize,
}

pub struct Voice {
    model: Model,
    pool: Arc<ThreadPool>,
    ids: HashMap<char, i32>,
    config: Config,
    latent: NodeId,
    durations: NodeId,
    espeak: Espeak,
    sentence: Option<Sentence>,
}

/// `espeak-ng` marks a change of language as `(fr)`; combined letters are split as the voice's ids have them.
fn cleaned(phonemes: &str) -> String {
    let mut inside = false;
    let mut out = String::new();
    for c in phonemes.chars() {
        match c {
            '(' => inside = true,
            ')' => inside = false,
            _ if inside => {}
            'ç' => out.push_str("c\u{327}"),
            _ => out.push(c),
        }
    }
    out
}

/// Whether `c` is a sound of a word, not the space, stress or punctuation between them.
fn sounds(c: char) -> bool {
    !STRESS.contains(&c) && !" .,;:!?".contains(c)
}

impl Voice {
    pub fn new(dir: &Path, config: Config, espeak: Espeak) -> Result<Self> {
        let model = engine::load(&dir.join("model.onnx"))?;
        ensure!(model.input_ids().len() == 3 && !model.output_ids().is_empty(), "unexpected voice signature");
        let latent = model.node_id(LATENT)?;
        let durations = model.node_id(DURATIONS)?;
        let ids = config
            .phoneme_id_map
            .iter()
            .filter_map(|(symbol, id)| {
                let mut chars = symbol.chars();
                let symbol = chars.next().filter(|_| chars.next().is_none())?;
                Some((symbol, i32::try_from(*id.first()?).ok()?))
            })
            .collect::<HashMap<_, _>>();
        ensure!(['^', '$', '_'].iter().all(|c| ids.contains_key(c)), "the voice has no start, end or pad id");
        let pool = Arc::new(ThreadPool::with_num_threads(THREADS));
        Ok(Self { model, pool, ids, config, latent, durations, espeak, sentence: None })
    }

    pub fn sample_rate(&self) -> u32 {
        self.config.audio.sample_rate
    }

    /// The ids of `sentence` and where its words begin in them; none when it has no sounds.
    fn ids(&mut self, sentence: &str) -> Result<Option<Sounds>> {
        let mut said: Vec<char> = Vec::new();
        for (clause, mark) in text::clauses(sentence) {
            let clause = cleaned(&self.espeak.phonemes(&sentence[clause])?);
            if !said.is_empty() && !clause.is_empty() {
                said.push(' ');
            }
            said.extend(clause.chars());
            said.extend(mark);
        }
        let spoken: Vec<usize> = (0..said.len()).filter(|&i| sounds(said[i])).collect();
        if spoken.is_empty() {
            return Ok(None);
        }
        let ranges = text::words(sentence);
        let mut alone = Vec::with_capacity(ranges.len());
        for range in &ranges {
            let phonemes = cleaned(&self.espeak.phonemes(&sentence[range.clone()])?);
            alone.push(phonemes.chars().filter(|&c| sounds(c)).collect());
        }
        let line: Vec<char> = spoken.iter().map(|&i| said[i]).collect();
        let starts = align::starts(&line, &alone);

        let pad = self.ids[&'_'];
        let mut ids = vec![self.ids[&'^'], pad];
        let mut id_of = Vec::with_capacity(said.len());
        for c in &said {
            id_of.push(ids.len());
            if let Some(&id) = self.ids.get(c) {
                ids.extend([id, pad]);
            }
        }
        ids.push(self.ids[&'$']);
        let words = ranges
            .into_iter()
            .zip(starts)
            .map(|(range, start)| {
                let mut at = spoken.get(start).copied().unwrap_or(said.len());
                while at > 0 && STRESS.contains(&said[at - 1]) {
                    at -= 1;
                }
                (range, id_of.get(at).copied().unwrap_or(ids.len() - 1))
            })
            .collect();
        Ok(Some((ids, words)))
    }

    /// The text half of the model: what the waveform is made from and how long each id lasts.
    fn encode(&self, ids: &[i32], rate: f32) -> Result<Encoded> {
        let at = self.model.input_ids();
        let count = ids.len();
        let inference = &self.config.inference;
        let scales = [inference.noise_scale, inference.length_scale / rate, inference.noise_w];
        let inputs = [
            (at[0], Value::from(Tensor::from_data(&[1, count], ids.to_vec()))),
            (at[1], Value::from(Tensor::from_data(&[1], vec![i32::try_from(count)?]))),
            (at[2], Value::from(Tensor::from_data(&[3], scales.to_vec()))),
        ];
        let inputs = inputs.iter().map(|(id, value)| (*id, ValueOrView::from(value.as_view()))).collect();
        let mut out = self.model.run(inputs, &[self.latent, self.durations], Some(options(&self.pool)))?.into_iter();
        let latent: Tensor<f32> = out.next().context("no latent")?.try_into()?;
        let durations: Tensor<f32> = out.next().context("no durations")?.try_into()?;
        ensure!(latent.ndim() == 3 && durations.len() == count, "unexpected voice output");
        let mut starts = vec![0];
        let mut total = 0;
        for duration in durations.to_vec() {
            ensure!((0.0..=10_000.0).contains(&duration), "unexpected duration");
            total += duration as usize;
            starts.push(total);
        }
        ensure!(total == latent.size(2), "durations do not fit the sound");
        Ok(Encoded { channels: latent.size(1), latent: latent.to_vec(), starts })
    }

    /// Starts `sentence` and makes its first chunk.
    pub fn say(&mut self, sentence: &str, rate: f32) -> Result<Reply> {
        self.sentence = None;
        if let Some((ids, words)) = self.ids(sentence)? {
            let encoded = self.encode(&ids, rate)?;
            self.sentence = Some(Sentence { ids, words, encoded, rate, frame: 0, word: 0 });
        }
        self.next(rate)
    }

    /// The next chunk of the sentence.
    pub fn next(&mut self, rate: f32) -> Result<Reply> {
        let Some(mut sentence) = self.sentence.take() else {
            return Ok(Reply::Chunk { last: true, words: Vec::new(), samples: Vec::new() });
        };
        if rate.to_bits() != sentence.rate.to_bits() {
            let encoded = self.encode(&sentence.ids, rate)?;
            sentence.frame = sentence.encoded.carry(sentence.frame, &encoded);
            sentence.encoded = encoded;
            sentence.rate = rate;
        }
        let encoded = &sentence.encoded;
        let frames = encoded.frames();
        let start = sentence.frame.min(frames);
        let end = (start + if start == 0 { FIRST_CHUNK } else { CHUNK }).min(frames);
        let samples = if start < end { self.wave(encoded, start..end)? } else { Vec::new() };
        let per_frame = samples.len() / (end - start).max(1);
        let last = end == frames;
        let mut words = Vec::new();
        while let Some((range, id)) = sentence.words.get(sentence.word) {
            let frame = encoded.starts[(*id).min(encoded.starts.len() - 1)];
            if frame >= end && !last {
                break;
            }
            let at = (frame.saturating_sub(start) * per_frame).min(samples.len());
            words.push(Word { start: range.start as u32, end: range.end as u32, at: at as u32 });
            sentence.word += 1;
        }
        sentence.frame = end;
        if !last {
            self.sentence = Some(sentence);
        }
        Ok(Reply::Chunk { last, words, samples })
    }

    /// The waveform half of the model over `range` of the frames.
    fn wave(&self, encoded: &Encoded, range: Range<usize>) -> Result<Vec<i16>> {
        let frames = encoded.frames();
        let (from, to) = (range.start.saturating_sub(OVERLAP), (range.end + OVERLAP).min(frames));
        let mut piece = Vec::with_capacity(encoded.channels * (to - from));
        for channel in encoded.latent.chunks_exact(frames) {
            piece.extend_from_slice(&channel[from..to]);
        }
        let piece = Tensor::from_data(&[1, encoded.channels, to - from], piece);
        let output = self.model.output_ids()[0];
        let wave: Tensor<f32> = self
            .model
            .run(vec![(self.latent, piece.view().into())], &[output], Some(options(&self.pool)))?
            .into_iter()
            .next()
            .context("no sound")?
            .try_into()?;
        let wave = wave.to_vec();
        let per_frame = wave.len() / (to - from);
        ensure!(per_frame > 0 && wave.len() == per_frame * (to - from), "unexpected sound length");
        let part = &wave[(range.start - from) * per_frame..(range.end - from) * per_frame];
        Ok(part.iter().map(|&s| (s.clamp(-1.0, 1.0) * f32::from(i16::MAX)) as i16).collect())
    }
}
