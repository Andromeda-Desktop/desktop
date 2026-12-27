//! `andromeda-speech [--trust-binary <path>]... [--engine <program>] [--idle-exit <seconds>]` serves
//! `org.andromeda.Speech1`, started by D-Bus activation. `andromeda-speech child voice|listen <folder>` and `child
//! plain <language>` are its own sandboxed child.

use andromeda_speech::models::Kind;
use andromeda_speech::service::{self, Config};
use anyhow::{Context, Result, bail};
use std::path::PathBuf;
use std::time::Duration;

const IDLE_EXIT: Duration = Duration::from_secs(60);

fn main() -> Result<()> {
    let mut args = std::env::args_os().skip(1).peekable();
    if args.next_if(|arg| arg == "child").is_some() {
        let kind = match args.next().context("a kind of model")?.to_str() {
            Some("voice") => Kind::Voice,
            Some("listen") => Kind::Listen,
            Some("plain") => {
                let language = args.next().context("a language")?;
                return andromeda_speech::child::run_plain(language.to_str().context("a language")?);
            }
            _ => bail!("a model is for \"voice\" or \"listen\""),
        };
        let folder = PathBuf::from(args.next().context("the model's folder")?);
        return andromeda_speech::child::run(kind, &folder);
    }
    // The child is this binary, which stays reachable when an update replaces the file.
    let mut config = Config { program: vec!["/proc/self/exe".into()], trusted: Vec::new(), idle_exit: IDLE_EXIT };
    while let Some(flag) = args.next() {
        let value = args.next().with_context(|| format!("{} needs a value", flag.display()))?;
        match flag.to_str() {
            Some("--trust-binary") => config.trusted.push(value.into()),
            // Tests stand a child in for the models.
            Some("--engine") => config.program = vec![value],
            Some("--idle-exit") => {
                config.idle_exit = Duration::from_secs(value.to_str().context("seconds")?.parse()?);
            }
            _ => bail!("unknown option {}", flag.display()),
        }
    }
    andromeda_rt::init_log();
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| service::serve(config, shutdown))
}
