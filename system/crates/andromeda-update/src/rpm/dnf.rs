use std::collections::{BTreeMap, HashMap};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use anyhow::{Context, Result, bail, ensure};
use futures_util::StreamExt;
use zbus::{Connection, OwnedObjectPath, OwnedVariant, Proxy, Variant};

use super::{Change, Plan, package};
use crate::history::Entry;

const NAME: &str = "org.rpm.dnf.v0";
const PATH: &str = "/org/rpm/dnf/v0";
const MANAGER: &str = "org.rpm.dnf.v0.SessionManager";
const RPM: &str = "org.rpm.dnf.v0.rpm.Rpm";
const REPO: &str = "org.rpm.dnf.v0.rpm.Repo";
const BASE: &str = "org.rpm.dnf.v0.Base";
const GOAL: &str = "org.rpm.dnf.v0.Goal";
const HISTORY: &str = "org.rpm.dnf.v0.History";

type Options<'a> = HashMap<&'a str, Variant<'a>>;
type Values = HashMap<String, OwnedVariant>;
type Item = (String, String, String, Values, Values);

pub struct Session {
    conn: Connection,
    path: OwnedObjectPath,
}

fn field<'a>(values: &'a Values, key: &str) -> Result<&'a str> {
    let value = values.get(key).with_context(|| format!("missing DNF field {key}"))?;
    Ok(<&str>::try_from(value)?)
}

impl Session {
    pub async fn open(available: bool, fresh: bool) -> Result<Self> {
        let conn = zbus::connection::Builder::system().method_timeout(Duration::from_secs(30 * 60)).build().await?;
        let manager = Proxy::new(&conn, NAME, PATH, MANAGER).await?;
        let mut config = BTreeMap::from([
            ("pkg_gpgcheck", "1"),
            ("repo_gpgcheck", "1"),
            ("localpkg_gpgcheck", "1"),
            ("skip_if_unavailable", "0"),
            ("clean_requirements_on_remove", "0"),
            ("protect_running_kernel", "1"),
            ("history_record", "1"),
        ]);
        if fresh {
            config.insert("metadata_expire", "0");
        } else if available {
            config.insert("cacheonly", "all");
        }
        let opts = Options::from([
            ("config", Variant::from(config)),
            ("load_available_repos", Variant::from(available)),
            ("locale", Variant::from("C")),
        ]);
        let path = manager.call("open_session", &opts).await?;
        Ok(Self { conn, path })
    }

    async fn proxy(&self, interface: &'static str) -> zbus::Result<Proxy<'_>> {
        Proxy::new(&self.conn, NAME, self.path.as_str(), interface).await
    }

    pub async fn check_repositories(&self) -> Result<Vec<String>> {
        let opts = Options::from([("repo_attrs", Variant::from(vec!["pkg_gpgcheck", "repo_gpgcheck"]))]);
        let repos: Vec<Values> = self.proxy(REPO).await?.call("list", &opts).await?;
        repos.iter().map(checked_repo).collect()
    }

    pub async fn queue(&self, action: &str, specs: &[String], repo: Option<&str>) -> Result<()> {
        let mut opts = Options::from([("interactive", Variant::from(false))]);
        if let Some(repo) = repo {
            opts.insert("repo_ids", Variant::from(vec![repo]));
        }
        Ok(self.proxy(RPM).await?.call(action, &(specs, opts)).await?)
    }

    pub async fn resolve(&self, allow_erasing: bool) -> Result<Plan> {
        let goal = self.proxy(GOAL).await?;
        let options = Options::from([("allow_erasing", Variant::from(allow_erasing))]);
        let (items, status): (Vec<Item>, u32) =
            self.watch(goal.call("resolve", &options), None, &mut |_, _, _, _| {}).await?;
        if status > 1 {
            let problems: Vec<String> = goal.call("get_transaction_problems_string", &()).await?;
            bail!("DNF could not resolve the transaction: {}", problems.join("\n"));
        }
        plan(&items)
    }

    pub async fn transaction(
        &self,
        comment: Option<&str>,
        cancel: Option<&AtomicBool>,
        report: &mut dyn FnMut(&str, &str, u64, u64),
    ) -> Result<()> {
        let opts = Options::from([
            ("interactive", Variant::from(false)),
            ("downloadonly", Variant::from(comment.is_none())),
            ("comment", Variant::from(comment.unwrap_or_default())),
        ]);
        let goal = self.proxy(GOAL).await?;
        self.watch(goal.call("do_transaction", &opts), cancel, report).await
    }

    async fn watch<T>(
        &self,
        call: impl Future<Output = zbus::Result<T>>,
        cancel: Option<&AtomicBool>,
        report: &mut dyn FnMut(&str, &str, u64, u64),
    ) -> Result<T> {
        let base = self.proxy(BASE).await?;
        let rpm = self.proxy(RPM).await?;
        let mut downloads = base.receive_all_signals().await?;
        let mut actions = rpm.receive_all_signals().await?;
        let mut tick = tokio::time::interval(Duration::from_millis(100));
        let mut cancelled = false;
        let mut refused = None;
        let mut labels = HashMap::new();
        tokio::pin!(call);
        loop {
            tokio::select! {
                biased;
                Some(msg) = downloads.next() => {
                    match msg.header().member().map(|m| m.as_str()) {
                        Some("download_add_new") => {
                            let (_, id, description, _): (OwnedObjectPath, String, String, i64) = msg.body().deserialize()?;
                            labels.insert(id, description);
                        }
                        Some("download_progress") => {
                            let (_, id, total, done): (OwnedObjectPath, String, i64, i64) = msg.body().deserialize()?;
                            report("download", labels.get(&id).unwrap_or(&id), done.max(0) as u64, total.max(0) as u64);
                        }
                        Some("repo_key_import_request") => {
                            let (_, key, _, fingerprint, _, _): (OwnedObjectPath, String, Vec<String>, String, String, i64) =
                                msg.body().deserialize()?;
                            self.proxy(REPO).await?.call::<_, _, ()>("confirm_key", &(key, false)).await?;
                            refused = Some(format!("signature: repository signing key {fingerprint} is not trusted"));
                        }
                        Some("download_end") => {
                            let (_, id, status, message): (OwnedObjectPath, String, u32, String) = msg.body().deserialize()?;
                            if status == 2 && refused.is_none() {
                                refused = Some(format!("download failed for {id}: {message}"));
                            }
                        }
                        _ => {}
                    }
                }
                Some(msg) = actions.next() => {
                    if let Some((id, done, total)) = action_progress(&msg)? {
                        report("install", &id, done, total);
                    }
                }
                _ = tick.tick(), if cancel.is_some() && !cancelled => {
                    if cancel.is_some_and(|flag| flag.load(Ordering::SeqCst)) {
                        let (ok, _): (bool, String) = self.proxy(GOAL).await?.call("cancel", &()).await?;
                        cancelled = ok;
                    }
                }
                result = &mut call => {
                    ensure!(!cancelled, "cancelled");
                    if let Some(message) = refused { bail!("{message}"); }
                    return Ok(result?);
                }
            }
        }
    }

    pub async fn history(&self) -> Result<Vec<Entry>> {
        let opts = Options::from([("limit", Variant::from(20_i64))]);
        let rows: Vec<Values> = self.proxy(HISTORY).await?.call("list", &opts).await?;
        rows.iter()
            .filter(|row| field(row, "status").is_ok_and(|state| state.eq_ignore_ascii_case("ok")))
            .map(|row| {
                let time = i64::try_from(row.get("end").context("missing DNF history timestamp")?)?;
                let mut packages = Vec::new();
                for kind in ["upgraded", "downgraded"] {
                    let values: Vec<Values> =
                        row.get(kind).context("missing DNF history package list")?.try_clone()?.try_into()?;
                    for item in &values {
                        packages.push((
                            field(item, "name")?.into(),
                            field(item, "original_evr")?.into(),
                            field(item, "evr")?.into(),
                        ));
                    }
                }
                Ok((time, packages))
            })
            .filter(|row| !matches!(row, Ok((_, packages)) if packages.is_empty()))
            .collect()
    }

    pub async fn completed(&self, since: i64, comment: &str) -> Result<bool> {
        let opts = Options::from([
            ("since", Variant::from(since)),
            ("transaction_attrs", Variant::from(vec!["status", "comment"])),
            ("include_packages", Variant::from(false)),
        ]);
        let rows: Vec<Values> = self.proxy(HISTORY).await?.call("list", &opts).await?;
        Ok(rows.iter().any(|row| {
            field(row, "status").is_ok_and(|state| state.eq_ignore_ascii_case("ok"))
                && field(row, "comment").is_ok_and(|mark| mark == comment)
        }))
    }
}

fn checked_repo(repo: &Values) -> Result<String> {
    let id = field(repo, "id")?;
    ensure!(
        ["pkg_gpgcheck", "repo_gpgcheck"]
            .iter()
            .all(|key| repo.get(*key).is_some_and(|value| matches!(bool::try_from(value), Ok(true)))),
        "signature: DNF repository {id} must verify package and repository signatures"
    );
    Ok(id.to_owned())
}

fn plan(items: &[Item]) -> Result<Plan> {
    let mut plan = Plan::default();
    let mut replaced = Vec::new();
    for (kind, action, _, _, values) in items {
        match kind.as_str() {
            "Package" => {}
            "Skipped" => continue,
            _ => bail!("unsupported DNF transaction item {kind}"),
        }
        let package = package(field(values, "name")?, field(values, "arch")?, field(values, "evr")?)?;
        match action.as_str() {
            "Remove" => plan.removed.push(package),
            "Replaced" => replaced.push(package),
            "Install" | "Upgrade" | "Downgrade" | "Reinstall" => {
                let size = u64::try_from(values.get("download_size").context("missing DNF download size")?)?;
                plan.bytes = plan.bytes.saturating_add(size);
                plan.incoming.push(Change {
                    package,
                    old: String::new(),
                    repo: field(values, "repo_id")?.into(),
                    size,
                    downgrade: action == "Downgrade",
                });
            }
            "Reason Change" => bail!("unexpected DNF reason change"),
            _ => bail!("unsupported DNF package action {action}"),
        }
    }
    for old in replaced {
        if let Some(new) =
            plan.incoming.iter_mut().find(|new| new.package.name == old.name && new.package.arch == old.arch)
        {
            new.old = old.evr;
        } else {
            plan.removed.push(old);
        }
    }
    Ok(plan)
}

fn action_progress(msg: &zbus::Message) -> Result<Option<(String, u64, u64)>> {
    let body = msg.body();
    Ok(match msg.header().member().map(|m| m.as_str()) {
        Some("transaction_action_start") => {
            let (_, name, _, total): (OwnedObjectPath, String, u32, u64) = body.deserialize()?;
            Some((name, 0, total))
        }
        Some("transaction_action_progress") => {
            let (_, name, done, total): (OwnedObjectPath, String, u64, u64) = body.deserialize()?;
            Some((name, done, total))
        }
        Some("transaction_action_stop") => {
            let (_, name, total): (OwnedObjectPath, String, u64) = body.deserialize()?;
            Some((name, total, total))
        }
        _ => None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_signed_package_repository_also_requires_signed_metadata() -> Result<()> {
        let repo = Values::from([
            ("id".to_owned(), OwnedVariant::try_from(Variant::from("updates"))?),
            ("pkg_gpgcheck".to_owned(), OwnedVariant::from(true)),
            ("repo_gpgcheck".to_owned(), OwnedVariant::from(false)),
        ]);
        let error = checked_repo(&repo).err().context("unsigned repository was allowed")?;
        assert!(error.to_string().starts_with("signature:"));
        Ok(())
    }

    #[test]
    fn action_progress_is_read_from_the_dbus_body() -> Result<()> {
        #[derive(serde::Deserialize)]
        struct Signal {
            data: (String, String, u64, u64),
        }
        let signal: Signal = serde_json::from_str(include_str!("../../fixtures/dnf-action-progress.json"))?;
        let (session, package, done, total) = signal.data;
        let msg = zbus::Message::signal(session.as_str(), RPM, "transaction_action_progress")?.build(&(
            OwnedObjectPath::try_from(session.clone())?,
            &package,
            done,
            total,
        ))?;
        assert_eq!(action_progress(&msg)?, Some((package, 512, 1024)));
        Ok(())
    }
}
