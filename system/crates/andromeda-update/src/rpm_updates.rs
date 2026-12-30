use std::path::Path;

use andromeda_update::{history, rpm};
use anyhow::{Context, Result, bail};

use crate::db_watch::Watch;

pub const WATCH: &[Watch] = &[
    Watch { dir: "/usr/lib/sysimage/rpm", names: &["rpmdb.sqlite", "rpmdb.sqlite-wal"], suffix: "" },
    Watch { dir: "/var/lib/rpm", names: &["rpmdb.sqlite", "rpmdb.sqlite-wal"], suffix: "" },
];

pub struct Update {
    pub name: String,
    pub old: String,
    pub new: String,
    pub size: u64,
    pub ours: bool,
}

pub async fn check(db: &Path) -> Result<(Vec<Update>, Vec<Update>)> {
    list(db, true).await
}

pub async fn relist(db: &Path) -> Result<(Vec<Update>, Vec<Update>)> {
    list(db, false).await
}

async fn list(db: &Path, refresh: bool) -> Result<(Vec<Update>, Vec<Update>)> {
    let plan = available(db, refresh).await?;
    let installed = tokio::task::spawn_blocking(rpm::installed).await??;
    let updates = plan
        .incoming
        .into_iter()
        .filter_map(|row| {
            let old = if row.old.is_empty() {
                installed.get(&(row.package.name.clone(), row.package.arch)).cloned().unwrap_or_default()
            } else {
                row.old
            };
            (row.package.evr != old).then_some(Update {
                name: row.package.name,
                old,
                new: row.package.evr,
                size: row.size,
                ours: row.repo == rpm::OUR_REPO,
            })
        })
        .collect();
    Ok((updates, Vec::new()))
}

#[cfg(feature = "dnf")]
async fn available(_db: &Path, refresh: bool) -> Result<rpm::Plan> {
    let out = tokio::process::Command::new("/usr/bin/dnf5")
        .arg(if refresh { "--refresh" } else { "--cacheonly" })
        .args([
            "--setopt=*.pkg_gpgcheck=1",
            "--setopt=*.repo_gpgcheck=1",
            "--setopt=*.skip_if_unavailable=0",
            "--assumeno",
            "check-upgrade",
            "--json",
        ])
        .env("LC_ALL", "C")
        .kill_on_drop(true)
        .output()
        .await
        .context("dnf5 check-upgrade")?;
    if !matches!(out.status.code(), Some(0 | 100)) {
        bail!("dnf5 check-upgrade: {}", String::from_utf8_lossy(&out.stderr).trim());
    }
    parse_dnf(&out.stdout)
}

#[cfg(feature = "dnf")]
fn parse_dnf(bytes: &[u8]) -> Result<rpm::Plan> {
    #[derive(serde::Deserialize)]
    struct Row {
        name: String,
        arch: String,
        evr: String,
        repository: String,
    }
    let sections: std::collections::BTreeMap<String, Vec<Row>> = serde_json::from_slice(bytes)?;
    let mut plan = rpm::Plan::default();
    for row in sections.into_values().flatten() {
        plan.incoming.push(rpm::Change {
            package: rpm::package(&row.name, &row.arch, &row.evr)?,
            old: String::new(),
            repo: row.repository,
            size: 0,
            downgrade: false,
        });
    }
    Ok(plan)
}

#[cfg(feature = "dnf")]
pub fn history() -> std::io::Result<Vec<history::Entry>> {
    tokio::runtime::Handle::current()
        .block_on(async { rpm::dnf::Session::open(false, false).await?.history().await })
        .map_err(std::io::Error::other)
}

#[cfg(feature = "zypper")]
async fn available(db: &Path, refresh: bool) -> Result<rpm::Plan> {
    use rpm::zypper::{self, Output};

    tokio::fs::create_dir_all(db).await?;
    let definitions = tempfile::tempdir_in(db)?;
    let repos = definitions.path().join("repos");
    let services = definitions.path().join("services");
    std::fs::create_dir(&services)?;
    zypper::copy_repositories(Path::new("/etc/zypp/repos.d"), &repos)?;
    let mut cmd = zypper::command(&db.join("zypp"));
    cmd.args(["--root", "/", "--reposd-dir"]).arg(repos).arg("--servicesd-dir").arg(services).arg("--non-interactive");
    if !refresh {
        cmd.arg("--no-refresh");
    }
    let out = tokio::process::Command::from(cmd)
        .args(["dup", "--dry-run"])
        .kill_on_drop(true)
        .output()
        .await
        .context("zypper dup --dry-run")?;
    let mut plan = None;
    let mut diagnostic = String::new();
    let mut signature = None;
    let parsed = zypper::read(out.stdout.as_slice(), |event| {
        match event {
            Output::Summary(summary) => plan = Some(summary),
            Output::Prompt(id @ 11..=18) => signature = Some(id),
            Output::Diagnostic(message) => diagnostic = message,
            Output::Prompt(_) | Output::Progress(..) => {}
        }
        Ok(())
    });
    if let Some(id) = signature {
        bail!("signature: zypper refused repository verification (prompt {id})");
    }
    if !out.status.success() {
        bail!("{}: zypper dup --dry-run ({}): {diagnostic}", zypper::reason(out.status.code()), out.status);
    }
    parsed?;
    plan.context("zypper did not return an install summary")
}

#[cfg(feature = "zypper")]
pub fn history() -> std::io::Result<Vec<history::Entry>> {
    rpm::zypper::history()
}

#[cfg(all(test, feature = "dnf"))]
#[test]
fn dnf_check_reads_machine_readable_versions_and_repository() -> Result<()> {
    let plan = parse_dnf(include_bytes!("../fixtures/dnf-check-upgrade.json"))?;
    assert_eq!(plan.incoming.len(), 2);
    assert_eq!(plan.incoming[0].package.evr, "8.18.0-2.fc45");
    assert_eq!(plan.incoming[1].repo, rpm::OUR_REPO);
    Ok(())
}
