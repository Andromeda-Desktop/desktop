//! andromeda-setup: export a whole desktop setup to one file or folder, show, compare and check one, and apply one so
//! that it can be undone.

use andromeda_setup::apps::Apps;
use andromeda_setup::compare::{Comparison, Count, beyond, compare, count, members};
use andromeda_setup::disk::Disk;
use andromeda_setup::file::{self, EXTENSION};
use andromeda_setup::filter::{self, Options, build};
use andromeda_setup::folder::{Status, Wrote};
use andromeda_setup::gather::{self, Dirs, Pictures};
use andromeda_setup::host::{Host, RETURN_AFTER, System};
use andromeda_setup::plan::{self, Mode, command_units};
use andromeda_setup::scopes::Scopes;
use andromeda_setup::steps::{self, Event, Id};
use andromeda_setup::switch::{Apply, Origin, Parts, Report, Setups, StepList, Undone};
use andromeda_setup::{DEFAULT_NAME, Fail, LeftOut, Part, Reason, own, size};
use anyhow::{Context, Result};
use serde_json::{Value as Json, json};
use std::collections::{BTreeMap, BTreeSet};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const USAGE: &str =
    "usage: andromeda-setup [--json] export [--parts a,b|all] [--name N] [--force] [--dry-run] [--folder DIR | FILE]
       andromeda-setup [--json] show FILE|DIR
       andromeda-setup [--json] diff FILE|DIR
       andromeda-setup [--json] check FILE|DIR
       andromeda-setup [--json] apply FILE|DIR [--parts a,b|all] [--command OWNER:PATH]... [--add] [--no-return]
                                      [--dry-run [--pictures DIR]]
       andromeda-setup [--json] keep
       andromeda-setup [--json] undo [--keep-changes] [--if-not-kept N]
       andromeda-setup [--json] restore N
       andromeda-setup [--json] list
       andromeda-setup [--json] steps [N]
       andromeda-setup [--json] step N ID running|done|failed|skipped [--message TEXT]
       andromeda-setup [--json] recover
       andromeda-setup [--json] session-end compositor|shell
       andromeda-setup [--json] folder set DIR [--parts a,b|all] | off | status | take
       andromeda-setup [--json] folder write [--force]
       andromeda-setup [--json] own-files list | add PATH | remove PATH
parts: look, desktop, input, app, files, machine, apps, system, command
default: look, desktop, input, app; export and folder set also take apps and system
step ID: language, timezone, packages, flatpak, by_hand";

#[derive(Debug, PartialEq)]
struct Export {
    parts: BTreeSet<Part>,
    name: String,
    force: bool,
    dry_run: bool,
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
    Apply(PathBuf, Apply),
    Keep,
    Undo {
        keep_changes: bool,
        only: Option<u64>,
    },
    Restore(u64),
    List,
    Steps(Option<u64>),
    Step(u64, Id, Event),
    Recover,
    SessionEnd,
    Folder(Folder),
    OwnFiles(OwnFiles),
    /// The reader process of `apply`; `true` as `Host::read` takes it.
    ReadIn(PathBuf, bool),
}

#[derive(Debug, PartialEq)]
enum Folder {
    Set(PathBuf, BTreeSet<Part>),
    Off,
    Write { force: bool },
    Status,
    Take,
}

#[derive(Debug, PartialEq)]
enum OwnFiles {
    List,
    Add(String),
    Remove(String),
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
        parts: Part::EXPORT.into_iter().collect(),
        name: DEFAULT_NAME.to_owned(),
        force: false,
        dry_run: false,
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
            "--dry-run" => export.dry_run = true,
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

fn number(text: &str) -> Result<u64> {
    text.parse().map_err(|_| Fail::usage(format!("{text:?} is not the number of a setup.")).into())
}

fn apply_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let (mut path, mut options) = (None, Apply::default());
    while let Some(arg) = args.next() {
        let mut value = || args.next().ok_or_else(|| Fail::usage(format!("{arg} needs a value.")));
        match arg.as_str() {
            "--parts" => {
                let list = value()?;
                options.parts = match list.as_str() {
                    "all" => Parts::All,
                    // Only the commands named one by one.
                    "" => Parts::Named(BTreeSet::new()),
                    list => Parts::Named(parts(list)?),
                };
            }
            "--command" => {
                let name = value()?;
                let (owner, path) =
                    name.split_once(':').ok_or_else(|| Fail::usage("A command is named OWNER:PATH."))?;
                options.commands.insert((owner.to_owned(), path.to_owned()));
            }
            "--add" => options.mode = Mode::Add,
            "--dry-run" => options.dry_run = true,
            "--no-return" => options.no_return = true,
            "--pictures" => options.pictures = Some(value()?.into()),
            flag if flag.starts_with('-') => return Err(Fail::usage(format!("There is no option {flag}.")).into()),
            _ if path.is_none() => path = Some(PathBuf::from(arg)),
            _ => return Err(Fail::usage("Only one setup can be applied.").into()),
        }
    }
    if options.pictures.is_some() && !options.dry_run {
        return Err(Fail::usage("--pictures goes with --dry-run.").into());
    }
    let path = path.ok_or_else(|| Fail::usage("apply takes one file or folder."))?;
    Ok(Request::Apply(path, options))
}

fn undo_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let (mut keep_changes, mut only) = (false, None);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--keep-changes" => keep_changes = true,
            "--if-not-kept" => {
                only = Some(number(&args.next().ok_or_else(|| Fail::usage("--if-not-kept needs a number."))?)?);
            }
            other => return Err(Fail::usage(format!("undo does not take {other:?}.")).into()),
        }
    }
    Ok(Request::Undo { keep_changes, only })
}

fn folder_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let usage = || Fail::usage("folder takes set DIR, off, write, status or take.");
    let command = args.next().ok_or_else(usage)?;
    let folder = match command.as_str() {
        "set" => {
            let (mut path, mut chosen) = (None, Part::EXPORT.into_iter().collect());
            while let Some(arg) = args.next() {
                match arg.as_str() {
                    "--parts" => {
                        let list = args.next().ok_or_else(|| Fail::usage("--parts needs a value."))?;
                        chosen = parts(&list)?;
                    }
                    flag if flag.starts_with('-') => {
                        return Err(Fail::usage(format!("There is no option {flag}.")).into());
                    }
                    _ if path.is_none() => path = Some(PathBuf::from(arg)),
                    _ => return Err(Fail::usage("Only one folder can be kept up to date.").into()),
                }
            }
            Folder::Set(path.ok_or_else(|| Fail::usage("folder set takes a folder."))?, chosen)
        }
        "write" => {
            let mut force = false;
            for arg in args.by_ref() {
                match arg.as_str() {
                    "--force" => force = true,
                    other => return Err(Fail::usage(format!("folder write does not take {other:?}.")).into()),
                }
            }
            Folder::Write { force }
        }
        "off" => Folder::Off,
        "status" => Folder::Status,
        "take" => Folder::Take,
        _ => return Err(usage().into()),
    };
    match args.next() {
        None => Ok(Request::Folder(folder)),
        Some(_) => Err(Fail::usage(format!("folder {command} takes nothing else.")).into()),
    }
}

fn own_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let request = match (args.next().as_deref(), args.next(), args.next()) {
        (Some("list"), None, _) => OwnFiles::List,
        (Some("add"), Some(path), None) => OwnFiles::Add(path),
        (Some("remove"), Some(path), None) => OwnFiles::Remove(path),
        _ => return Err(Fail::usage("own-files takes list, add PATH or remove PATH.").into()),
    };
    Ok(Request::OwnFiles(request))
}

fn step_request(mut args: impl Iterator<Item = String>) -> Result<Request> {
    let usage = || Fail::usage("step takes N ID running|done|failed|skipped [--message TEXT].");
    let (Some(setup), Some(id), Some(state)) = (args.next(), args.next(), args.next()) else {
        return Err(usage().into());
    };
    let id = Id::from_name(&id).ok_or_else(|| Fail::usage(format!("There is no step {id:?}.")))?;
    let message = match (args.next().as_deref(), args.next(), args.next()) {
        (None, ..) => None,
        (Some("--message"), Some(text), None) if state == "failed" => Some(text),
        _ => return Err(usage().into()),
    };
    let event = match state.as_str() {
        "running" => Event::Run,
        "done" => Event::Done,
        "failed" => Event::Fail(message.unwrap_or_default()),
        "skipped" => Event::Skip,
        _ => return Err(usage().into()),
    };
    Ok(Request::Step(number(&setup)?, id, event))
}

fn request(args: &[String]) -> Result<Request> {
    let mut args = args.iter().cloned();
    let command = args.next().ok_or_else(|| Fail::usage(USAGE))?;
    let alone = match command.as_str() {
        "keep" => Some(Request::Keep),
        "list" => Some(Request::List),
        "recover" => Some(Request::Recover),
        _ => None,
    };
    if let Some(request) = alone {
        return match args.next() {
            None => Ok(request),
            Some(_) => Err(Fail::usage(format!("{command} takes nothing else.")).into()),
        };
    }
    let read: fn(PathBuf) -> Request = match command.as_str() {
        "--help" | "-h" => return Ok(Request::Help),
        "export" => return export_request(args),
        "apply" => return apply_request(args),
        "undo" => return undo_request(args),
        "folder" => return folder_request(args),
        "own-files" => return own_request(args),
        "step" => return step_request(args),
        "steps" => {
            return match (args.next(), args.next()) {
                (text, None) => Ok(Request::Steps(text.as_deref().map(number).transpose()?)),
                _ => Err(Fail::usage("steps takes the number of a setup, or nothing.").into()),
            };
        }
        "restore" => {
            return match (args.next(), args.next()) {
                (Some(text), None) => Ok(Request::Restore(number(&text)?)),
                _ => Err(Fail::usage("restore takes the number of a setup.").into()),
            };
        }
        "session-end" => {
            return match (args.next().as_deref(), args.next()) {
                (Some("compositor" | "shell"), None) => Ok(Request::SessionEnd),
                _ => Err(Fail::usage("session-end takes compositor or shell.").into()),
            };
        }
        "show" => Request::Show,
        "diff" => Request::Diff,
        "check" => Request::Check,
        "read-in" => |path| Request::ReadIn(path, false),
        "read-stopped" => |path| Request::ReadIn(path, true),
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
    andromeda_setup::utc(seconds).parse().context("the clock")
}

fn count_lines(counts: &BTreeMap<Part, Count>) -> Vec<String> {
    let plural = |n: usize, word: &str| format!("{n} {word}{}", if n == 1 { "" } else { "s" });
    counts
        .iter()
        .map(|(part, count)| {
            let word = if *part == Part::Apps { "app" } else { "setting" };
            let mut line = format!("{}: {}", part.title(), plural(count.settings, word));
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
    if !request.dry_run && request.folder.is_none() && !request.force && target.symlink_metadata().is_ok() {
        let message = format!("{} already exists.", target.display());
        return Err(Fail::new("exists", message, "Add --force to replace it.").into());
    }
    let mut pictures = Pictures::new(&dirs.home);
    if filter::secret(&request.name) || pictures.home().found_in(&request.name) {
        return Err(Fail::usage("The name looks like a password or names your home folder.").into());
    }
    let owners = gather::owners(gather::OWNER_LIMIT, None)?;
    let disk = Disk::default();
    let mut here = gather::inputs(&owners, &dirs, &scopes, &disk, &request.parts, Some(&target))?;
    gather::outside(&System, &request.parts, &mut here)?;
    let options = Options { parts: request.parts.clone(), name: request.name.clone(), created: Some(now()?) };
    let (setup, left) = build(&scopes, &here, &options, &mut pictures);
    let folder = request.folder.is_some();
    let (bytes, edited) = match (folder, request.dry_run) {
        (false, false) => (file::write_tar(&setup, &target, request.force)?, Vec::new()),
        (false, true) => (file::tar_size(&setup)?, Vec::new()),
        (true, dry_run) => {
            let written = if dry_run {
                file::folder_preview(&setup, &target)?
            } else {
                file::write_folder(&setup, &target, request.force)?
            };
            (written.bytes, written.edited)
        }
    };
    let counts = count(&scopes, &setup);
    let images = setup.files.keys().filter(|name| name.starts_with("images/")).count();
    let (saved, replaced) = if request.dry_run {
        ("This would save", "Would replace your changes")
    } else {
        ("Saved", "Replaced your changes")
    };
    let mut text = vec![format!("{saved} {}", target.display())];
    text.extend(count_lines(&counts));
    text.push(format!("Pictures: {images}. Size: {}.", size(bytes)));
    text.extend(left_out_lines(&left));
    text.extend(edited.iter().map(|name| format!("{replaced}: {name}")));
    let mut data = json!({
        "path": target,
        "parts": counts,
        "left_out": left,
        "images": images,
        "bytes": bytes,
        "edited": edited,
    });
    if request.dry_run {
        for (part, members) in members(&scopes, &setup) {
            data["parts"][part.name()]["paths"] = json!(members);
        }
        // The commands are listed also when their part is not taken. Your own files are only what you listed, so
        // they are read with their part alone.
        let all: BTreeSet<Part> = Part::ALL.into_iter().filter(|&part| part != Part::Files).collect();
        let everything = gather::inputs(&owners, &dirs, &scopes, &disk, &all, Some(&target))?;
        let options = Options { parts: all, ..options };
        let (everything, _) = build(&scopes, &everything, &options, &mut pictures);
        let commands = command_units(&scopes, &everything.trees, &everything);
        let commands: Vec<Json> =
            commands.iter().map(|c| json!({ "owner": c.owner, "path": c.path, "text": c.text })).collect();
        data["commands"] = json!(commands);
    }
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
            if part == Part::Apps {
                return format!("{}: {} is not installed here", part.title(), d.path);
            }
            format!("{}: {} {}: file {}, here {}", part.title(), d.owner, d.path, side(&d.file), side(&d.here))
        })
        .collect();
    if lines.is_empty() {
        lines.push("This desktop matches the setup.".to_owned());
    }
    for (list, names) in comparison.extra.iter().flat_map(Apps::lists).filter(|(_, names)| !names.is_empty()) {
        let names: Vec<&str> = names.iter().map(String::as_str).collect();
        lines.push(format!("Installed here, not in the setup ({list}): {}", names.join(" ")));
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
    let owners = gather::owners(gather::OWNER_LIMIT, None)?;
    let disk = Disk::default();
    // Your own files are compared by the paths the file names, so this computer's list plays no part.
    let listed: BTreeSet<Part> = all.iter().copied().filter(|&part| part != Part::Files).collect();
    let mut here = gather::inputs(&owners, &dirs, &scopes, &disk, &listed, None)?;
    let mut options = Options { parts: all, name: String::new(), created: None };
    let mut pictures = Pictures::new(&dirs.home);
    // The file's parts are unknown until it is read, so every picture any part names is read now.
    drop(build(&scopes, &here, &options, &mut pictures));
    pictures.seal();
    // Read as `apply` reads it: the compositor cannot be asked for its spellings from inside the sandbox.
    let mut setup = System.read(path, false)?;
    let forms = plan::forms(plan::shortcuts(&setup), |keys| System.chords(keys))?;
    plan::respell(&mut setup, &forms);
    options.parts.clone_from(&setup.head.parts);
    if setup.head.parts.contains(&Part::Files) {
        let names = setup.files.keys().filter_map(|name| name.strip_prefix(own::PREFIX));
        let found = gather::own(&disk, &dirs, names.map(str::to_owned).collect(), None, true)?;
        found.add_to(&mut here)?;
        // The entries are the file's, not the single paths that were just read.
        here.own.clone_from(&setup.head.own);
    }
    let (here, _) = build(&scopes, &here, &options, &mut pictures);
    let mut comparison = compare(&scopes, &setup, &here);
    beyond(&System, &setup, !check, &mut comparison)?;
    let mut data = serde_json::to_value(&comparison)?;
    data["edited"] = json!(setup.edited);
    let mut text = difference_lines(&comparison);
    text.extend(edited_lines(&setup.edited));
    let mut reply = Reply::new(data, text);
    let count = comparison.differences().count();
    if check && count > 0 {
        let named: Vec<String> =
            comparison.differences().take(20).map(|(_, d)| format!("{} {}", d.owner, d.path)).collect();
        let message = format!("Differences from the setup: {count} ({})", named.join(", "));
        reply.fail = Some(Fail::new("drift", message, "andromeda-setup diff shows both values."));
    }
    Ok(reply)
}

fn report_lines(report: &Report, dry_run: bool) -> Vec<String> {
    let mut lines = vec![match (report.number, dry_run) {
        (None, _) => "Nothing changes.".to_owned(),
        (Some(_), true) => "This would change:".to_owned(),
        (Some(number), false) => format!("Setup {number} is in use."),
    }];
    if report.timed && !dry_run {
        lines.push(format!("It goes back by itself in {RETURN_AFTER} seconds unless you run andromeda-setup keep."));
    }
    for (part, count) in report.parts.iter().filter(|(part, _)| **part != Part::Apps) {
        let mut line = format!("{}: {} changes", part.title(), count.changes);
        if count.defaults > 0 {
            line = format!("{line}, {} from changed defaults", count.defaults);
        }
        lines.push(line);
    }
    let side = |value: &Option<Json>| value.as_ref().map_or_else(|| "nothing".to_owned(), Json::to_string);
    let changes = report.changes.iter();
    lines.extend(changes.map(|c| format!("{} {}: {} -> {}", c.owner, c.path, side(&c.old), side(&c.new))));
    for command in &report.commands {
        let taken = if command.taken { "taken" } else { "not taken" };
        lines.push(format!("Command ({taken}) {} {}: {}", command.owner, command.path, command.text));
    }
    lines.extend(left_out_lines(&report.left_out));
    lines.extend(report.not_applied.iter().map(|d| {
        format!("Came out otherwise: {} {}: file {}, here {}", d.owner, d.path, side(&d.file), side(&d.here))
    }));
    if let Some(apps) = &report.apps {
        for (list, names) in apps {
            let missing: Vec<&str> = names.iter().filter(|app| app.missing).map(|app| app.name.as_str()).collect();
            if !missing.is_empty() {
                lines.push(format!("Apps not installed here ({list}): {}", missing.join(" ")));
            }
        }
    }
    if !report.stays.is_empty() {
        let names: Vec<&str> = report.stays.iter().map(String::as_str).collect();
        lines.push(format!("Apps that stay installed: {}", names.join(" ")));
    }
    if report.skipped > 0 {
        lines.push(format!("Steps that no longer run: {}", report.skipped));
    }
    lines.extend(edited_lines(&report.edited));
    lines
}

fn step_reply(list: &StepList, heading: Option<String>) -> Result<Reply> {
    let mut text: Vec<String> = heading.into_iter().collect();
    text.extend(list.steps.iter().map(steps::View::line));
    text.extend(list.lines.iter().cloned());
    Ok(Reply::new(serde_json::to_value(list)?, text))
}

fn report_reply(report: &Report, dry_run: bool) -> Result<Reply> {
    Ok(Reply::new(serde_json::to_value(report)?, report_lines(report, dry_run)))
}

fn undone_lines(undone: &Undone) -> Vec<String> {
    let Some(number) = undone.number else { return vec!["Nothing to undo.".to_owned()] };
    let mut lines = vec![format!("Setup {number} is undone.")];
    let since = undone.changed_since.iter();
    lines.extend(since.map(|s| match &s.path {
        Some(path) => format!("Changed since the import: {} {path}", s.file),
        None => format!("Changed since the import: {}", s.file),
    }));
    lines
}

fn status_lines(status: &Status) -> Vec<String> {
    let Some(path) = &status.path else { return vec!["No folder is kept up to date.".to_owned()] };
    let parts: Vec<&str> = status.parts.iter().map(|part| part.title()).collect();
    let mut lines = vec![format!("{} is kept up to date: {}", path.display(), parts.join(", "))];
    lines.extend(status.outside.iter().map(|name| format!("Changed by something else: {name}")));
    lines.extend(status.error.as_ref().map(|error| error.message.clone()));
    lines
}

fn folder(setups: &Setups<'_>, request: &Folder) -> Result<Reply> {
    match request {
        Folder::Set(path, chosen) => {
            let path = std::path::absolute(path)?;
            let outside = setups.folder_set(&path, chosen.clone())?;
            let line = if outside {
                format!("{} already holds a setup; nothing was written there.", path.display())
            } else {
                format!("{} is kept up to date.", path.display())
            };
            Ok(Reply::new(json!({ "path": path, "parts": chosen, "outside": outside }), vec![line]))
        }
        Folder::Off => {
            setups.folder_off()?;
            Ok(Reply::new(json!({}), vec!["No folder is kept up to date.".to_owned()]))
        }
        Folder::Write { force } => {
            let wrote = setups.folder_write(*force)?;
            let line = match wrote {
                Wrote::Written => "The folder is written.",
                Wrote::Same => "The folder is up to date.",
                Wrote::Off => "No folder is kept up to date.",
                Wrote::Waiting => "A setup waits to be kept; nothing was written.",
                Wrote::Outside => "The folder was changed by something else; nothing was written.",
            };
            Ok(Reply::new(json!({ "wrote": wrote }), vec![line.to_owned()]))
        }
        Folder::Status => {
            let status = setups.folder_status()?;
            Ok(Reply::new(serde_json::to_value(&status)?, status_lines(&status)))
        }
        Folder::Take => {
            setups.folder_take()?;
            Ok(Reply::new(json!({}), vec!["What is in the folder now is taken as yours.".to_owned()]))
        }
    }
}

fn own_files(setups: &Setups<'_>, request: &OwnFiles) -> Result<Reply> {
    let cwd = || std::env::current_dir().context("the current folder");
    match request {
        OwnFiles::List => {}
        OwnFiles::Add(path) => setups.own_add(&cwd()?, path)?,
        OwnFiles::Remove(path) => setups.own_remove(&cwd()?, path)?,
    }
    // Every command answers with the list as it now is.
    let listing = setups.own_list()?;
    let mut text: Vec<String> = listing
        .entries
        .iter()
        .map(|entry| format!("{} ({} files, {})", entry.path, entry.files, size(entry.bytes)))
        .collect();
    text.extend(left_out_lines(&listing.left_out));
    Ok(Reply::new(serde_json::to_value(&listing)?, text))
}

/// `apply` and everything that works on the setup folders.
fn switch(request: &Request) -> Result<Reply> {
    let dirs = Dirs::from_env()?;
    let scopes = Scopes::load()?;
    let (disk, host) = (Disk::default(), System);
    let setups = Setups::new(&scopes, &dirs, &disk, &host);
    match request {
        Request::Apply(path, options) => report_reply(&setups.apply(path, options)?, options.dry_run),
        Request::Restore(number) => report_reply(&setups.restore(*number)?, false),
        Request::Keep => {
            let kept = setups.keep()?;
            let heading = format!("Setup {} is kept.", kept.number);
            step_reply(&kept, Some(heading))
        }
        Request::Steps(number) => step_reply(&setups.steps(*number)?, None),
        Request::Step(number, id, event) => step_reply(&setups.step(*number, *id, event.clone())?, None),
        Request::Undo { keep_changes, only } => {
            let undone = setups.undo(*keep_changes, *only)?;
            Ok(Reply::new(serde_json::to_value(&undone)?, undone_lines(&undone)))
        }
        Request::List => {
            let listed = setups.list()?;
            let line = |s: &andromeda_setup::switch::Listed| {
                let day = |seconds| {
                    let date = andromeda_setup::utc(seconds);
                    date.split('T').next().unwrap_or_default().to_owned()
                };
                match s.from {
                    Origin::Restore { applied, .. } => {
                        format!("Before restoring the setup from {}, {}", day(applied), day(s.applied))
                    }
                    Origin::Import(()) => format!("Before importing {}, {}", s.name, day(s.applied)),
                }
            };
            let text = listed.iter().map(line).collect();
            Ok(Reply::new(serde_json::to_value(&listed)?, text))
        }
        Request::Recover => {
            setups.recover()?;
            Ok(Reply::new(json!({}), Vec::new()))
        }
        Request::SessionEnd => {
            let result = std::env::var("SERVICE_RESULT").unwrap_or_default();
            let undone = setups.session_end(&result)?;
            let text = undone.map(|number| format!("Setup {number} is undone.")).into_iter().collect();
            Ok(Reply::new(json!({ "undone": undone }), text))
        }
        Request::Folder(request) => folder(&setups, request),
        Request::OwnFiles(request) => own_files(&setups, request),
        Request::Help
        | Request::Export(_)
        | Request::Show(_)
        | Request::Diff(_)
        | Request::Check(_)
        | Request::ReadIn(..) => anyhow::bail!("not a setup change"),
    }
}

fn run(request: &Request) -> Result<Reply> {
    match request {
        Request::Help => Ok(Reply::new(json!({ "usage": USAGE }), USAGE.lines().map(str::to_owned).collect())),
        Request::Export(request) => export(request),
        Request::Show(path) => show(path),
        Request::Diff(path) => diff(path, false),
        Request::Check(path) => diff(path, true),
        Request::Apply(..)
        | Request::Keep
        | Request::Undo { .. }
        | Request::Restore(_)
        | Request::List
        | Request::Steps(_)
        | Request::Step(..)
        | Request::Recover
        | Request::SessionEnd
        | Request::Folder(_)
        | Request::OwnFiles(_) => switch(request),
        Request::ReadIn(..) => anyhow::bail!("the reader answers on its own"),
    }
}

/// Reads a setup in the sandbox and passes it to the `apply` that started this process.
fn read_in(path: &Path, stopped: bool) -> Result<()> {
    let scopes = Scopes::load()?;
    let input = file::open(path)?;
    sandbox()?;
    let read = if stopped { file::read_stopped } else { file::read_whole };
    let setup = read(input, &scopes)?;
    let mut out = io::BufWriter::new(io::stdout().lock());
    file::send(&setup, &mut out)?;
    out.flush()?;
    Ok(())
}

/// A setup from someone else must not be able to steer the terminal.
fn printable(line: &str) -> String {
    line.chars().map(|c| if c.is_control() { '?' } else { c }).collect()
}

fn print(json: bool, outcome: Result<Reply>) -> ExitCode {
    let mut stdout = io::stdout().lock();
    let (data, text, fail) = match outcome {
        Ok(reply) => (reply.data, reply.text, reply.fail),
        Err(error) => (Json::Null, Vec::new(), Some(Fail::of(error))),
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
    match request(&args) {
        // Its output is for `apply`: the setup, or the error as JSON.
        Ok(Request::ReadIn(path, stopped)) => match read_in(&path, stopped) {
            Ok(()) => ExitCode::SUCCESS,
            Err(error) => print(true, Err(error)),
        },
        request => print(json, request.and_then(|request| run(&request))),
    }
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
    fn a_step_takes_a_message_only_when_it_failed() {
        let failed = Request::Step(3, Id::Packages, Event::Fail("no network".into()));
        assert_eq!(
            request(&["step", "3", "packages", "failed", "--message", "no network"].map(String::from)).ok(),
            Some(failed)
        );
        assert_eq!(parsed("steps").ok(), Some(Request::Steps(None)));
        assert_eq!(parsed("steps 2").ok(), Some(Request::Steps(Some(2))));
        for args in
            ["step 3 packages done --message x", "step 3 apps done", "step 3 packages paused", "step x packages done"]
        {
            let fail = parsed(args).unwrap_err().downcast::<Fail>().unwrap();
            assert_eq!(fail.exit, 2, "{args}");
        }
    }

    #[test]
    fn export_takes_this_computer_and_commands_only_when_named() {
        assert_eq!(exported("export").parts, Part::EXPORT.into_iter().collect());
        assert!(!exported("export").parts.contains(&Part::Machine));
        assert_eq!(exported("export --parts all").parts, Part::ALL.into_iter().collect());
        assert_eq!(exported("export --parts machine,command").parts, [Part::Machine, Part::Command].into());
    }

    #[test]
    fn wrong_arguments_are_usage_errors() {
        for args in [
            "export --parts never",
            "export a b",
            "export --folder d f",
            "show",
            "check a b",
            "apply",
            "apply a b",
            "apply a --pictures d",
            "apply a --command hooks",
            "keep 1",
            "restore x",
            "session-end greeter",
            "undo --if-not-kept",
        ] {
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
