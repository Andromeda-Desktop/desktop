use std::ffi::OsString;
use std::fs::{self, File};
use std::io::{self, BufReader, Read, Write};
use std::path::Path;
use std::process::{Child, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use andromeda_update::rpm::{OUR_REPO, Plan, zypper};
use anyhow::{Context, Result, ensure};
use rustix::pty::{OpenptFlags, ioctl_tiocgptpeer, openpt, unlockpt};

use super::{Action, Commit, Gate, Progress, Scope, cancelled};
use crate::apps::Stop;

pub const HISTORY: &str = "/var/log/zypp/history and snapper list";
const CACHE: &str = "/var/cache/andromeda-update/zypp";
const CONTINUE: u32 = 0;

struct Transcript<'a> {
    output: File,
    child: &'a mut Child,
    interrupt: Option<(File, &'a AtomicBool)>,
    started: bool,
}

impl Read for Transcript<'_> {
    fn read(&mut self, bytes: &mut [u8]) -> io::Result<usize> {
        loop {
            if self.started
                && self.interrupt.as_ref().is_some_and(|(_, stop)| stop.load(Ordering::SeqCst))
                && let Some((mut tty, _)) = self.interrupt.take()
            {
                tty.write_all(b"\x03")?;
            }
            let n = self.output.read(bytes)?;
            self.started |= n != 0;
            if n != 0 || self.child.try_wait()?.is_some() {
                return if n == 0 { self.output.read(bytes) } else { Ok(n) };
            }
            std::thread::sleep(Duration::from_millis(30));
        }
    }
}

struct Run {
    summary: bool,
    approved: bool,
}

enum Decision {
    Waiting,
    Declined,
    Approved,
    Refused(anyhow::Error),
}

fn invoke(
    cmd: &Command,
    installing: bool,
    stop: Option<&AtomicBool>,
    mut confirmation: impl FnMut(&Plan) -> Result<bool>,
    progress: &mut Progress<'_>,
) -> Result<Run> {
    let master = openpt(OpenptFlags::RDWR | OpenptFlags::NOCTTY | OpenptFlags::CLOEXEC)?;
    unlockpt(&master)?;
    let slave = ioctl_tiocgptpeer(&master, OpenptFlags::RDWR | OpenptFlags::NOCTTY | OpenptFlags::CLOEXEC)?;
    let mut input = File::from(master);
    let output = tempfile::NamedTempFile::new_in("/run")?;
    let mut child = Command::new("/usr/bin/systemd-run")
        .args([
            "--scope",
            "--quiet",
            "--",
            "/usr/bin/setsid",
            "--ctty",
            "--wait",
            "/bin/sh",
            "-c",
            "trap '' HUP; exec \"$@\"",
            "sh",
        ])
        .arg(cmd.get_program())
        .args(cmd.get_args())
        .env("LC_ALL", "C")
        .stdin(Stdio::from(slave))
        .stdout(output.reopen()?)
        .stderr(Stdio::inherit())
        .spawn()
        .context("start zypper in a system scope")?;
    let mut plan = None;
    let mut decision = Decision::Waiting;
    let mut diagnostic = String::new();
    let interrupt = stop.map(|stop| input.try_clone().map(|tty| (tty, stop))).transpose()?;
    let transcript = Transcript { output: output.reopen()?, child: &mut child, interrupt, started: false };
    let parsed = zypper::read(BufReader::new(transcript), |event| {
        match event {
            zypper::Output::Summary(summary) => {
                ensure!(matches!(decision, Decision::Waiting), "zypper emitted a second package plan");
                plan = Some(summary);
            }
            zypper::Output::Prompt(CONTINUE) if installing && matches!(decision, Decision::Waiting) => {
                let allowed =
                    plan.as_ref().context("zypper asked to commit without a package plan").and_then(&mut confirmation);
                decision = match allowed {
                    Ok(true) => {
                        input.write_all(b"y\n")?;
                        Decision::Approved
                    }
                    Ok(false) => {
                        input.write_all(b"n\n")?;
                        Decision::Declined
                    }
                    Err(e) => {
                        input.write_all(b"n\n")?;
                        Decision::Refused(e)
                    }
                };
            }
            zypper::Output::Prompt(id) => {
                input.write_all(b"\x04")?;
                if !matches!(decision, Decision::Refused(_)) {
                    decision = Decision::Refused(Stop::error(
                        zypper::prompt_reason(id),
                        format!("zypper requires input (prompt {id})"),
                    ));
                }
            }
            zypper::Output::Progress(stage, name, percent) => {
                progress(stage, percent, &name, plan.as_ref().map_or(0, |plan| plan.bytes));
            }
            zypper::Output::Diagnostic(message) => diagnostic = message,
        }
        Ok(())
    });
    drop(input);
    let status = child.wait()?;
    cancelled(stop)?;
    let approved = match decision {
        Decision::Refused(e) => return Err(e),
        Decision::Declined => false,
        Decision::Approved | Decision::Waiting => {
            checked_status(status, &diagnostic)?;
            matches!(decision, Decision::Approved)
        }
    };
    parsed?;
    if let Some(unconfirmed) = &plan
        && matches!(decision, Decision::Waiting)
        && installing
    {
        ensure!(
            unconfirmed.incoming.is_empty() && unconfirmed.removed.is_empty(),
            "zypper did not ask for confirmation"
        );
        confirmation(unconfirmed)?;
    }
    Ok(Run { summary: plan.is_some(), approved })
}

fn checked_status(status: ExitStatus, diagnostic: &str) -> Result<()> {
    if !matches!(status.code(), Some(0 | 102 | 103)) {
        return Err(Stop::error(zypper::reason(status.code()), format!("zypper failed ({status}): {diagnostic}")));
    }
    Ok(())
}
pub(super) fn run(
    action: Action<'_>,
    dry_run: bool,
    stop: Option<&AtomicBool>,
    approve: &mut Gate<'_>,
    commit: &mut Commit<'_>,
    progress: &mut Progress<'_>,
) -> Result<bool> {
    let cache = Path::new(CACHE);
    let definitions = tempfile::tempdir_in("/run")?;
    let repos = definitions.path().join("repos");
    let services = definitions.path().join("services");
    let remove = matches!(action, Action::Remove(_));
    if !remove {
        fs::create_dir_all(cache)?;
        zypper::copy_repositories(Path::new("/etc/zypp/repos.d"), &repos)?;
        fs::create_dir(&services)?;
    }
    let command = || {
        let mut command = zypper::command(cache);
        if remove {
            command.arg("--disable-repositories");
        } else {
            command.args(["--reposd-dir"]).arg(&repos).arg("--servicesd-dir").arg(&services);
        }
        command
    };
    if !dry_run && !remove {
        let mut refresh = command();
        refresh.args(["refresh", "--force"]);
        invoke(&refresh, false, stop, |_| Ok(false), progress)?;
    }
    let mut args: Vec<OsString> = match action {
        Action::Upgrade(Scope::All) => vec!["dup".into()],
        Action::Upgrade(Scope::Andromeda) => vec!["dup".into(), "--from".into(), OUR_REPO.into()],
        Action::Install(_) => vec!["install".into(), "--name".into()],
        Action::Local(_) => vec!["install".into(), "--oldpackage".into()],
        Action::Remove(_) => vec!["remove".into(), "--name".into()],
    };
    let tail = match action {
        Action::Install(name) | Action::Remove(name) => Some(OsString::from(name)),
        Action::Local(file) => Some(file.as_os_str().to_owned()),
        Action::Upgrade(_) => None,
    };
    let transaction = |args: &[OsString], option: Option<&str>| {
        let mut cmd = command();
        cmd.arg("--no-refresh").args(args).args(option);
        if let Some(tail) = &tail {
            cmd.arg("--").arg(tail);
        }
        cmd
    };
    if dry_run {
        let preview = invoke(&transaction(&args, Some("--dry-run")), true, None, approve, progress)?;
        ensure!(preview.summary, "zypper returned no package plan");
        return Ok(false);
    }
    if !remove {
        fs::create_dir_all(cache.join("packages"))?;
        File::create(cache.join("packages/.keep_packages"))?;
        let download = invoke(
            &transaction(&args, Some("--download-only")),
            true,
            stop,
            |plan| {
                cancelled(stop)?;
                approve(plan)
            },
            progress,
        )?;
        ensure!(download.summary, "zypper returned no package plan");
        if !download.approved {
            return Ok(false);
        }
        args.push("--download-in-advance".into());
    }
    let run = invoke(
        &transaction(&args, None),
        true,
        None,
        |plan| {
            if !approve(plan)? {
                return Ok(false);
            }
            cancelled(stop)?;
            commit(plan)?;
            Ok(true)
        },
        progress,
    )?;
    ensure!(run.summary || remove, "zypper returned no package plan");
    Ok(run.approved)
}
