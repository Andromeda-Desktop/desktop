//! Adds our hook to an agent's user config, or takes it out, keeping every other entry.
//! codex: hooks.json {"hooks": {Event: [{"hooks": [{type, command, timeout}]}]}} (the codex 0.167 TUI listed such a
//! file). agy: hooks.json {name: {Event: [{type, command, timeout}]}} (agy 1.5.20 loaded such a file). opencode: a
//! plugin file that re-exports the installed plugin.
use serde_json::{Map, Value, json};

const CODEX_EVENTS: [&str; 5] = ["UserPromptSubmit", "PreToolUse", "PermissionRequest", "PostToolUse", "Stop"];
const AGY_EVENTS: [&str; 2] = ["PreInvocation", "Stop"];
const AGY_NAME: &str = "andromeda-terminal";
/// The first line of every opencode plugin file we write.
pub const OPENCODE_MARK: &str = "// Andromeda Terminal chat for opencode";
const OPENCODE_PLUGIN: &str = include_str!("../../data/opencode-andromeda.js.in");

/// Foreign: a file or entry at our place that we did not write, or a file we cannot parse; we never change it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Status {
    Missing,
    Installed,
    Stale,
    Foreign,
}

impl Status {
    pub fn name(self) -> &'static str {
        match self {
            Status::Missing => "missing",
            Status::Installed => "installed",
            Status::Stale => "stale",
            Status::Foreign => "foreign",
        }
    }
}

fn shell_quote(s: &str) -> String {
    let plain = !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || "/._+-:@%,=".contains(c));
    if plain { s.into() } else { format!("'{}'", s.replace('\'', r"'\''")) }
}

fn words(command: &str) -> Vec<String> {
    let mut words = Vec::new();
    let mut chars = command.chars().peekable();
    loop {
        while chars.next_if(|c| c.is_whitespace()).is_some() {}
        if chars.peek().is_none() {
            return words;
        }
        let mut word = String::new();
        while let Some(c) = chars.next() {
            match c {
                '\'' => word.extend(chars.by_ref().take_while(|&c| c != '\'')),
                '"' => {
                    while let Some(c) = chars.next() {
                        match c {
                            '"' => break,
                            '\\' => word.extend(chars.next()),
                            c => word.push(c),
                        }
                    }
                }
                '\\' => word.extend(chars.next()),
                c if c.is_whitespace() => break,
                c => word.push(c),
            }
        }
        words.push(word);
    }
}

fn assignment(word: &str) -> bool {
    word.split_once('=').is_some_and(|(name, _)| {
        name.chars().next().is_some_and(|c| c.is_ascii_alphabetic() || c == '_')
            && name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
    })
}

// The program a shell command runs, past `env`, `exec`, their options and NAME=value words.
fn program(command: &str) -> Option<String> {
    let mut words = words(command).into_iter();
    while let Some(word) = words.next() {
        match word.as_str() {
            "-u" | "-C" | "--unset" | "--chdir" => drop(words.next()),
            w if w == "env" || w == "exec" || w.starts_with('-') || assignment(w) => {}
            _ => return Some(word),
        }
    }
    None
}

fn ours(handler: &Value) -> bool {
    handler
        .get("command")
        .and_then(Value::as_str)
        .and_then(program)
        .is_some_and(|p| p.rsplit('/').next() == Some("andromeda-term-hook"))
}

fn object(file: Option<Value>) -> Result<Map<String, Value>, String> {
    match file {
        None => Ok(Map::new()),
        Some(Value::Object(map)) => Ok(map),
        Some(_) => Err("the file is not a JSON object".into()),
    }
}

fn codex_handler(event: &str, exe: &str) -> Value {
    let mut handler = json!({ "type": "command", "command": format!("{} --agent codex", shell_quote(exe)) });
    if event == "PermissionRequest" {
        handler["timeout"] = json!(3600);
    }
    handler
}

fn codex_events(top: &Map<String, Value>) -> Result<Option<&Map<String, Value>>, String> {
    top.get("hooks").map(|h| h.as_object().ok_or("\"hooks\" is not an object".to_string())).transpose()
}

/// codex's file without our handlers; a group or event that only held ours goes.
pub fn codex_remove(file: Option<Value>) -> Result<Value, String> {
    let mut top = object(file)?;
    let Some(hooks) = top.get_mut("hooks") else { return Ok(Value::Object(top)) };
    let hooks = hooks.as_object_mut().ok_or("\"hooks\" is not an object")?;
    let mut emptied = Vec::new();
    for (event, groups) in hooks.iter_mut() {
        let groups = groups.as_array_mut().ok_or("an event is not a list")?;
        let before = groups.len();
        groups.retain_mut(|g| {
            let Some(handlers) = g.get_mut("hooks").and_then(Value::as_array_mut) else { return true };
            let had = handlers.len();
            handlers.retain(|h| !ours(h));
            had == handlers.len() || !handlers.is_empty()
        });
        if groups.is_empty() && before > 0 {
            emptied.push(event.clone());
        }
    }
    for event in emptied {
        hooks.remove(&event);
    }
    Ok(Value::Object(top))
}

pub fn codex_add(file: Option<Value>, exe: &str) -> Result<Value, String> {
    let mut top = object(Some(codex_remove(file)?))?;
    let hooks = top.entry("hooks").or_insert_with(|| json!({})).as_object_mut().ok_or("\"hooks\" is not an object")?;
    for event in CODEX_EVENTS {
        let groups = hooks.entry(event).or_insert_with(|| json!([])).as_array_mut().ok_or("an event is not a list")?;
        groups.push(json!({ "hooks": [codex_handler(event, exe)] }));
    }
    Ok(Value::Object(top))
}

pub fn codex_status(file: Option<Value>, exe: &str) -> Status {
    let Ok(top) = object(file) else { return Status::Foreign };
    let Ok(events) = codex_events(&top) else { return Status::Foreign };
    let mut found: Vec<(&str, &Value)> = Vec::new();
    for (event, groups) in events.into_iter().flatten() {
        let Some(groups) = groups.as_array() else { return Status::Foreign };
        for group in groups {
            let Some(handlers) = group.get("hooks").and_then(Value::as_array) else { continue };
            for handler in handlers.iter().filter(|h| ours(h)) {
                // A group with a matcher or other keys narrows our handler: that is not what we wrote.
                if group.as_object().is_some_and(|g| g.len() != 1) {
                    return Status::Stale;
                }
                found.push((event.as_str(), handler));
            }
        }
    }
    if found.is_empty() {
        return Status::Missing;
    }
    let expected: Vec<(&str, Value)> = CODEX_EVENTS.iter().map(|&e| (e, codex_handler(e, exe))).collect();
    found.sort_by_key(|&(e, _)| e);
    let mut expected_sorted: Vec<(&str, &Value)> = expected.iter().map(|(e, h)| (*e, h)).collect();
    expected_sorted.sort_by_key(|&(e, _)| e);
    if found == expected_sorted { Status::Installed } else { Status::Stale }
}

fn agy_entry(exe: &str) -> Value {
    let handler = json!([{ "type": "command", "command": format!("{} --agent agy", shell_quote(exe)), "timeout": 10 }]);
    Value::Object(AGY_EVENTS.iter().map(|e| (e.to_string(), handler.clone())).collect())
}

fn agy_entry_ours(entry: &Value) -> bool {
    entry.as_object().is_some_and(|events| {
        events.values().filter_map(Value::as_array).flatten().any(ours)
    })
}

pub fn agy_remove(file: Option<Value>) -> Result<Value, String> {
    let mut top = object(file)?;
    match top.get(AGY_NAME) {
        Some(entry) if !agy_entry_ours(entry) => return Err(format!("\"{AGY_NAME}\" is not ours: left as it is")),
        Some(_) => drop(top.remove(AGY_NAME)),
        None => {}
    }
    Ok(Value::Object(top))
}

pub fn agy_add(file: Option<Value>, exe: &str) -> Result<Value, String> {
    let mut top = object(Some(agy_remove(file)?))?;
    top.insert(AGY_NAME.into(), agy_entry(exe));
    Ok(Value::Object(top))
}

pub fn agy_status(file: Option<Value>, exe: &str) -> Status {
    let Ok(top) = object(file) else { return Status::Foreign };
    match top.get(AGY_NAME) {
        None => Status::Missing,
        Some(entry) if !agy_entry_ours(entry) => Status::Foreign,
        Some(entry) if *entry == agy_entry(exe) => Status::Installed,
        Some(_) => Status::Stale,
    }
}

/// `installed`: the path of the plugin that the package installs; without it (a cargo build) the file holds the
/// whole plugin.
pub fn opencode_plugin(installed: Option<&str>, exe: &str) -> String {
    match installed {
        Some(path) => format!("{OPENCODE_MARK}: the installed plugin.\nexport * from {};\n", Value::from(path)),
        None => OPENCODE_PLUGIN.replace("@hook@", &Value::from(exe).to_string()),
    }
}

pub fn opencode_status(file: Option<&str>, expected: &str) -> Status {
    match file {
        None => Status::Missing,
        Some(text) if !text.starts_with(OPENCODE_MARK) => Status::Foreign,
        Some(text) if text == expected => Status::Installed,
        Some(_) => Status::Stale,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const EXE: &str = "/usr/lib/andromeda/andromeda-term-hook";

    // The user's own hooks stay through add and remove, also a user handler in the same group as ours; a second add
    // does not double ours, an add from another install path replaces the old entry, and ours under a matcher is stale.
    #[test]
    fn codex_keeps_the_users_hooks() {
        let user = json!({ "hooks": {
            "PreToolUse": [{ "matcher": "^Bash$", "hooks": [{ "type": "command", "command": "lint.sh" }] }],
            "Stop": [{ "hooks": [{ "type": "command", "command": "notify.sh" }] }],
            "Empty": [],
        }, "x": 1 });
        let old = "/opt/my tools/andromeda-term-hook";
        let mut once = codex_add(Some(user.clone()), old).unwrap();
        assert_eq!(once["hooks"]["Stop"][1]["hooks"][0]["command"], "'/opt/my tools/andromeda-term-hook' --agent codex");
        assert_eq!(codex_status(Some(once.clone()), old), Status::Installed);
        assert_eq!(codex_status(Some(once.clone()), EXE), Status::Stale);
        once["hooks"]["Stop"][0]["hooks"].as_array_mut().unwrap().push(json!({ "type": "command", "command": format!("{EXE} --agent codex") }));
        let twice = codex_add(Some(once), EXE).unwrap();
        assert_eq!(twice["hooks"]["PreToolUse"].as_array().unwrap().len(), 2);
        assert_eq!(twice["hooks"]["Stop"][0]["hooks"], user["hooks"]["Stop"][0]["hooks"]);
        assert_eq!(twice["hooks"]["PreToolUse"][1]["hooks"][0]["command"], format!("{EXE} --agent codex"));
        assert_eq!(twice["hooks"]["PermissionRequest"][0]["hooks"][0]["timeout"], 3600);
        assert_eq!(codex_status(Some(twice.clone()), EXE), Status::Installed);
        let mut narrowed = twice.clone();
        narrowed["hooks"]["PreToolUse"][1]["matcher"] = json!("^Bash$");
        assert_eq!(codex_status(Some(narrowed.clone()), EXE), Status::Stale);
        assert_eq!(codex_status(Some(codex_add(Some(narrowed), EXE).unwrap()), EXE), Status::Installed);
        let removed = codex_remove(Some(twice)).unwrap();
        assert_eq!(removed, user);
        assert_eq!(codex_status(Some(removed), EXE), Status::Missing);
    }

    #[test]
    fn agy_keeps_the_users_hooks() {
        let user = json!({ "mine": { "Stop": [{ "type": "command", "command": "notify.sh" }] } });
        let added = agy_add(Some(agy_add(Some(user.clone()), "/old/andromeda-term-hook").unwrap()), EXE).unwrap();
        assert_eq!(added["andromeda-terminal"]["Stop"][0]["command"], format!("{EXE} --agent agy"));
        assert_eq!(added["mine"], user["mine"]);
        assert_eq!(agy_status(Some(added.clone()), EXE), Status::Installed);
        assert_eq!(agy_status(Some(added.clone()), "/old/andromeda-term-hook"), Status::Stale);
        assert_eq!(agy_remove(Some(added)).unwrap(), user);
    }

    // A file that is not an object, or an entry under our name that is not ours, is refused, never replaced.
    #[test]
    fn a_foreign_file_is_refused() {
        assert!(codex_add(Some(json!([1])), EXE).is_err());
        assert!(codex_add(Some(json!({ "hooks": [] })), EXE).is_err());
        assert_eq!(codex_status(Some(json!({ "hooks": [] })), EXE), Status::Foreign);
        assert!(agy_add(Some(json!("x")), EXE).is_err());
        let theirs = json!({ AGY_NAME: { "Stop": [{ "type": "command", "command": "theirs.sh" }] } });
        assert!(agy_add(Some(theirs.clone()), EXE).is_err());
        assert!(agy_remove(Some(theirs.clone())).is_err());
        assert_eq!(agy_status(Some(theirs), EXE), Status::Foreign);
    }

    // A quoted or env-wrapped path is still ours, and a program that only ends in our name is not.
    #[test]
    fn ours_reads_the_quoted_program() {
        let cmd = |c: &str| json!({ "command": c });
        assert!(ours(&cmd(&format!("{} --agent codex", shell_quote("/it's here/andromeda-term-hook")))));
        assert!(ours(&cmd("\"/a b/andromeda-term-hook\" --agent agy")));
        assert!(!ours(&cmd("/bin/not-andromeda-term-hook --agent codex")));
        assert!(!ours(&cmd("notify.sh /usr/lib/andromeda-term-hook")));
        assert!(ours(&cmd("env -u X RUST_LOG=debug /usr/lib/andromeda-term-hook --agent codex")));
        assert!(ours(&cmd("exec andromeda-term-hook --agent codex")));
        assert!(!ours(&cmd("")));
    }

    #[test]
    fn the_plugin_names_this_hook() {
        let embedded = opencode_plugin(None, "/a \"b\"/andromeda-term-hook");
        assert!(embedded.starts_with(OPENCODE_MARK));
        assert!(embedded.contains(r#"spawn("/a \"b\"/andromeda-term-hook", ["#));
        let reexport = opencode_plugin(Some("/usr/share/andromeda/terminal/opencode-andromeda.js"), EXE);
        assert_eq!(opencode_status(Some(&reexport), &reexport), Status::Installed);
        assert_eq!(opencode_status(Some(&embedded), &reexport), Status::Stale);
        assert_eq!(opencode_status(Some("export default {}"), &reexport), Status::Foreign);
    }
}
