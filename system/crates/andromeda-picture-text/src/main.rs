//! `andromeda-picture-text [--trust-binary <path>]... [--engine <program>] [--idle-exit <seconds>] [--limit
//! <seconds>]` serves `org.andromeda.PictureText1`, started by D-Bus activation. `andromeda-picture-text child
//! <shipped folder> <downloads folder>` is its own sandboxed child.

use andromeda_picture_text::service::{self, Config};
use anyhow::{Context, Result, bail};
use std::ffi::OsString;
use std::path::PathBuf;
use std::time::Duration;

const IDLE_EXIT: Duration = Duration::from_secs(60);
const LIMIT: Duration = Duration::from_secs(20);

fn seconds(value: &OsString) -> Result<Duration> {
    Ok(Duration::from_secs(value.to_str().context("seconds")?.parse()?))
}

fn main() -> Result<()> {
    let mut args = std::env::args_os().skip(1).peekable();
    if args.next_if(|arg| arg == "child").is_some() {
        let shipped = PathBuf::from(args.next().context("the shipped folder")?);
        let data = PathBuf::from(args.next().context("the downloads folder")?);
        andromeda_rt::init_log();
        return andromeda_picture_text::child::run(&shipped, &data);
    }
    // The child is this binary, which stays reachable when an update replaces the file.
    let mut config =
        Config { program: vec!["/proc/self/exe".into()], trusted: Vec::new(), idle_exit: IDLE_EXIT, limit: LIMIT };
    while let Some(flag) = args.next() {
        let value = args.next().with_context(|| format!("{} needs a value", flag.display()))?;
        match flag.to_str() {
            Some("--trust-binary") => config.trusted.push(value.into()),
            // Tests stand a child in for the models.
            Some("--engine") => config.program = vec![value],
            Some("--idle-exit") => config.idle_exit = seconds(&value)?,
            Some("--limit") => config.limit = seconds(&value)?,
            _ => bail!("unknown option {}", flag.display()),
        }
    }
    andromeda_rt::init_log();
    andromeda_rt::run(andromeda_rt::BLOCKING_THREADS, |shutdown| service::serve(config, shutdown))
}
