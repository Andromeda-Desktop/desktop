//! The sandboxed child, seen from the service: requests go in, replies come back in any order as events.

use crate::proto::{Reply, Request};
use andromeda_service::{child, frame};
use anyhow::{Context, Result, ensure};
use std::ffi::OsString;
use std::path::Path;
use std::time::Duration;
use tokio::process::{Child, ChildStdin, ChildStdout};
use tokio::sync::{mpsc, oneshot};

/// A child that does not say it is ready for this long cannot run here.
const READY_WAIT: Duration = Duration::from_secs(30);

/// What the child said, or that it is gone; `of` tells which child.
pub struct Event {
    pub of: u64,
    pub reply: Option<Reply>,
}

/// A frame to write, and who waits for it to be written.
type Frame = (Vec<u8>, Option<oneshot::Sender<()>>);

/// A running child. Dropped, it is killed.
pub struct Engine {
    frames: mpsc::UnboundedSender<Frame>,
    _end: oneshot::Sender<()>,
}

/// Sends a job's frames to the child without holding the service.
#[derive(Clone)]
pub struct Feed(mpsc::UnboundedSender<Frame>);

impl Feed {
    /// Returns once the frame is in the pipe, so large frames do not pile up; an error: the child is gone.
    pub async fn send(&self, request: &Request) -> Result<()> {
        let (written, wait) = oneshot::channel();
        self.0.send((request.encode(), Some(written))).ok().context("the child is gone")?;
        wait.await.context("the child is gone")
    }
}

async fn write(mut stdin: ChildStdin, mut frames: mpsc::UnboundedReceiver<Frame>) {
    while let Some((body, written)) = frames.recv().await {
        if let Err(error) = frame::send(&mut stdin, &body).await {
            // The reader sees the child end and reports it.
            log::warn!("write to the child: {error:#}");
            return;
        }
        if let Some(written) = written {
            // Nobody waits any more when the job was given up.
            let _ = written.send(());
        }
    }
}

async fn replies(stdout: &mut ChildStdout, of: u64, events: &mpsc::UnboundedSender<Event>) -> Result<()> {
    let ready = tokio::time::timeout(READY_WAIT, frame::receive(stdout)).await??;
    ensure!(Reply::decode(&ready)? == Reply::Ready, "the child did not say it is ready");
    loop {
        let reply = Reply::decode(&frame::receive(stdout).await?)?;
        if events.send(Event { of, reply: Some(reply) }).is_err() {
            return Ok(());
        }
    }
}

/// Owns the child until it breaks or its handle is dropped.
async fn run(
    mut child: Child,
    mut stdout: ChildStdout,
    of: u64,
    events: mpsc::UnboundedSender<Event>,
    end: oneshot::Receiver<()>,
) {
    tokio::select! {
        result = replies(&mut stdout, of, &events) => {
            if let Err(error) = result {
                log::warn!("the child: {error:#}");
            }
            // The service is gone when nobody takes this.
            let _ = events.send(Event { of, reply: None });
        }
        _ = end => {}
    }
    // Waited for, so no child that ended stays behind unreaped.
    if let Err(error) = child.kill().await {
        log::warn!("end the child: {error}");
    }
}

impl Engine {
    /// Starts `program child <shipped> <data>`. What it says comes as events tagged `of`.
    pub fn start(
        program: &[OsString],
        shipped: &Path,
        data: &Path,
        of: u64,
        events: mpsc::UnboundedSender<Event>,
    ) -> Result<Self> {
        let (child, stdin, stdout) = child::spawn(program, &[shipped.as_os_str(), data.as_os_str()])?;
        let (frames, receiver) = mpsc::unbounded_channel();
        let (end, ended) = oneshot::channel();
        tokio::spawn(write(stdin, receiver));
        tokio::spawn(run(child, stdout, of, events, ended));
        Ok(Self { frames, _end: end })
    }

    /// A request that reaches a child that is gone is dropped; its event tells.
    pub fn send(&self, request: &Request) {
        let _ = self.frames.send((request.encode(), None));
    }

    pub fn feed(&self) -> Feed {
        Feed(self.frames.clone())
    }
}
