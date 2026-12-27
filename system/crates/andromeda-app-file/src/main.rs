//! `andromeda-app-file look [language...] < file`: two lines of JSON (`Look`), the first at once and the second when the
//! whole file is read, then the icon's bytes. `andromeda-app-file unpack < file`: the files of an `AppImage`
//! (unpack.rs). It reads files that anybody may have made, so it runs in a sandbox: no network, no home, no other
//! program, and an end when it takes too long.

use std::fs::File;
use std::io::{BufWriter, Write, stdin, stdout};
use std::os::fd::AsFd;

use andromeda_app_file::{look, unpack};
use anyhow::{Context, Result, bail};
use rustix::process::{Resource, Rlimit, setrlimit};

const CPU_SECONDS: u64 = 120;

fn main() -> Result<()> {
    let mut args = std::env::args().skip(1);
    let what = args.next().unwrap_or_default();
    let languages: Vec<String> = args.collect();
    let mut file = File::from(stdin().as_fd().try_clone_to_owned().context("stdin")?);
    setrlimit(Resource::Cpu, Rlimit { current: Some(CPU_SECONDS), maximum: Some(CPU_SECONDS) }).context("setrlimit")?;
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Document)?;

    let mut out = BufWriter::with_capacity(256 * 1024, stdout().lock());
    match what.as_str() {
        "look" => {
            let mut early = Ok(());
            let (found, icon) = look(&mut file, &languages, &mut |found| {
                early = line(&mut out, found);
            })?;
            early?;
            line(&mut out, &found)?;
            out.write_all(&icon)?;
            out.flush().context("stdout")
        }
        "unpack" => unpack::send(&mut file, &mut out),
        _ => bail!("usage: andromeda-app-file look [language...] | unpack, with the file as stdin"),
    }
}

fn line(out: &mut impl Write, look: &andromeda_app_file::Look) -> Result<()> {
    serde_json::to_writer(&mut *out, look)?;
    out.write_all(b"\n")?;
    out.flush().context("stdout")
}
