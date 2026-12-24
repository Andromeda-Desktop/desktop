//! The sandboxed child of one model, seen from the service: requests go in one at a time, each gets its reply.

use crate::models::Kind;
use crate::proto::{LARGEST_FRAME, Reply, Request};
use anyhow::{Context, Result, anyhow, bail, ensure};
use std::ffi::OsString;
use std::path::Path;
use std::process::Stdio;
use std::time::Duration;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::process::{Child, ChildStdin, ChildStdout, Command};
use tokio::sync::{mpsc, oneshot};

/// A child that answers nothing for this long hangs: on a model that loops, or on a machine that cannot run it.
const REPLY_WAIT: Duration = Duration::from_secs(30);

type Call = (Request, oneshot::Sender<Result<Reply>>);

/// A handle of a running child. The child ends with its last handle.
#[derive(Clone)]
pub struct Engine {
    calls: mpsc::UnboundedSender<Call>,
    /// The sample rate of the child's sound.
    pub rate: u32,
}

/// The same child, without keeping it running.
pub struct WeakEngine {
    calls: mpsc::WeakUnboundedSender<Call>,
    rate: u32,
}

impl WeakEngine {
    pub fn upgrade(&self) -> Option<Engine> {
        let engine = Engine { calls: self.calls.upgrade()?, rate: self.rate };
        engine.alive().then_some(engine)
    }
}

struct Pipes {
    stdin: ChildStdin,
    stdout: ChildStdout,
}

impl Pipes {
    async fn reply(&mut self) -> Result<Reply> {
        let length = self.stdout.read_u32_le().await.context("the speech child ended")? as usize;
        ensure!(length <= LARGEST_FRAME, "frame of {length} bytes from the speech child");
        let mut body = vec![0; length];
        self.stdout.read_exact(&mut body).await?;
        Reply::decode(&body)
    }

    async fn call(&mut self, request: &Request) -> Result<Reply> {
        let body = request.encode();
        self.stdin.write_u32_le(u32::try_from(body.len())?).await?;
        self.stdin.write_all(&body).await?;
        self.stdin.flush().await?;
        self.reply().await
    }
}

/// Owns the child, and ends it with the last handle or the first failure.
async fn run(mut child: Child, mut pipes: Pipes, mut calls: mpsc::UnboundedReceiver<Call>) {
    while let Some((request, answer)) = calls.recv().await {
        let reply = tokio::time::timeout(REPLY_WAIT, pipes.call(&request))
            .await
            .unwrap_or_else(|_| Err(anyhow!("the speech child hangs")));
        let broken = reply.is_err();
        // A caller that gave the request up takes no answer.
        let _ = answer.send(reply);
        if broken {
            break;
        }
    }
    // Waited for, so no child that ended stays behind unreaped.
    if let Err(error) = child.kill().await {
        log::warn!("end the speech child: {error}");
    }
}

impl Engine {
    /// Starts `program child <kind> <folder>` and waits until its model is loaded.
    pub async fn start(program: &[OsString], kind: Kind, folder: &Path) -> Result<Self> {
        let (first, rest) = program.split_first().context("no speech child program")?;
        let mut child = Command::new(first)
            .args(rest)
            .args(["child", kind.name()])
            .arg(folder)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .kill_on_drop(true)
            .spawn()
            .context("start the speech child")?;
        let (Some(stdin), Some(stdout)) = (child.stdin.take(), child.stdout.take()) else { bail!("no pipes") };
        let mut pipes = Pipes { stdin, stdout };
        let Reply::Ready { rate } = tokio::time::timeout(REPLY_WAIT, pipes.reply()).await?? else {
            bail!("the speech child did not say it is ready")
        };
        ensure!((8_000..=48_000).contains(&rate), "unsupported sample rate {rate}");
        let (calls, receiver) = mpsc::unbounded_channel();
        tokio::spawn(run(child, pipes, receiver));
        Ok(Self { calls, rate })
    }

    /// Sends `request`. The answer comes through the receiver, which may be polled and dropped at any time.
    pub fn call(&self, request: Request) -> oneshot::Receiver<Result<Reply>> {
        let (answer, receiver) = oneshot::channel();
        // A child that is gone drops the sender, which the receiver reports.
        let _ = self.calls.send((request, answer));
        receiver
    }

    pub fn alive(&self) -> bool {
        !self.calls.is_closed()
    }

    pub fn downgrade(&self) -> WeakEngine {
        WeakEngine { calls: self.calls.downgrade(), rate: self.rate }
    }
}
