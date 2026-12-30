use std::fs::File;
use std::io::Read;
use std::path::Path;
use std::process::{Command, ExitStatus};
use std::sync::atomic::AtomicBool;

use andromeda_packages::files::Record;
use andromeda_update::rpm::{self, Package};
use anyhow::{Context, Result, ensure};

use super::{Action, Begin, cancelled, check_removals, native, protected, removal_questions, targets};
use crate::apps::{Report, Stop, Wanted};

pub fn one(bytes: &[u8]) -> Result<Package> {
    let invalid = || Stop::error("broken", "not a single RPM package");
    let rows = rpm::query_rows(std::str::from_utf8(bytes).map_err(|_| invalid())?).map_err(|_| invalid())?;
    match rows.as_slice() {
        [(package, _)] if !matches!(package.arch.as_str(), "src" | "nosrc") => Ok(package.clone()),
        _ => Err(invalid()),
    }
}

pub fn install(
    mut source: File,
    wanted: &Wanted,
    state_dir: &Path,
    stop: &AtomicBool,
    report: &Report,
    before_commit: &mut Begin<'_>,
) -> Result<()> {
    cancelled(Some(stop))?;
    let stage = tempfile::tempdir_in(state_dir)?;
    let file = stage.path().join("app.rpm");
    let size = source.metadata()?.len();
    report(0, size);
    crate::incoming::take(&mut source, &wanted.sha256, &file)?;
    let mut magic = [0; 4];
    File::open(&file)?.read_exact(&mut magic)?;
    if magic != [0xed, 0xab, 0xee, 0xdb] {
        return Err(Stop::error("broken", "not an RPM package"));
    }
    let (status, message) = rpm::signature(&file)?;
    verified(status, &message)?;
    let out = Command::new("/usr/bin/rpm")
        .args(["-qp", "--nomanifest", "--queryformat", rpm::QUERY, "--"])
        .arg(&file)
        .output()
        .context("read signed RPM metadata")?;
    ensure!(out.status.success(), "cannot read signed RPM metadata");
    let package = one(&out.stdout)?;
    if package.name != wanted.named.package || package.evr != wanted.named.version {
        return Err(Stop::error("changed", "the authorized RPM name or version changed"));
    }
    let installed = rpm::installed()?;
    let protected = protected()?;
    let folder = state_dir.join("files");
    let old = Record::get(&folder, &package.name);
    let mut brought = old.as_ref().map_or_else(Vec::new, |record| record.brought.clone());
    let done = native::run(
        Action::Local(&file),
        false,
        Some(stop),
        &mut |plan| {
            check_removals(plan, &protected)?;
            let mut questions = removal_questions(plan);
            if plan.incoming.iter().any(|row| row.downgrade) {
                questions.push("downgrade".into());
            }
            if !crate::helper::consented(&questions, &wanted.accepted) {
                return Err(Stop::error("conflict", questions.join("\n")));
            }
            if plan.incoming.is_empty() && plan.removed.is_empty() {
                return Ok(false);
            }
            ensure!(
                plan.incoming.iter().any(|row| row.package == package),
                "the transaction plan does not contain the authorized RPM"
            );
            Ok(true)
        },
        &mut |plan| {
            brought.extend(plan.incoming.iter().filter_map(|row| {
                let name = &row.package.name;
                (name != &package.name && !installed.keys().any(|(here, _)| here == name)).then(|| name.clone())
            }));
            before_commit(&targets(plan))?.start_time()
        },
        &mut |_, percent, _, total| {
            let total = size.saturating_add(total);
            report(total.saturating_mul(percent as u64) / 100, total);
        },
    )?;
    if done {
        brought.sort_unstable();
        brought.dedup();
        Record {
            package: package.name,
            version: package.evr,
            brought,
            since: old.map_or_else(
                || i64::try_from(andromeda_rt::crash::now_secs()).unwrap_or(i64::MAX),
                |record| record.since,
            ),
            ..Record::default()
        }
        .save(&folder)
        .map_err(|e| Stop::error("half", format!("RPM installed, but its file record could not be saved: {e}")))?;
    }
    report(size, size);
    Ok(())
}

fn verified(status: ExitStatus, message: &str) -> Result<()> {
    if status.success() { Ok(()) } else { Err(Stop::error("signature", message.trim())) }
}

#[cfg(test)]
#[test]
fn a_package_without_a_signature_does_not_pass_verification() -> Result<()> {
    use std::os::unix::process::ExitStatusExt;
    let output = include_str!("../fixtures/rpmkeys-unsigned.txt");
    let error = verified(ExitStatus::from_raw(1 << 8), output).err().context("unsigned RPM was accepted")?;
    assert_eq!(crate::apps::reason_of(&error), "signature");
    Ok(())
}

pub fn remove(package: &str, state_dir: &Path, before_commit: &mut Begin<'_>) -> Result<()> {
    let folder = state_dir.join("files");
    if Record::get(&folder, package).is_none() {
        return Err(Stop::error("gone", format!("{package} did not come from a file")));
    }
    super::remove(package, before_commit)?;
    Record::forget(&folder, package);
    Ok(())
}
