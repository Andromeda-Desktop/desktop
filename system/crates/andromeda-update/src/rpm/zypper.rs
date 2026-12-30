use std::fs;
use std::io::{BufRead, ErrorKind};
use std::path::Path;
use std::process::Command;

use anyhow::{Context, Result, bail, ensure};
use quick_xml::Reader;
use quick_xml::events::{BytesStart, Event};

use super::{Change, Plan, evr, package};
use crate::history::Entry;

pub fn command(cache: &Path) -> Command {
    let mut cmd = Command::new("/usr/bin/zypper");
    cmd.env("LC_ALL", "C").args(["--xmlout", "--cache-dir"]).arg(cache);
    cmd
}

pub fn copy_repositories(source: &Path, dest: &Path) -> Result<()> {
    fs::create_dir_all(dest)?;
    for entry in fs::read_dir(source).with_context(|| source.display().to_string())? {
        let entry = entry?;
        if entry.path().extension().is_some_and(|ext| ext == "repo") {
            fs::write(dest.join(entry.file_name()), strict(&fs::read_to_string(entry.path())?))?;
        }
    }
    Ok(())
}

fn strict(config: &str) -> String {
    let mut out = String::new();
    for line in config.lines() {
        let trimmed = line.trim();
        if trimmed.split_once('=').is_some_and(|(key, _)| {
            matches!(key.trim().to_ascii_lowercase().as_str(), "gpgcheck" | "pkg_gpgcheck" | "repo_gpgcheck" | "type")
        }) {
            continue;
        }
        out.push_str(line);
        out.push('\n');
        if trimmed.starts_with('[') {
            out.push_str("type=rpm-md\ngpgcheck=1\nrepo_gpgcheck=1\npkg_gpgcheck=1\n");
        }
    }
    out
}

#[derive(Debug)]
pub enum Output {
    Summary(Plan),
    Prompt(u32),
    Progress(&'static str, String, i32),
    Diagnostic(String),
}

fn attribute<'a>(tag: &'a BytesStart<'_>, name: &str) -> Result<Option<String>> {
    Ok(tag.try_get_attribute(name)?.map(|attr| attr.unescape_value().map(|s| s.into_owned())).transpose()?)
}

fn required(tag: &BytesStart<'_>, name: &str) -> Result<String> {
    attribute(tag, name)?.with_context(|| format!("missing zypper XML attribute {name}"))
}

pub fn read(input: impl BufRead, mut report: impl FnMut(Output) -> Result<()>) -> Result<()> {
    let mut xml = Reader::from_reader(input);
    let mut stack: Vec<Vec<u8>> = Vec::new();
    let mut summary = None;
    let mut stream = false;
    let mut closed = false;
    let mut diagnostic = false;
    let mut prompt = None;
    let mut buf = Vec::new();
    loop {
        let event = xml.read_event_into(&mut buf)?;
        match event {
            Event::Start(ref tag) | Event::Empty(ref tag) => {
                let qname = tag.name();
                let name = qname.as_ref();
                let parent = stack.last().map(Vec::as_slice);
                match (parent, name) {
                    (None, b"stream") => {
                        ensure!(!stream, "duplicate zypper XML stream");
                        stream = true;
                    }
                    (Some(b"stream"), b"install-summary") => {
                        let count = required(tag, "packages-to-change")?.parse::<usize>()?;
                        let bytes = required(tag, "download-size")?.parse()?;
                        summary = Some((Plan { bytes, ..Plan::default() }, count));
                    }
                    (Some(section), b"solvable") if stack.len() == 3 && stack[1] == b"install-summary" => {
                        if required(tag, "type")? == "package" && section != b"_unsupported" {
                            let (plan, _) = summary.as_mut().context("missing zypper install summary")?;
                            let package =
                                package(&required(tag, "name")?, &required(tag, "arch")?, &required(tag, "edition")?)?;
                            match section {
                                b"to-remove" => plan.removed.push(package),
                                b"to-upgrade"
                                | b"to-downgrade"
                                | b"to-install"
                                | b"to-reinstall"
                                | b"to-change-arch"
                                | b"to-change-vendor"
                                | b"to-upgrade-change-arch"
                                | b"to-downgrade-change-arch" => plan.incoming.push(Change {
                                    package,
                                    old: evr(&attribute(tag, "edition-old")?.unwrap_or_default()).into(),
                                    repo: required(tag, "repository")?,
                                    size: 0,
                                    downgrade: matches!(section, b"to-downgrade" | b"to-downgrade-change-arch"),
                                }),
                                _ => bail!("unknown zypper package action {}", String::from_utf8_lossy(section)),
                            }
                        }
                    }
                    (Some(b"stream"), b"prompt") => {
                        let id = required(tag, "id")?.parse()?;
                        if matches!(event, Event::Empty(_)) {
                            report(Output::Prompt(id))?;
                        } else {
                            prompt = Some(id);
                        }
                    }
                    (Some(b"stream"), b"message") => {
                        diagnostic = attribute(tag, "type")?.as_deref() == Some("error");
                    }
                    (Some(b"stream"), b"download") => {
                        let _ = progress(tag, "download", "url", "percent", &mut report)?;
                    }
                    (Some(b"stream"), b"progress") => {
                        let id = required(tag, "id")?;
                        if matches!(id.as_str(), "install-resolvable" | "remove-resolvable") {
                            let _ = progress(tag, "install", "name", "value", &mut report)?;
                        }
                    }
                    _ => {}
                }
                if matches!(event, Event::Start(_)) {
                    stack.push(name.to_vec());
                }
            }
            Event::End(tag) => {
                if stack.len() == 2 && tag.name().as_ref() == b"install-summary" {
                    let (plan, count) = summary.take().context("missing zypper install summary")?;
                    ensure!(count == plan.incoming.len() + plan.removed.len(), "incomplete zypper package plan");
                    report(Output::Summary(plan))?;
                }
                if stack.len() == 2 && tag.name().as_ref() == b"prompt" {
                    report(Output::Prompt(prompt.take().context("missing zypper prompt ID")?))?;
                }
                closed |= stack.len() == 1 && tag.name().as_ref() == b"stream";
                if tag.name().as_ref() == b"message" {
                    diagnostic = false;
                }
                stack.pop();
            }
            Event::Text(text) if diagnostic => {
                report(Output::Diagnostic(text.decode()?.trim().chars().take(1000).collect()))?;
            }
            Event::DocType(_) => bail!("unexpected zypper XML declaration"),
            Event::Eof => break,
            _ => {}
        }
        buf.clear();
    }
    ensure!(stream && closed && stack.is_empty(), "incomplete zypper XML stream");
    Ok(())
}

fn progress(
    tag: &BytesStart<'_>,
    stage: &'static str,
    label: &str,
    value: &str,
    report: &mut impl FnMut(Output) -> Result<()>,
) -> Result<()> {
    let name = required(tag, label)?;
    let name = if stage == "download" {
        name.split('?').next().and_then(|url| url.rsplit('/').next()).unwrap_or_default()
    } else {
        &name
    };
    let percent = if attribute(tag, "done")?.as_deref() == Some("1") {
        100
    } else {
        attribute(tag, value)?.and_then(|n| n.parse::<i32>().ok()).unwrap_or(0).clamp(0, 100)
    };
    report(Output::Progress(stage, name.to_owned(), percent))
}

pub fn reason(code: Option<i32>) -> &'static str {
    match code {
        Some(7) => "busy",
        Some(104) => "gone",
        Some(106) => "network",
        Some(107) => "script",
        _ => "other",
    }
}

pub fn prompt_reason(id: u32) -> &'static str {
    match id {
        4 | 5 | 8 => "network",
        6 | 7 | 21 => "script",
        11..=18 => "signature",
        _ => "conflict",
    }
}

pub fn history() -> std::io::Result<Vec<Entry>> {
    let path = Path::new("/var/log/zypp/history");
    match crate::history::tail(path) {
        Ok(text) => Ok(history_rows(&text)),
        Err(e) if e.kind() == ErrorKind::NotFound => Ok(Vec::new()),
        Err(e) => Err(e),
    }
}

fn history_rows(text: &str) -> Vec<Entry> {
    let mut previous = std::collections::HashMap::new();
    let mut entries: Vec<Entry> = Vec::new();
    let mut transaction = None;
    for line in text.lines() {
        let mut fields = line.split('|').map(str::trim);
        let (Some(stamp), Some(action)) = (fields.next(), fields.next()) else { continue };
        if action == "command" {
            transaction = chrono::NaiveDateTime::parse_from_str(stamp, "%Y-%m-%d %H:%M:%S")
                .ok()
                .and_then(|time| time.and_local_timezone(chrono::Local).earliest())
                .map(|time| time.timestamp());
        } else if matches!(action, "install" | "remove")
            && let (Some(name), Some(version), Some(arch)) = (fields.next(), fields.next(), fields.next())
        {
            let key = (name, arch);
            if action == "remove" {
                previous.remove(&key);
            } else if let Some(old) = previous.insert(key, version)
                && old != version
                && let Some(time) = transaction
            {
                if entries.last().is_none_or(|(at, _)| *at != time) {
                    entries.push((time, Vec::new()));
                }
                if let Some((_, items)) = entries.last_mut() {
                    items.push((name.into(), old.into(), version.into()));
                }
            }
        }
    }
    entries.reverse();
    entries.truncate(20);
    entries
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dup_reports_the_plan_before_it_asks_and_streams_progress() -> Result<()> {
        let mut events = Vec::new();
        read(include_bytes!("../../fixtures/zypper-dup.xml").as_slice(), |event| {
            events.push(event);
            Ok(())
        })?;
        assert!(matches!(&events[..], [
            Output::Summary(plan), Output::Prompt(0), Output::Progress("download", _, 40),
            Output::Progress("install", _, 50), Output::Progress("install", _, 100),
        ] if plan.bytes == 2048 && plan.incoming[0].old == "8.18.0-1.1" && plan.removed[0].name == "obsolete-tool"));
        Ok(())
    }

    #[test]
    fn the_signature_question_is_distinct_from_transaction_approval() -> Result<()> {
        let mut prompts = Vec::new();
        read(include_bytes!("../../fixtures/zypper-unsigned.xml").as_slice(), |event| {
            if let Output::Prompt(id) = event {
                prompts.push(prompt_reason(id));
            }
            Ok(())
        })?;
        assert_eq!(prompts, ["signature"]);
        Ok(())
    }

    #[test]
    fn lock_and_interruption_are_failures() {
        assert_eq!(reason(Some(7)), "busy");
        let locked = include_bytes!("../../fixtures/zypper-locked.xml");
        assert!(
            read(locked.as_slice(), |event| {
                assert!(matches!(event, Output::Diagnostic(_)));
                Ok(())
            })
            .is_ok()
        );
        let interrupted = include_bytes!("../../fixtures/zypper-interrupted.xml");
        assert!(read(interrupted.as_slice(), |_| Ok(())).is_err());
    }
}
