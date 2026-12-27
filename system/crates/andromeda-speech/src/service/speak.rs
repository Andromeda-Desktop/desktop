//! Reads one text aloud: makes a sentence's sound chunk by chunk, a little ahead of the player, and tells the caller
//! which sentence and word are heard.

use super::audio::{self, Player};
use super::engine::Engine;
use super::timeline::{Mark, Timeline, skip_target};
use super::{Control, Reason, Shared};
use crate::models::Model;
use crate::proto::{Reply, Request};
use crate::text;
use anyhow::{Context, Result, bail};
use std::collections::VecDeque;
use std::ops::Range;
use std::sync::Arc;
use tokio::sync::{mpsc, oneshot};

/// What a player takes at once: 20 ms.
const PIECES_PER_SECOND: u32 = 50;

pub struct Job {
    pub id: u32,
    pub client: super::Client,
    pub text: String,
    pub rate: f32,
    pub voice: Model,
    /// The language a voice that knows more than one reads it in.
    pub language: String,
}

/// What is read and by whom.
struct Reading {
    job: Job,
    sentences: Vec<Range<usize>>,
    engine: Engine,
    line: Timeline,
    player: Option<Player>,
    /// All of the sound is in the player, which plays it out.
    draining: bool,
    paused: bool,
    /// The sentence whose sound is made now, and whether its first chunk was asked for.
    making: usize,
    started: bool,
    /// A sentence that was already announced by the skip that went to it.
    announced: Option<usize>,
    reply: Option<oneshot::Receiver<Result<Reply>>>,
}

/// What the caller tells the reading, in its order.
struct Orders {
    from: mpsc::UnboundedReceiver<Control>,
    /// Came while the voice loaded.
    early: VecDeque<Control>,
}

impl Orders {
    async fn next(&mut self) -> Option<Control> {
        match self.early.pop_front() {
            Some(control) => Some(control),
            None => self.from.recv().await,
        }
    }

    /// Returns when the reading ends before it began, with the reason; none when its caller is gone.
    async fn ended_early(&mut self) -> Option<Reason> {
        loop {
            match self.from.recv().await {
                None | Some(Control::Gone) => return None,
                Some(Control::End(reason)) => return Some(reason),
                Some(control) => self.early.push_back(control),
            }
        }
    }
}

enum Event {
    Control(Option<Control>),
    Chunk(Result<Reply>),
    Written(std::io::Result<usize>),
    Drained(Result<()>),
}

impl Reading {
    /// One second of sound in bytes.
    fn second(&self) -> u64 {
        u64::from(self.engine.rate) * 2
    }

    async fn tell(&self, mark: Mark) {
        match mark {
            Mark::Sentence(at) => {
                if let Some(range) = self.sentences.get(at) {
                    self.job.client.sentence(self.job.id, range).await;
                }
            }
            Mark::Word(at, word) => {
                if let Some(sentence) = self.sentences.get(at) {
                    let word = sentence.start + word.start..sentence.start + word.end;
                    self.job.client.word(self.job.id, &word).await;
                }
            }
        }
    }

    /// Asks for the next chunk when less than half a second waits to be played.
    fn ask(&mut self) {
        let enough = self.line.waiting() >= self.second() / 2;
        if self.reply.is_some() || enough {
            return;
        }
        let Some(sentence) = self.sentences.get(self.making) else { return };
        let rate = self.job.rate;
        let request = if self.started {
            Request::Next { rate }
        } else {
            Request::Say { rate, text: self.job.text[sentence.clone()].to_owned() }
        };
        self.reply = Some(self.engine.call(request));
    }

    fn take(&mut self, reply: Reply) -> Result<()> {
        let Reply::Chunk { last, words, samples } = reply else { bail!("not a chunk") };
        let at = self.making;
        let length = self.sentences.get(at).map_or(0, Range::len);
        let first = !self.started && self.announced.take() != Some(at);
        let marks = first.then_some((0, Mark::Sentence(at))).into_iter().chain(words.iter().filter_map(|word| {
            let range = word.start as usize..word.end as usize;
            (range.start <= range.end && range.end <= length && word.at as usize <= samples.len())
                .then_some((word.at as usize, Mark::Word(at, range)))
        }));
        self.line.add(&samples, marks);
        self.started = !last;
        self.making += usize::from(last);
        Ok(())
    }

    /// Goes `by` sentences on; false past the last one.
    async fn skip(&mut self, by: i32) -> bool {
        let in_the_middle = self.line.within_sentence() > self.second();
        let target = skip_target(self.line.heard(), by, in_the_middle);
        if target >= self.sentences.len() {
            return false;
        }
        (self.player, self.reply, self.draining) = (None, None, false);
        self.line.restart(target);
        (self.making, self.started, self.announced) = (target, false, Some(target));
        self.tell(Mark::Sentence(target)).await;
        true
    }

    /// The reason the reading ended; none when its caller is gone.
    async fn read(&mut self, orders: &mut Orders) -> Result<Option<Reason>> {
        let piece = (self.engine.rate / PIECES_PER_SECOND) as usize * 2;
        let mut sound = Vec::with_capacity(piece);
        loop {
            self.ask();
            let made = self.making >= self.sentences.len() && self.reply.is_none();
            if made && self.line.waiting() == 0 && !self.paused && !self.draining {
                match &mut self.player {
                    Some(player) => {
                        player.close();
                        self.draining = true;
                    }
                    None => return Ok(Some(self.done().await)),
                }
            }
            sound.clear();
            if !self.paused && !self.draining {
                sound.extend_from_slice(self.line.next(piece));
                if !sound.is_empty() && self.player.is_none() {
                    self.player = Some(Player::start(self.engine.rate)?);
                }
            }
            let event = tokio::select! {
                biased;
                control = orders.next() => Event::Control(control),
                reply = answer(&mut self.reply) => Event::Chunk(reply),
                event = play(&mut self.player, self.draining, &sound) => event,
            };
            match event {
                Event::Control(None | Some(Control::Gone)) => return Ok(None),
                Event::Control(Some(Control::End(reason))) => return Ok(Some(reason)),
                Event::Control(Some(Control::Pause)) => {
                    if !self.paused {
                        // The player is stopped, not starved: no sound device stays open through a pause.
                        self.paused = true;
                        (self.player, self.draining) = (None, false);
                        self.line.rewind();
                    }
                }
                Event::Control(Some(Control::Resume)) => self.paused = false,
                Event::Control(Some(Control::Rate(rate))) => self.job.rate = rate,
                Event::Control(Some(Control::Skip(by))) => {
                    if !self.skip(by).await {
                        return Ok(Some(Reason::Done));
                    }
                }
                Event::Chunk(reply) => {
                    self.reply = None;
                    self.take(reply?)?;
                }
                Event::Written(written) => {
                    for mark in self.line.advance(written.context("write to pw-cat")?) {
                        self.tell(mark).await;
                    }
                }
                Event::Drained(status) => {
                    status?;
                    return Ok(Some(self.done().await));
                }
            }
        }
    }

    /// All sound was heard, so every mark that was left is past.
    async fn done(&mut self) -> Reason {
        for mark in self.line.rest() {
            self.tell(mark).await;
        }
        Reason::Done
    }
}

async fn answer(reply: &mut Option<oneshot::Receiver<Result<Reply>>>) -> Result<Reply> {
    match reply {
        Some(reply) => reply.await.context("the voice ended")?,
        None => std::future::pending().await,
    }
}

/// What the player does next: take some of `sound`, or once it has all, play it out.
async fn play(player: &mut Option<Player>, draining: bool, sound: &[u8]) -> Event {
    match player {
        Some(player) if draining => Event::Drained(player.wait().await),
        Some(player) if !sound.is_empty() => Event::Written(player.write(sound).await),
        _ => std::future::pending().await,
    }
}

async fn reading(shared: &Arc<Shared>, job: Job, mut orders: Orders) -> Result<Option<Reason>> {
    let sentences = text::sentences(&job.text);
    if sentences.is_empty() {
        return Ok(Some(Reason::Done));
    }
    // A task of its own: the voice goes on loading for the next text when this one ends meanwhile.
    let (loader, voice, language) = (shared.clone(), job.voice.clone(), job.language.clone());
    let loading = tokio::spawn(async move { loader.voice(&voice, &language).await });
    let engine = tokio::select! {
        biased;
        reason = orders.ended_early() => return Ok(reason),
        engine = loading => engine??,
    };
    let line = Timeline::new(audio::play_lag(engine.rate));
    Reading {
        job,
        sentences,
        engine,
        line,
        player: None,
        draining: false,
        paused: false,
        making: 0,
        started: false,
        announced: None,
        reply: None,
    }
    .read(&mut orders)
    .await
}

pub async fn run(shared: Arc<Shared>, job: Job, control: mpsc::UnboundedReceiver<Control>) {
    let (id, client) = (job.id, job.client.clone());
    let reason =
        reading(&shared, job, Orders { from: control, early: VecDeque::new() }).await.unwrap_or_else(|error| {
            log::warn!("reading {id} failed: {error:#}");
            Some(Reason::Failed)
        });
    shared.speak_ended(id);
    if let Some(reason) = reason {
        client.ended(id, reason).await;
    }
}
