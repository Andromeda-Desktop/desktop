//! andromeda-setup: export a whole desktop setup to one file or folder, and show, compare and check one.

use andromeda_setup::compare::{Comparison, Count, compare, count};
use andromeda_setup::file::{self, EXTENSION};
use andromeda_setup::filter::{self, Inputs, Options, build};
use andromeda_setup::gather::{self, Dirs, Pictures};
use andromeda_setup::scopes::Scopes;
use andromeda_setup::{Fail, LeftOut, Part, Reason};
use anyhow::{Context, Result};
use serde_json::{Value as Json, json};
use std::collections::{BTreeMap, BTreeSet};
use std::io::{self, Write};
use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str =
    "usage: andromeda-setup [--json] export [--parts a,b|all] [--name N] [--force] [--folder DIR | FILE]
       andromeda-setup [--json] show FILE|DIR
       andromeda-setup [--json] diff FILE|DIR
       andromeda-setup [--json] check FILE|DIR
parts: look, desktop, input, app, machine, system, command (default: look, desktop, input, app)";

#[derive(Debug, PartialEq)]
struct Export {
    parts: BTreeSet<Part>,
    name: String,
    force: bool,
    folder: Option<PathBuf>,
    file: Option<PathBuf>,
}

#[derive(Debug, PartialEq)]
enum Request {
    Help,
    Export(Export),
    Show(PathBuf),
    Diff(PathBuf),
    Check(PathBuf),
}

struct Reply {
    data: Json,
    text: Vec<String>,
    fail: Option<Fail>,
}

impl Reply {
    fn new(data: Json, text: Vec<String>) -> Reply {
        Reply { data, text, fail: None }
    }
}

fn parts(list: &str) -> Result<BTreeSet<Part>> {
    if list == "all" {
        return Ok(Part::ALL.into_iter().collect());
    }
    list.split(',')
        .map(|name| Part::from_name(name).ok_or_else(|| Fail::usage(format!("There is no part {name:?}.")).into()))
        .collect()
}

fn export_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let mut export = Export {
        parts: Part::DEFAULT.into_iter().collect(),
        name: "My setup".to_owned(),
        force: false,
        folder: None,
        file: None,
    };
    while let Some(arg) = args.next() {
        let mut value = || args.next().ok_or_else(|| Fail::usage(format!("{arg} needs a value.")));
        match arg.as_str() {
            "--parts" => export.parts = parts(&value()?)?,
            "--name" => export.name = value()?,
            "--folder" => export.folder = Some(value()?.into()),
            "--force" => export.force = true,
            flag if flag.starts_with('-') => return Err(Fail::usage(format!("There is no option {flag}.")).into()),
            _ if export.file.is_none() => export.file = Some(arg.into()),
            _ => return Err(Fail::usage("Only one file can be written.").into()),
        }
    }
    if export.file.is_some() && export.folder.is_some() {
        return Err(Fail::usage("Give a file or --folder, not both.").into());
    }
    Ok(Request::Export(export))
}

fn request(args: &[String]) -> Result<Request> {
    let mut args = args.iter().cloned();
    let command = args.next().ok_or_else(|| Fail::usage(USAGE))?;
    let read = match command.as_str() {
        "--help" | "-h" => return Ok(Request::Help),
        "export" => return export_request(args),
        "show" => Request::Show,
        "diff" => Request::Diff,
        "check" => Request::Check,
        other => return Err(Fail::usage(format!("There is no command {other:?}.")).into()),
    };
    match (args.next(), args.next()) {
        (Some(path), None) => Ok(read(path.into())),
        _ => Err(Fail::usage(format!("{command} takes one file or folder.")).into()),
    }
}

fn slug(name: &str) -> String {
    let words: Vec<String> =
        name.split(|c: char| !c.is_alphanumeric()).filter(|w| !w.is_empty()).map(str::to_lowercase).collect();
    let mut slug = words.join("-");
    while slug.len() > 100 {
        slug.pop();
    }
    if slug.is_empty() { "setup".to_owned() } else { slug }
}

/// Now as a TOML datetime in UTC.
fn now() -> Result<toml::value::Datetime> {
    let seconds = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs();
    let (days, time) = (seconds / 86_400, seconds % 86_400);
    // Days since 1970-01-01 to a calendar date, counted from 1 March of year 0.
    let day = days + 719_468;
    let era = day / 146_097;
    let of_era = day % 146_097;
    let year_of_era = (of_era - of_era / 1460 + of_era / 36_524 - of_era / 146_096) / 365;
    let of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let shifted = (5 * of_year + 2) / 153;
    let day = of_year - (153 * shifted + 2) / 5 + 1;
    let month = if shifted < 10 { shifted + 3 } else { shifted - 9 };
    let year = year_of_era + era * 400 + u64::from(month <= 2);
    let (hour, minute, second) = (time / 3600, time / 60 % 60, time % 60);
    format!("{year:04}-{month:02}-{day:02}T{hour:02}:{minute:02}:{second:02}Z").parse().context("the clock")
}

/// Everything read from this desktop; `parts` picks which data files are opened.
fn inputs(dirs: &Dirs, scopes: &Scopes, parts: &BTreeSet<Part>) -> Result<Inputs> {
    let owners = gather::owners(gather::OWNER_LIMIT)?;
    let mut inputs =
        Inputs { merged: owners.merged, full: owners.full, andromeda: owners.andromeda, ..Inputs::default() };
    (inputs.files, inputs.left_out) = gather::files(dirs, scopes, parts);
    if parts.contains(&Part::App) || parts.contains(&Part::Command) {
        inputs.merged.extend(gather::apps(dirs, scopes)?);
        let (defaults, unread) = gather::app_defaults(dirs, scopes);
        inputs.full.extend(defaults);
        inputs.left_out.extend(unread);
    }
    Ok(inputs)
}

fn count_lines(counts: &BTreeMap<Part, Count>) -> Vec<String> {
    let plural = |n: usize, word: &str| format!("{n} {word}{}", if n == 1 { "" } else { "s" });
    counts
        .iter()
        .map(|(part, count)| {
            let mut line = format!("{}: {}", part.title(), plural(count.settings, "setting"));
            if count.files > 0 {
                line = format!("{line}, {}", plural(count.files, "file"));
            }
            line
        })
        .collect()
}

fn left_out_lines(left: &[LeftOut]) -> Vec<String> {
    let mut lines = Vec::new();
    let private = left.iter().filter(|item| item.reason == Reason::Private).count();
    if private > 0 {
        lines.push(format!("Private settings that stay on this computer: {private}"));
    }
    for item in left.iter().filter(|item| item.reason != Reason::Private) {
        let owner = if item.owner == "files" { String::new() } else { format!("{} ", item.owner) };
        lines.push(format!("Left out: {owner}{} ({})", item.path, item.reason.text()));
    }
    lines
}

fn export(request: &Export) -> Result<Reply> {
    let dirs = Dirs::from_env()?;
    let scopes = Scopes::load()?;
    let target = match (&request.folder, &request.file) {
        (Some(folder), _) => folder.clone(),
        (None, Some(file)) => file.clone(),
        (None, None) => PathBuf::from(format!("./{}.{EXTENSION}", slug(&request.name))),
    };
    if request.folder.is_none() && !request.force && target.symlink_metadata().is_ok() {
        let message = format!("{} already exists.", target.display());
        return Err(Fail::new("exists", message, "Add --force to replace it.").into());
    }
    let mut pictures = Pictures::new(&dirs.home);
    if filter::secret(&request.name) || pictures.home().found_in(&request.name) {
        return Err(Fail::usage("The name looks like a password or names your home folder.").into());
    }
    let inputs = inputs(&dirs, &scopes, &request.parts)?;
    let options = Options { parts: request.parts.clone(), name: request.name.clone(), created: Some(now()?) };
    let (setup, left) = build(&scopes, &inputs, &options, &mut pictures);
    let (bytes, edited) = if request.folder.is_some() {
        let written = file::write_folder(&setup, &target, request.force)?;
        (written.bytes, written.edited)
    } else {
        (file::write_tar(&setup, &target, request.force)?, Vec::new())
    };
    let counts = count(&scopes, &setup);
    let images = setup.files.keys().filter(|name| name.starts_with("images/")).count();
    let mut text = vec![format!("Saved {}", target.display())];
    text.extend(count_lines(&counts));
    text.push(format!("Pictures: {images}. Size: {bytes} bytes."));
    text.extend(left_out_lines(&left));
    text.extend(edited.iter().map(|name| format!("Replaced your changes: {name}")));
    let data = json!({
        "path": target,
        "parts": counts,
        "left_out": left,
        "images": images,
        "bytes": bytes,
        "edited": edited,
    });
    Ok(Reply::new(data, text))
}

fn edited_lines(edited: &[String]) -> impl Iterator<Item = String> {
    edited.iter().map(|name| format!("Changed by hand: {name}"))
}

fn sandbox() -> Result<()> {
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Document)
        .map_err(|e| Fail::new("sandbox", format!("The file cannot be read safely: {e}"), "Use a newer kernel.").into())
}

fn show(path: &std::path::Path) -> Result<Reply> {
    let scopes = Scopes::load()?;
    let input = file::open(path)?;
    sandbox()?;
    let setup = file::read(input, &scopes)?;
    let counts = count(&scopes, &setup);
    let head = &setup.head;
    let names: Vec<&str> = head.parts.iter().map(|part| part.name()).collect();
    let created = head.created.map(|c| c.to_string());
    let mut text = vec![format!("{} (made with {})", head.name, head.andromeda)];
    text.extend(created.as_ref().map(|c| format!("Made on {c}")));
    text.extend(head.screens.iter().map(|(role, name)| format!("{role} was {name}")));
    text.extend(count_lines(&counts));
    text.extend(edited_lines(&setup.edited));
    let data = json!({
        "edited": setup.edited,
        "setup": {
            "format": andromeda_setup::FORMAT,
            "name": head.name,
            "created": created,
            "andromeda": head.andromeda,
            "parts": names,
            "version": head.version,
            "screens": head.screens,
        },
        "parts": counts,
    });
    Ok(Reply::new(data, text))
}

fn difference_lines(comparison: &Comparison) -> Vec<String> {
    let side = |value: &Option<Json>| value.as_ref().map_or_else(|| "nothing".to_owned(), Json::to_string);
    let mut lines: Vec<String> = comparison
        .differences()
        .map(|(part, d)| {
            format!("{}: {} {}: file {}, here {}", part.title(), d.owner, d.path, side(&d.file), side(&d.here))
        })
        .collect();
    if lines.is_empty() {
        lines.push("This desktop matches the setup.".to_owned());
    }
    if comparison.defaults > 0 {
        lines.push(format!("Differences from changed defaults: {}", comparison.defaults));
    }
    lines
}

fn diff(path: &std::path::Path, check: bool) -> Result<Reply> {
    let dirs = Dirs::from_env()?;
    let scopes = Scopes::load()?;
    let all: BTreeSet<Part> = Part::ALL.into_iter().collect();
    let here = inputs(&dirs, &scopes, &all)?;
    let mut options = Options { parts: all, name: String::new(), created: None };
    let mut pictures = Pictures::new(&dirs.home);
    // The file's parts are unknown until it is read, so every picture any part names is read now.
    drop(build(&scopes, &here, &options, &mut pictures));
    pictures.seal();
    let input = file::open(path)?;
    sandbox()?;
    let setup = file::read(input, &scopes)?;
    options.parts.clone_from(&setup.head.parts);
    let (here, _) = build(&scopes, &here, &options, &mut pictures);
    let comparison = compare(&scopes, &setup, &here);
    let mut data = serde_json::to_value(&comparison)?;
    data["edited"] = json!(setup.edited);
    let mut text = difference_lines(&comparison);
    text.extend(edited_lines(&setup.edited));
    let mut reply = Reply::new(data, text);
    let count = comparison.differences().count();
    if check && count > 0 {
        let named: Vec<String> =
            comparison.differences().take(20).map(|(_, d)| format!("{} {}", d.owner, d.path)).collect();
        let message = format!("Settings that differ from the setup: {count} ({})", named.join(", "));
        reply.fail = Some(Fail::new("drift", message, "andromeda-setup diff shows both values."));
    }
    Ok(reply)
}

fn run(request: &Request) -> Result<Reply> {
    match request {
        Request::Help => Ok(Reply::new(json!({ "usage": USAGE }), USAGE.lines().map(str::to_owned).collect())),
        Request::Export(request) => export(request),
        Request::Show(path) => show(path),
        Request::Diff(path) => diff(path, false),
        Request::Check(path) => diff(path, true),
    }
}

/// A setup from someone else must not be able to steer the terminal.
fn printable(line: &str) -> String {
    line.chars().map(|c| if c.is_control() { '?' } else { c }).collect()
}

fn print(json: bool, outcome: Result<Reply>) -> ExitCode {
    let mut stdout = io::stdout().lock();
    let (data, text, fail) = match outcome {
        Ok(reply) => (reply.data, reply.text, reply.fail),
        Err(error) => {
            let fail = error.downcast::<Fail>().unwrap_or_else(|e| Fail::new("failed", format!("{e:#}"), ""));
            (Json::Null, Vec::new(), Some(fail))
        }
    };
    let code = fail.as_ref().map_or(0, |fail| fail.exit);
    let written = if json {
        let reply = match &fail {
            None => json!({ "ok": true, "data": data }),
            Some(fail) => {
                json!({ "ok": false, "error": { "code": fail.code, "message": fail.message, "hint": fail.hint } })
            }
        };
        writeln!(stdout, "{reply}")
    } else {
        let lines = text.iter().try_for_each(|line| writeln!(stdout, "{}", printable(line)));
        if let Some(fail) = &fail {
            fail.message.lines().for_each(|line| eprintln!("{}", printable(line)));
            if !fail.hint.is_empty() {
                eprintln!("{}", fail.hint);
            }
        }
        lines
    };
    match written.and_then(|()| stdout.flush()) {
        Ok(()) => ExitCode::from(code),
        Err(_) => ExitCode::FAILURE,
    }
}

fn main() -> ExitCode {
    let mut json = false;
    let args: Vec<String> = std::env::args_os()
        .skip(1)
        .map(|arg| arg.to_string_lossy().into_owned())
        .filter(|arg| {
            let flag = arg == "--json";
            json |= flag;
            !flag
        })
        .collect();
    let outcome = request(&args).and_then(|request| run(&request));
    print(json, outcome)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parsed(args: &str) -> Result<Request> {
        request(&args.split(' ').map(str::to_owned).collect::<Vec<_>>())
    }

    fn exported(args: &str) -> Export {
        match parsed(args).unwrap() {
            Request::Export(export) => export,
            other => panic!("{other:?}"),
        }
    }

    #[test]
    fn export_takes_this_computer_and_commands_only_when_named() {
        assert_eq!(exported("export").parts, Part::DEFAULT.into_iter().collect());
        assert_eq!(exported("export --parts all").parts, Part::ALL.into_iter().collect());
        assert_eq!(exported("export --parts machine,command").parts, [Part::Machine, Part::Command].into());
    }

    #[test]
    fn wrong_arguments_are_usage_errors() {
        for args in ["export --parts never", "export a b", "export --folder d f", "show", "check a b", "apply x"] {
            let fail = parsed(args).unwrap_err().downcast::<Fail>().unwrap();
            assert_eq!(fail.exit, 2, "{args}");
        }
    }

    #[test]
    fn default_file_name() {
        assert_eq!(slug("My setup"), "my-setup");
        assert_eq!(slug("  Ünï/../code  "), "ünï-code");
        assert_eq!(slug("///"), "setup");
    }
}
