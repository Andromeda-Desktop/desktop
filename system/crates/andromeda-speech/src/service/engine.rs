//! The sandboxed child of one model, seen from the service: requests go in one at a time, each gets its reply.

use crate::models::Kind;
use crate::proto::{Reply, Request};
use andromeda_service::{child, frame};
use anyhow::{Result, anyhow, bail, ensure};
use std::ffi::{OsStr, OsString};
use std::path::Path;
use std::time::Duration;
use tokio::process::{Child, ChildStdin, ChildStdout};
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
        Reply::decode(&frame::receive(&mut self.stdout).await?)
    }

    async fn call(&mut self, request: &Request) -> Result<Reply> {
        frame::send(&mut self.stdin, &request.encode()).await?;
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
        Self::run(program, &[kind.name().as_ref(), folder.as_os_str()]).await
    }

    /// Starts `program child plain <language>`, which has no model.
    pub async fn plain(program: &[OsString], language: &str) -> Result<Self> {
        Self::run(program, &["plain".as_ref(), language.as_ref()]).await
    }

    async fn run(program: &[OsString], args: &[&OsStr]) -> Result<Self> {
        let (child, stdin, stdout) = child::spawn(program, args)?;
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
