use std::collections::HashMap;
use std::path::Path;
use std::process::{Command, ExitStatus, Stdio};

use anyhow::{Context, Result, ensure};

#[cfg(feature = "dnf")]
pub mod dnf;
#[cfg(feature = "zypper")]
pub mod zypper;

pub const OUR_REPO: &str = "andromeda";
pub const QUERY: &str = "%{NAME}\t%{ARCH}\t%{EPOCHNUM}:%{VERSION}-%{RELEASE}\t%{INSTALLTIME}\n";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Package {
    pub name: String,
    pub arch: String,
    pub evr: String,
}

#[derive(Clone, Debug)]
pub struct Change {
    pub package: Package,
    pub old: String,
    pub repo: String,
    pub size: u64,
    pub downgrade: bool,
}

#[derive(Debug, Default)]
pub struct Plan {
    pub incoming: Vec<Change>,
    pub removed: Vec<Package>,
    pub bytes: u64,
}

pub fn evr(value: &str) -> &str {
    value.strip_prefix("0:").unwrap_or(value)
}

pub fn package_name(name: &str) -> bool {
    (1..=128).contains(&name.len())
        && name.starts_with(|c: char| c.is_ascii_alphanumeric())
        && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"+-._".contains(&b))
}

pub fn package(name: &str, arch: &str, version: &str) -> Result<Package> {
    ensure!(package_name(name) && package_name(arch), "invalid RPM name or architecture");
    ensure!(
        !version.is_empty() && version.bytes().all(|b| b.is_ascii_alphanumeric() || b"+-._:~^%{}=".contains(&b)),
        "invalid RPM version"
    );
    Ok(Package { name: name.into(), arch: arch.into(), evr: evr(version).into() })
}

pub fn query_rows(text: &str) -> Result<Vec<(Package, u64)>> {
    text.lines().map(query_row).collect()
}

fn query_row(line: &str) -> Result<(Package, u64)> {
    let fields: Vec<_> = line.split('\t').collect();
    let [name, arch, version, time] = fields.as_slice() else {
        anyhow::bail!("invalid RPM query result");
    };
    Ok((package(name, arch, version)?, time.parse().unwrap_or(0)))
}

pub type Installed = HashMap<(String, String), String>;

pub fn installed() -> Result<Installed> {
    let output = Command::new("/usr/bin/rpm").args(["-qa", "--queryformat", QUERY]).output().context("rpm -qa")?;
    ensure!(output.status.success(), "rpm -qa: {}", String::from_utf8_lossy(&output.stderr).trim());
    let mut rows = installed_rows(std::str::from_utf8(&output.stdout)?)?;
    rows.sort_by_key(|(_, time)| *time);
    Ok(rows.into_iter().map(|(p, _)| ((p.name, p.arch), p.evr)).collect())
}

fn installed_rows(text: &str) -> Result<Vec<(Package, u64)>> {
    text.lines().filter(|line| !line.starts_with("gpg-pubkey\t")).map(query_row).collect()
}

pub fn signature(file: &Path) -> Result<(ExitStatus, String)> {
    let out = Command::new("/usr/bin/rpmkeys")
        .args(["--define", "_pkgverify_level all", "--define", "_pkgverify_flags 0", "--checksig", "--"])
        .arg(file)
        .stdin(Stdio::null())
        .output()
        .context("rpmkeys --checksig")?;
    Ok((out.status, format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr))))
}

pub fn percent(done: u64, total: u64) -> i32 {
    i32::try_from(done.min(total).saturating_mul(100).checked_div(total).unwrap_or(0)).unwrap_or(100)
}
