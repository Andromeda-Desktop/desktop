//! Maps Claude Code hook events to ptyd chat posts, and a viewer's choice back to a PermissionRequest decision.
//! Event fields: code.claude.com/docs/en/hooks; claude 2.1.332 sent them as in tests/fixtures.
use andromeda_ptyd::chat::MAX_CHOICES;
use andromeda_ptyd::proto::ChatPost;
use serde_json::{Value, json};

#[derive(Debug, PartialEq)]
pub enum Action {
    /// The event has no chat item.
    Nothing,
    Post(ChatPost),
    /// A PermissionRequest: the hook waits for the answer. Choice 0 allows, choice i in 1..=suggestions.len()
    /// allows with suggestion i-1, the last choice denies.
    Ask { post: ChatPost, suggestions: Vec<Value> },
}

pub fn map(event: &Value) -> Action {
    let s = |k: &str| event.get(k).and_then(Value::as_str);
    let Some(name) = s("hook_event_name") else { return Action::Nothing };
    let tool = s("tool_name").unwrap_or_default();
    let input = event.get("tool_input").unwrap_or(&Value::Null);
    match name {
        "UserPromptSubmit" => match s("prompt") {
            Some(text) => Action::Post(ChatPost::User { text: text.into() }),
            None => Action::Nothing,
        },
        "MessageDisplay" => match (s("message_id"), s("delta")) {
            (Some(key), Some(delta)) => Action::Post(ChatPost::Text {
                key: key.into(),
                delta: delta.into(),
                done: event.get("final").and_then(Value::as_bool).unwrap_or(false),
            }),
            _ => Action::Nothing,
        },
        "PreToolUse" => match s("tool_use_id") {
            Some(key) => Action::Post(ChatPost::ToolStart { key: key.into(), tool: tool.into(), object: object(tool, input) }),
            None => Action::Nothing,
        },
        "PostToolUse" | "PostToolUseFailure" => match s("tool_use_id") {
            Some(key) => Action::Post(ChatPost::ToolEnd {
                key: key.into(),
                ok: name == "PostToolUse",
                duration_ms: event.get("duration_ms").and_then(Value::as_u64).unwrap_or(0),
            }),
            None => Action::Nothing,
        },
        "Stop" | "StopFailure" => Action::Post(ChatPost::TurnEnd),
        "PermissionRequest" => {
            let mut suggestions =
                event.get("permission_suggestions").and_then(Value::as_array).cloned().unwrap_or_default();
            // The holder keeps MAX_CHOICES choices; Yes and No must stay.
            suggestions.truncate(MAX_CHOICES - 2);
            let mut choices = vec!["Yes".to_string()];
            choices.extend(suggestions.iter().map(label));
            choices.push("No".into());
            let detail = serde_json::to_string_pretty(input).unwrap_or_default();
            let post = ChatPost::Ask { tool: tool.into(), object: object(tool, input), detail, choices };
            Action::Ask { post, suggestions }
        }
        _ => Action::Nothing,
    }
}

/// What the tool works on; PreToolUse and PermissionRequest must give the same string, since the holder binds an
/// ask to the running tool with the same tool and object. Other tools (MCP, Task) use their whole input, so two
/// parallel calls with other arguments stay apart.
fn object(tool: &str, input: &Value) -> String {
    let key = match tool {
        "Bash" => "command",
        "Read" | "Edit" | "MultiEdit" | "Write" => "file_path",
        "NotebookEdit" => "notebook_path",
        "Grep" | "Glob" => "pattern",
        "WebFetch" => "url",
        "WebSearch" => "query",
        _ => return input.to_string(),
    };
    match input.get(key).and_then(Value::as_str) {
        Some(object) => object.into(),
        None => input.to_string(),
    }
}

fn label(suggestion: &Value) -> String {
    let list = |k: &str| {
        let items = suggestion.get(k).and_then(Value::as_array).map(Vec::as_slice).unwrap_or_default();
        items.iter().map(|v| v.as_str().map(str::to_string).unwrap_or_else(|| rule(v))).collect::<Vec<_>>().join(", ")
    };
    match suggestion.get("type").and_then(Value::as_str).unwrap_or_default() {
        "addDirectories" => format!("Yes, allow access to {}", list("directories")),
        "setMode" => format!("Yes, and switch to {} mode", suggestion.get("mode").and_then(Value::as_str).unwrap_or("?")),
        "addRules" | "replaceRules" => format!("Yes, always allow {}", list("rules")),
        other => format!("Yes, and {other}"),
    }
}

fn rule(v: &Value) -> String {
    let tool = v.get("toolName").and_then(Value::as_str).unwrap_or("?");
    match v.get("ruleContent").and_then(Value::as_str) {
        Some(content) => format!("{tool}({content})"),
        None => tool.into(),
    }
}

/// The hook's stdout for a viewer's choice; None for a choice outside the list.
pub fn decision(choice: u32, suggestions: &[Value]) -> Option<String> {
    let choice = choice as usize;
    let decision = if choice == 0 {
        json!({ "behavior": "allow" })
    } else if choice <= suggestions.len() {
        json!({ "behavior": "allow", "updatedPermissions": [suggestions[choice - 1]] })
    } else if choice == suggestions.len() + 1 {
        json!({ "behavior": "deny", "message": "The user denied this on another device." })
    } else {
        return None;
    };
    Some(json!({ "hookSpecificOutput": { "hookEventName": "PermissionRequest", "decision": decision } }).to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture(name: &str) -> Value {
        let path = format!("{}/tests/fixtures/{name}.json", env!("CARGO_MANIFEST_DIR"));
        serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap()
    }

    #[test]
    fn a_permission_ask_binds_to_its_tool_and_offers_each_suggestion() {
        let Action::Post(ChatPost::ToolStart { tool, object: started, .. }) = map(&fixture("pre_tool_use")) else {
            panic!("no tool start")
        };
        let Action::Ask { post: ChatPost::Ask { tool: asked, object, choices, .. }, suggestions } =
            map(&fixture("permission_request"))
        else {
            panic!("no ask")
        };
        assert_eq!((asked, &object), (tool, &started));
        assert_eq!(object, "touch probe-file");
        assert_eq!(choices.len(), suggestions.len() + 2);
        assert_eq!(choices[1], "Yes, allow access to /data/desktop/.agent/scratch/hook-probe/work");
        assert_eq!(choices[2], "Yes, and switch to acceptEdits mode");

        let out = |choice| decision(choice, &suggestions).map(|s| serde_json::from_str::<Value>(&s).unwrap());
        let d = |choice| out(choice).unwrap()["hookSpecificOutput"]["decision"].clone();
        assert_eq!(d(0), json!({ "behavior": "allow" }));
        assert_eq!(d(1)["updatedPermissions"], json!([suggestions[0]]));
        assert_eq!(d(2)["updatedPermissions"], json!([suggestions[1]]));
        assert_eq!(d(3)["behavior"], "deny");
        assert_eq!(out(4), None);
    }

    /// Two parallel calls of one MCP tool differ only in their input; each ask must bind to its own call.
    #[test]
    fn parallel_calls_of_an_unlisted_tool_keep_apart() {
        let event = |name: &str, path: &str| {
            json!({ "hook_event_name": name, "tool_name": "mcp__fs__read", "tool_use_id": path, "tool_input": { "path": path } })
        };
        let Action::Post(ChatPost::ToolStart { object: a, .. }) = map(&event("PreToolUse", "a")) else { panic!() };
        let Action::Post(ChatPost::ToolStart { object: b, .. }) = map(&event("PreToolUse", "b")) else { panic!() };
        let Action::Ask { post: ChatPost::Ask { object: asked, .. }, .. } = map(&event("PermissionRequest", "a")) else {
            panic!()
        };
        assert_ne!(a, b);
        assert_eq!(asked, a);
    }

    /// With more suggestions than the holder keeps, No stays the last choice and denies.
    #[test]
    fn no_survives_many_suggestions() {
        let many: Vec<Value> = (0..20).map(|i| json!({ "type": "setMode", "mode": format!("m{i}") })).collect();
        let event = json!({ "hook_event_name": "PermissionRequest", "tool_name": "Bash", "permission_suggestions": many });
        let Action::Ask { post: ChatPost::Ask { choices, .. }, suggestions } = map(&event) else { panic!() };
        assert!(choices.len() <= MAX_CHOICES);
        assert_eq!(choices.last().unwrap(), "No");
        let deny = decision((choices.len() - 1) as u32, &suggestions).unwrap();
        assert!(deny.contains("\"deny\""));
    }

    #[test]
    fn agent_text_and_prompts_post_by_message() {
        let text = map(&fixture("message_display"));
        let key = "0a97e6e6-fa4f-4bba-8d49-712c62a531fe".into();
        assert_eq!(text, Action::Post(ChatPost::Text { key, delta: "ALPHA.".into(), done: true }));
        let Action::Post(ChatPost::User { text }) = map(&fixture("user_prompt_submit")) else { panic!("no prompt") };
        assert!(text.starts_with("First write the word ALPHA"));
        assert_eq!(map(&fixture("session_end")), Action::Nothing);
    }
}
