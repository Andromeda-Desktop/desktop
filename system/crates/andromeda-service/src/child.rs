//! A service's sandboxed child: the service's own binary as `<program> child <arguments>`, or a test's stand-in.

use anyhow::{Context, Result, bail};
use std::ffi::{OsStr, OsString};
use std::process::Stdio;
use tokio::process::{Child, ChildStdin, ChildStdout, Command};

/// Starts the child with pipes to it. It dies with its handle.
pub fn spawn(program: &[OsString], args: &[&OsStr]) -> Result<(Child, ChildStdin, ChildStdout)> {
    let (first, rest) = program.split_first().context("no child program")?;
    let mut child = Command::new(first)
        .args(rest)
        .arg("child")
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .context("start the child")?;
    let (Some(stdin), Some(stdout)) = (child.stdin.take(), child.stdout.take()) else { bail!("no pipes") };
    Ok((child, stdin, stdout))
}
