//! Maps agent hook events to ptyd chat posts, and a viewer's choice back to a PermissionRequest decision.
//! Claude: code.claude.com/docs/en/hooks, claude 2.1.332 sent tests/fixtures/*. Codex: learn.chatgpt.com/docs/hooks
//! (Claude's wire, no MessageDisplay). agy 1.5.20 sent tests/fixtures/agy_* (camelCase; no tool events, no text).
pub mod install;

use andromeda_ptyd::chat::MAX_CHOICES;
use andromeda_ptyd::proto::ChatPost;
use serde_json::{Value, json};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Agent {
    Claude,
    Codex,
    Agy,
    /// A long-lived child of the opencode plugin (data/opencode-andromeda.js): NDJSON events on stdin.
    Opencode,
}

impl Agent {
    pub fn parse(name: &str) -> Option<Agent> {
        match name {
            "claude" => Some(Agent::Claude),
            "codex" => Some(Agent::Codex),
            "agy" => Some(Agent::Agy),
            "opencode" => Some(Agent::Opencode),
            _ => None,
        }
    }
}

#[derive(Debug, PartialEq)]
pub enum Action {
    /// Posts in order; empty when the event has no chat item.
    Posts(Vec<ChatPost>),
    /// A PermissionRequest: the hook waits for the answer. Choice 0 allows, choice i in 1..=suggestions.len()
    /// allows with suggestion i-1, the last choice denies.
    Ask { post: ChatPost, suggestions: Vec<Value> },
}

/// One line from the opencode plugin.
#[derive(Debug, PartialEq)]
pub enum Line {
    Post(ChatPost),
    /// A permission ask `id`; choices Yes, Always (when `always` has patterns), No.
    Ask { id: String, post: ChatPost, always: bool },
    /// Ask `id` was answered in the TUI.
    AskEnd { id: String },
}

/// None for a line that is not one of the plugin's events.
pub fn opencode_line(v: &Value) -> Option<Line> {
    let s = |k: &str| v.get(k).and_then(Value::as_str).map(str::to_string);
    let post = match v.get("event").and_then(Value::as_str)? {
        "user" => ChatPost::User { text: s("text")? },
        "text" => ChatPost::Text { key: s("key")?, delta: s("delta")?, done: false },
        "text_done" => ChatPost::Text { key: s("key")?, delta: String::new(), done: true },
        "tool_start" => ChatPost::ToolStart { key: s("key")?, tool: s("tool")?, object: s("object").unwrap_or_default() },
        "tool_end" => ChatPost::ToolEnd {
            key: s("key")?,
            ok: v.get("ok").and_then(Value::as_bool)?,
            duration_ms: v.get("duration_ms").and_then(Value::as_u64).unwrap_or(0),
        },
        "turn_end" => ChatPost::TurnEnd,
        "ask_end" => return Some(Line::AskEnd { id: s("id")? }),
        "ask" => {
            let always: Vec<&str> = v.get("always").and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_str).collect();
            let mut choices = vec!["Yes".to_string()];
            if !always.is_empty() {
                choices.push(format!("Always allow {}", always.join(", ")));
            }
            choices.push("No".into());
            let post = ChatPost::Ask {
                tool: s("tool")?,
                object: s("object").unwrap_or_default(),
                detail: s("detail").unwrap_or_default(),
                choices,
            };
            return Some(Line::Ask { id: s("id")?, post, always: !always.is_empty() });
        }
        _ => return None,
    };
    Some(Line::Post(post))
}

/// opencode's reply for a viewer's choice on an ask from `opencode_line`.
pub fn opencode_reply(choice: u32, always: bool) -> Option<&'static str> {
    match (choice, always) {
        (0, _) => Some("once"),
        (1, true) => Some("always"),
        (1, false) | (2, true) => Some("reject"),
        _ => None,
    }
}

pub fn map(agent: Agent, event: &Value) -> Action {
    let s = |k: &str| event.get(k).and_then(Value::as_str);
    let one = |post| Action::Posts(vec![post]);
    let none = || Action::Posts(Vec::new());
    match agent {
        Agent::Claude | Agent::Codex => {}
        // The plugin sends lines (opencode_line), not hook events.
        Agent::Opencode => return none(),
        Agent::Agy => {
            return match s("hookEventName") {
                Some("PreInvocation") if event.get("invocationNum").and_then(Value::as_u64) == Some(0) => {
                    match s("lastUserInput") {
                        Some(text) => one(ChatPost::User { text: text.into() }),
                        None => none(),
                    }
                }
                Some("Stop") if event.get("fullyIdle").and_then(Value::as_bool) == Some(true) => one(ChatPost::TurnEnd),
                _ => none(),
            };
        }
    }
    let Some(name) = s("hook_event_name") else { return none() };
    let tool = s("tool_name").unwrap_or_default();
    let input = event.get("tool_input").unwrap_or(&Value::Null);
    match name {
        "UserPromptSubmit" => match s("prompt") {
            Some(text) => one(ChatPost::User { text: text.into() }),
            None => none(),
        },
        "MessageDisplay" => match (s("message_id"), s("delta")) {
            (Some(key), Some(delta)) => one(ChatPost::Text {
                key: key.into(),
                delta: delta.into(),
                done: event.get("final").and_then(Value::as_bool).unwrap_or(false),
            }),
            _ => none(),
        },
        "PreToolUse" => match s("tool_use_id") {
            Some(key) => one(ChatPost::ToolStart { key: key.into(), tool: tool.into(), object: object(tool, input) }),
            None => none(),
        },
        "PostToolUse" | "PostToolUseFailure" => match s("tool_use_id") {
            Some(key) => one(ChatPost::ToolEnd {
                key: key.into(),
                ok: name == "PostToolUse",
                duration_ms: event.get("duration_ms").and_then(Value::as_u64).unwrap_or(0),
            }),
            None => none(),
        },
        // Codex has no MessageDisplay: its turn's text comes whole at Stop.
        "Stop" => match (agent, s("last_assistant_message")) {
            (Agent::Codex, Some(text)) if !text.is_empty() => {
                let key = format!("stop-{}", s("turn_id").unwrap_or_default());
                Action::Posts(vec![ChatPost::Text { key, delta: text.into(), done: true }, ChatPost::TurnEnd])
            }
            _ => one(ChatPost::TurnEnd),
        },
        "StopFailure" => one(ChatPost::TurnEnd),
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
        _ => none(),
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

    fn single(action: Action) -> ChatPost {
        match action {
            Action::Posts(mut posts) if posts.len() == 1 => posts.remove(0),
            other => panic!("not one post: {other:?}"),
        }
    }

    fn fixture(name: &str) -> Value {
        let path = format!("{}/tests/fixtures/{name}.json", env!("CARGO_MANIFEST_DIR"));
        serde_json::from_str(&std::fs::read_to_string(path).unwrap()).unwrap()
    }

    #[test]
    fn a_permission_ask_binds_to_its_tool_and_offers_each_suggestion() {
        let ChatPost::ToolStart { tool, object: started, .. } = single(map(Agent::Claude, &fixture("pre_tool_use"))) else {
            panic!("no tool start")
        };
        let Action::Ask { post: ChatPost::Ask { tool: asked, object, choices, .. }, suggestions } =
            map(Agent::Claude, &fixture("permission_request"))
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
        let ChatPost::ToolStart { object: a, .. } = single(map(Agent::Claude, &event("PreToolUse", "a"))) else { panic!() };
        let ChatPost::ToolStart { object: b, .. } = single(map(Agent::Claude, &event("PreToolUse", "b"))) else { panic!() };
        let Action::Ask { post: ChatPost::Ask { object: asked, .. }, .. } = map(Agent::Claude, &event("PermissionRequest", "a")) else {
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
        let Action::Ask { post: ChatPost::Ask { choices, .. }, suggestions } = map(Agent::Claude, &event) else { panic!() };
        assert!(choices.len() <= MAX_CHOICES);
        assert_eq!(choices.last().unwrap(), "No");
        let deny = decision((choices.len() - 1) as u32, &suggestions).unwrap();
        assert!(deny.contains("\"deny\""));
    }

    /// agy repeats lastUserInput on every invocation of a turn and stops between steps: one prompt and one turn end.
    #[test]
    fn agy_posts_the_prompt_once_and_the_turn_end() {
        let first = single(map(Agent::Agy, &fixture("agy_pre_invocation_0")));
        assert!(matches!(first, ChatPost::User { text } if text.starts_with("First write the word ALPHA")));
        assert_eq!(map(Agent::Agy, &fixture("agy_pre_invocation_1")), Action::Posts(Vec::new()));
        assert_eq!(single(map(Agent::Agy, &fixture("agy_stop"))), ChatPost::TurnEnd);
        let mut busy = fixture("agy_stop");
        busy["fullyIdle"] = json!(false);
        assert_eq!(map(Agent::Agy, &busy), Action::Posts(Vec::new()));
    }

    /// Codex sends its turn's text only at Stop; Claude's Stop repeats text MessageDisplay already posted.
    #[test]
    fn codex_text_comes_at_stop() {
        let stop = json!({ "hook_event_name": "Stop", "turn_id": "t1", "last_assistant_message": "OMEGA" });
        let text = ChatPost::Text { key: "stop-t1".into(), delta: "OMEGA".into(), done: true };
        assert_eq!(map(Agent::Codex, &stop), Action::Posts(vec![text, ChatPost::TurnEnd]));
        assert_eq!(single(map(Agent::Claude, &stop)), ChatPost::TurnEnd);
    }

    /// Each opencode choice maps to its reply, with and without an Always choice.
    #[test]
    fn opencode_asks_reply_by_choice() {
        let ask = |always: Value| {
            let v = json!({ "event": "ask", "id": "per_1", "tool": "bash", "object": "touch x", "always": always });
            match opencode_line(&v) {
                Some(Line::Ask { post: ChatPost::Ask { choices, .. }, always, .. }) => (choices, always),
                other => panic!("no ask: {other:?}"),
            }
        };
        let (choices, always) = ask(json!(["touch *"]));
        assert_eq!(choices, ["Yes", "Always allow touch *", "No"]);
        let replies: Vec<_> = (0..4).map(|c| opencode_reply(c, always)).collect();
        assert_eq!(replies, [Some("once"), Some("always"), Some("reject"), None]);
        let (choices, always) = ask(json!([]));
        assert_eq!(choices, ["Yes", "No"]);
        let replies: Vec<_> = (0..3).map(|c| opencode_reply(c, always)).collect();
        assert_eq!(replies, [Some("once"), Some("reject"), None]);
    }

    #[test]
    fn agent_text_and_prompts_post_by_message() {
        let text = map(Agent::Claude, &fixture("message_display"));
        let key = "0a97e6e6-fa4f-4bba-8d49-712c62a531fe".into();
        assert_eq!(single(text), ChatPost::Text { key, delta: "ALPHA.".into(), done: true });
        let ChatPost::User { text } = single(map(Agent::Claude, &fixture("user_prompt_submit"))) else { panic!("no prompt") };
        assert!(text.starts_with("First write the word ALPHA"));
        assert_eq!(map(Agent::Claude, &fixture("session_end")), Action::Posts(Vec::new()));
    }
}
