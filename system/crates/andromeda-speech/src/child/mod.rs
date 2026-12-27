//! `andromeda-speech child voice|listen <model folder>`: the part that reads a model, words to say or audio, and
//! `child plain <language>`, which says words without one. It runs sandboxed, without network, home or bus, and talks to the service over stdin and stdout.

mod align;
mod espeak;
mod fbank;
mod listen;
mod plain;
mod voice;

use crate::models::Kind;
use crate::proto::{self, Reply, Request};
use anyhow::{Context, Result, bail};
use std::path::Path;

fn confine(dir: &Path) -> Result<()> {
    andromeda_sandbox::enter_reading(andromeda_sandbox::Profile::Model, &[dir])?;
    Ok(())
}

/// Sends `Ready`, then one reply for each request until the service closes the pipe.
fn serve(rate: u32, mut answer: impl FnMut(Request) -> Result<Reply>) -> Result<()> {
    let mut input = std::io::stdin().lock();
    let mut output = std::io::stdout().lock();
    let mut send = |reply: Reply| proto::write_frame(&mut output, &reply.encode());
    send(Reply::Ready { rate })?;
    while let Some(body) = proto::read_frame(&mut input)? {
        send(answer(Request::decode(&body)?)?)?;
    }
    Ok(())
}

/// The speech of `espeak-ng` itself, in `language`.
pub fn run_plain(language: &str) -> Result<()> {
    let espeak = espeak::Espeak::load(language)?;
    andromeda_sandbox::enter_reading(andromeda_sandbox::Profile::Model, &[])?;
    let rate = espeak.rate;
    let mut voice = plain::Voice::new(espeak);
    serve(rate, |request| match request {
        Request::Say { rate, text } => voice.say(text, speed(rate)?),
        Request::Next { rate } => voice.next(speed(rate)?),
        Request::Hear { .. } | Request::Forget { .. } => bail!("not a request for a voice"),
    })
}

pub fn run(kind: Kind, dir: &Path) -> Result<()> {
    let dir = dir.canonicalize().with_context(|| format!("model folder {}", dir.display()))?;
    match kind {
        Kind::Voice => {
            // The library and its data open before the sandbox; the model is parsed inside it.
            let config = voice::Config::read(&dir)?;
            let espeak = espeak::Espeak::load(&config.espeak.voice)?;
            confine(&dir)?;
            let mut voice = voice::Voice::new(&dir, config, espeak)?;
            let rate = voice.sample_rate();
            serve(rate, |request| match request {
                Request::Say { rate, text } => voice.say(&text, speed(rate)?),
                Request::Next { rate } => voice.next(speed(rate)?),
                Request::Hear { .. } | Request::Forget { .. } => bail!("not a request for a voice"),
            })
        }
        Kind::Listen => {
            confine(&dir)?;
            let mut listener = listen::Listener::new(&dir)?;
            serve(16_000, |request| match request {
                Request::Hear { id, channels, samples } => listener.hear(id, channels, &samples),
                Request::Forget { id } => {
                    listener.forget(id);
                    Ok(Reply::Done)
                }
                Request::Say { .. } | Request::Next { .. } => bail!("not a request for listening"),
            })
        }
    }
}

fn speed(rate: f32) -> Result<f32> {
    anyhow::ensure!((0.25..=4.0).contains(&rate), "bad rate");
    Ok(rate)
}
