use std::sync::atomic::AtomicBool;
use std::time::{SystemTime, UNIX_EPOCH};

use andromeda_update::rpm::{OUR_REPO, dnf::Session, percent};
use anyhow::{Context, Result};
use tokio::runtime::Handle;

use super::{Action, Commit, Gate, Progress, Scope, cancelled};
use crate::apps::Stop;

pub const HISTORY: &str = "dnf5 history info last";

pub(super) fn run(
    action: Action<'_>,
    dry_run: bool,
    stop: Option<&AtomicBool>,
    approve: &mut Gate<'_>,
    commit: &mut Commit<'_>,
    progress: &mut Progress<'_>,
) -> Result<bool> {
    let runtime = Handle::current();
    let (session, plan) = runtime
        .block_on(async {
            let session = Session::open(!matches!(action, Action::Remove(_)), !dry_run).await?;
            if !matches!(action, Action::Remove(_)) {
                let repos = session.check_repositories().await?;
                if matches!(action, Action::Upgrade(Scope::Andromeda)) && !repos.iter().any(|id| id == OUR_REPO) {
                    return Err(Stop::error("gone", "the Andromeda RPM repository is not enabled"));
                }
            }
            match action {
                Action::Upgrade(scope) => {
                    session.queue("upgrade", &[], (scope == Scope::Andromeda).then_some(OUR_REPO)).await?;
                }
                Action::Install(package) => session.queue("install", &[package.to_owned()], None).await?,
                Action::Local(file) => {
                    session.queue("install", &[file.to_str().context("invalid RPM path")?.to_owned()], None).await?;
                }
                Action::Remove(package) => session.queue("remove", &[package.to_owned()], None).await?,
            }
            let erasing = matches!(action, Action::Upgrade(Scope::All) | Action::Local(_));
            let plan = session.resolve(erasing).await?;
            Ok::<_, anyhow::Error>((session, plan))
        })
        .map_err(classify)?;
    if !approve(&plan)? {
        return Ok(false);
    }
    cancelled(stop)?;
    let mut report =
        |stage: &str, name: &str, done: u64, total: u64| progress(stage, percent(done, total), name, plan.bytes);
    if !plan.incoming.is_empty() {
        runtime.block_on(session.transaction(None, stop, &mut report)).map_err(classify)?;
    }
    cancelled(stop)?;
    let since = commit(&plan)?;
    runtime.block_on(session.transaction(Some(&marker(since)?), None, &mut report)).map_err(classify)?;
    Ok(true)
}

fn marker(since: SystemTime) -> Result<String> {
    Ok(format!("Andromeda Software Update {}", since.duration_since(UNIX_EPOCH)?.as_nanos()))
}

pub(super) fn completed(since: SystemTime) -> Result<bool> {
    let seconds = i64::try_from(since.duration_since(UNIX_EPOCH)?.as_secs())?;
    Handle::current().block_on(async {
        let session = Session::open(false, false).await?;
        session.completed(seconds.saturating_sub(1), &marker(since)?).await
    })
}

fn classify(error: anyhow::Error) -> anyhow::Error {
    if crate::apps::reason_of(&error) != "other" {
        return error;
    }
    let message = format!("{error:#}");
    let reason = match message.to_ascii_lowercase().as_str() {
        "cancelled" => "cancelled",
        msg if msg.contains("lock") && (msg.contains("transaction") || msg.contains("system repo")) => "busy",
        msg if msg.contains("signature") || msg.contains("gpg") || msg.contains("pgp") => "signature",
        msg if msg.contains("no space left") => "space",
        msg if msg.contains("download failed") || msg.contains("could not resolve host") => "network",
        _ => "other",
    };
    Stop::error(reason, message)
}

pub(super) fn rejected_before_commit(error: &anyhow::Error) -> bool {
    let text = error.to_string();
    [
        "Cannot acquire transaction lock (another transaction is running).",
        "Failed to acquire system repo lock for writing",
        "Transaction failed: Failed to obtain rpm transaction lock.",
        "Transaction failed: Signature verification failed.",
    ]
    .iter()
    .any(|reason| text.contains(reason))
}

#[cfg(test)]
#[test]
fn a_native_transaction_lock_reports_busy() {
    let reply = include_str!("../fixtures/dnf-locked.txt").trim();
    let error = classify(anyhow::anyhow!("{reply}"));
    assert_eq!(crate::apps::reason_of(&error), "busy");
    assert!(rejected_before_commit(&error));
    assert!(!rejected_before_commit(&anyhow::anyhow!("the client was disconnected")));
}
