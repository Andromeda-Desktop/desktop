//! Hears one source: records it, sends the sound to the model's child and tells the caller the text and the loudness.
//! Nothing heard is kept, written to disk or logged.

use super::audio::{self, CAPTURE_RATE, Graph, Monitor, Source};
use super::engine::Engine;
use super::transcript::{Limit, Transcript};
use super::{Control, Reason, Shared};
use crate::models::{Kind, Model};
use crate::proto::{Reply, Request};
use anyhow::{Context, Result, bail};
use std::sync::Arc;
use std::time::{Duration, Instant};
use tokio::io::AsyncReadExt;
use tokio::sync::{mpsc, oneshot};

/// A tenth of a second of one channel: what goes to the model at once, at least and at most.
const PIECE: usize = CAPTURE_RATE as usize / 10;
const BATCH: usize = 10 * PIECE;
/// Sound that waits longer than this for a slow machine is dropped, oldest first.
const BACKLOG: usize = 50 * PIECE;
/// The computer's sound stops coming when nothing plays; this much silence lets the model finish its last words.
const TAIL: usize = 20 * PIECE;
/// The silence that ends the last words when the caller stops listening.
const FLUSH: usize = 10 * PIECE;
const TICK: Duration = Duration::from_millis(100);

pub struct Job {
    pub id: u32,
    pub client: super::Client,
    pub source: Source,
    pub model: Model,
    /// The watch of the graph, and the graph as it was when the call was made.
    pub monitor: Monitor,
    pub graph: Graph,
}

/// What the model was not yet given, as interleaved samples.
struct Sound {
    bytes: Vec<u8>,
    channels: u8,
}

impl Sound {
    fn frame(&self) -> usize {
        usize::from(self.channels) * 2
    }

    fn len(&self) -> usize {
        self.bytes.len() / self.frame()
    }

    fn silence(&mut self, samples: usize) {
        self.bytes.truncate(self.len() * self.frame());
        self.bytes.resize(self.bytes.len() + samples * self.frame(), 0);
    }

    fn take(&mut self, most: usize) -> Vec<i16> {
        let count = self.len().min(most) * self.frame();
        let samples = self.bytes[..count].as_chunks::<2>().0.iter().map(|&b| i16::from_le_bytes(b)).collect();
        self.bytes.drain(..count);
        samples
    }

    fn bound(&mut self) {
        let extra = self.len().saturating_sub(BACKLOG) * self.frame();
        self.bytes.drain(..extra);
    }
}

/// The caller's side: what was heard and not yet told.
struct Telling {
    id: u32,
    client: super::Client,
    transcript: Transcript,
    heard: Limit,
    level: f32,
    told_level: f32,
    levels: Limit,
}

impl Telling {
    fn take(&mut self, reply: Reply, samples: usize) -> Result<()> {
        let Reply::Heard { level, text } = reply else { bail!("not a hearing") };
        self.level = level.clamp(0.0, 1.0);
        self.transcript.hear(&text, samples);
        Ok(())
    }

    async fn tell(&mut self) {
        let now = Instant::now();
        if self.heard.open(now)
            && let Some((text, last)) = self.transcript.next()
        {
            self.heard.used(now);
            self.client.heard(self.id, &text, last).await;
        }
        if self.levels.open(now) && self.level.to_bits() != self.told_level.to_bits() {
            self.levels.used(now);
            self.told_level = self.level;
            self.client.level(self.id, self.level).await;
        }
    }

    /// Tells all of the text that is left, at the usual pace.
    async fn finish(&mut self) {
        self.transcript.finish();
        while let Some((text, last)) = self.transcript.next() {
            tokio::time::sleep(TICK).await;
            self.client.heard(self.id, &text, last).await;
        }
    }
}

/// A request to the model and the number of samples it holds.
type Sent = (oneshot::Receiver<Result<Reply>>, usize);

async fn answer(pending: &mut Option<Sent>) -> (Result<Reply>, usize) {
    match pending {
        Some((reply, samples)) => (reply.await.context("the listening model ended").and_then(|reply| reply), *samples),
        None => std::future::pending().await,
    }
}

fn send(engine: &Engine, id: u32, sound: &mut Sound, most: usize) -> Sent {
    let samples = sound.take(most);
    let count = samples.len() / usize::from(sound.channels);
    (engine.call(Request::Hear { id, channels: sound.channels, samples }), count)
}

/// The last words: what was recorded and a second of silence, which the model needs to finish.
async fn flush(engine: &Engine, telling: &mut Telling, sound: &mut Sound, pending: &mut Option<Sent>) -> Result<()> {
    if pending.is_some() {
        let (reply, samples) = answer(pending).await;
        *pending = None;
        telling.take(reply?, samples)?;
    }
    sound.silence(FLUSH);
    let (reply, samples) = answer(&mut Some(send(engine, telling.id, sound, usize::MAX))).await;
    telling.take(reply?, samples)
}

/// The reason the listening ended; none when its caller is gone.
async fn hearing(
    shared: &Shared,
    job: Job,
    telling: &mut Telling,
    control: &mut mpsc::UnboundedReceiver<Control>,
) -> Result<Option<Reason>> {
    let Job { id, source, model, mut monitor, mut graph, .. } = job;
    let name = format!("andromeda-speech-hear-{}-{id}", std::process::id());
    // Recording starts while the model loads, so what is said meanwhile is heard.
    let (mut recorder, mut input) = audio::record(source, &name)?;
    let loading = shared.engine(Kind::Listen, &model);
    tokio::pin!(loading);
    let mut engine = None;
    let mut pending = None;
    let mut sound = Sound { bytes: Vec::new(), channels: source.channels() };
    let mut piece = vec![0; 1 << 14];
    let mut last_sound = Instant::now();
    let mut silence = 0;
    let mut tick = tokio::time::interval(TICK);
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    let reason = loop {
        if let Some(engine) = &engine
            && pending.is_none()
            && sound.len() >= PIECE
        {
            pending = Some(send(engine, id, &mut sound, BATCH));
        }
        tokio::select! {
            biased;
            control = control.recv() => match control {
                None | Some(Control::Gone) => break None,
                Some(Control::End(reason)) => break Some(reason),
                Some(Control::Pause | Control::Resume | Control::Skip(_) | Control::Rate(_)) => {}
            },
            loaded = &mut loading, if engine.is_none() => engine = Some(loaded?),
            (reply, samples) = answer(&mut pending) => {
                pending = None;
                telling.take(reply?, samples)?;
            }
            read = input.read(&mut piece) => {
                let count = read.context("read from pw-cat")?;
                if count == 0 {
                    let status = recorder.wait().await?;
                    if !graph.has_source(source) {
                        break Some(Reason::NoSource);
                    }
                    bail!("pw-cat stopped recording: {status}");
                }
                sound.bytes.extend_from_slice(&piece[..count]);
                sound.bound();
                last_sound = Instant::now();
                silence = 0;
            }
            objects = monitor.next() => {
                graph.apply(&objects?);
                if !graph.has_source(source) {
                    break Some(Reason::NoSource);
                }
                if source == Source::Computer {
                    for (from, to) in graph.missing_links(&name) {
                        audio::link(from, to).await;
                    }
                }
            }
            _ = tick.tick() => {
                // Nothing plays: the computer gives no sound at all, not even silence.
                if source == Source::Computer && silence < TAIL && last_sound.elapsed() > 2 * TICK {
                    sound.silence(PIECE);
                    silence += PIECE;
                }
            }
        }
        telling.tell().await;
    };
    drop(recorder);
    let engine = match engine {
        Some(engine) => Some(engine),
        // Stopped before the model was there: it still gets what was said.
        None if reason == Some(Reason::Stopped) => Some(loading.await?),
        None => None,
    };
    if let Some(engine) = engine {
        if reason == Some(Reason::Stopped) {
            flush(&engine, telling, &mut sound, &mut pending).await?;
        }
        drop(engine.call(Request::Forget { id }));
    }
    if reason.is_some() {
        telling.finish().await;
    }
    Ok(reason)
}

pub async fn run(shared: Arc<Shared>, job: Job, mut control: mpsc::UnboundedReceiver<Control>) {
    let (id, client) = (job.id, job.client.clone());
    let mut telling = Telling {
        id,
        client: client.clone(),
        transcript: Transcript::default(),
        heard: Limit::default(),
        level: 0.0,
        told_level: 0.0,
        levels: Limit::default(),
    };
    let reason = hearing(&shared, job, &mut telling, &mut control).await.unwrap_or_else(|error| {
        log::warn!("listening {id} failed: {error:#}");
        Some(Reason::Failed)
    });
    shared.listen_ended(id);
    if let Some(reason) = reason {
        client.ended(id, reason).await;
    }
}
