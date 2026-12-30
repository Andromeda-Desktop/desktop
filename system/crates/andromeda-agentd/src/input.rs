//! `window.input`: clicks and keys for a window an agent may use, answered with what they changed.

use std::path::Path;
use std::sync::LazyLock;

use rustix::time::{ClockId, clock_gettime};
use serde::Deserialize;
use serde_json::{Map, Value, json};

use crate::agents::Grant;
use crate::idl::ActionEntry;
use crate::look;
use crate::proto::{Code, err, ok};

pub const NAME: &str = "window.input";
pub const RELEASE: &str = "window.release";
const MAX_STEPS: usize = 20;

pub static ENTRY: LazyLock<ActionEntry> = LazyLock::new(|| {
    ActionEntry::parse(json!({
        "name": NAME, "permission": "input", "reversible": false, "sensitive": false, "events": [], "result": "WindowInput",
        "description": "Click and type in a window, then see what changed. A step is one of \
            {\"click\":[x,y]}, {\"type\":text}, {\"press\":\"ctrl+s\"}, {\"scroll\":[x,y,right,down]}, \
            {\"drag\":[x,y,to_x,to_y]}, {\"move\":[x,y]}",
        "provider": "broker", "available": true,
        "args": [
            {"name":"id","type":"id","required":true,"example":"w1","description":"Window id"},
            {"name":"rev","type":"i64","required":true,"example":"12","description":"Revision of the look the places come from"},
            {"name":"steps","type":"list<Step>","required":true,"example":"[{\"click\":[40,20]}]","description":"At most 20, in order"},
            {"name":"picture","type":"string","required":false,"description":"As for window.look"},
            {"name":"max_pixels","type":"u32","required":false,"description":"As for window.look"}
        ]
    }))
    .unwrap_or_else(|e| panic!("bad window.input entry: {e}"))
});

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Step {
    click: Option<[i64; 2]>,
    #[serde(rename = "move")]
    to: Option<[i64; 2]>,
    scroll: Option<[i64; 4]>,
    drag: Option<[i64; 4]>,
    #[serde(rename = "type")]
    text: Option<String>,
    press: Option<String>,
    button: Option<String>,
    count: Option<u32>,
    with: Option<String>,
}

impl Step {
    /// The compositor's action for this step and its arguments, without the window.
    fn action(self) -> Result<(&'static str, Map<String, Value>), &'static str> {
        let place = |kind: &str, [x, y]: [i64; 2]| json!({"kind":kind,"x":x,"y":y});
        let (action, mut args) = match self {
            Self { click: Some(at), to: None, scroll: None, drag: None, text: None, press: None, .. } => {
                ("window.point", place("click", at))
            }
            Self { click: None, to: Some(at), scroll: None, drag: None, text: None, press: None, .. } => {
                ("window.point", place("move", at))
            }
            Self {
                click: None,
                to: None,
                scroll: Some([x, y, right, down]),
                drag: None,
                text: None,
                press: None,
                ..
            } => ("window.point", json!({"kind":"scroll","x":x,"y":y,"right":right,"down":down})),
            Self {
                click: None,
                to: None,
                scroll: None,
                drag: Some([x, y, to_x, to_y]),
                text: None,
                press: None,
                ..
            } => ("window.point", json!({"kind":"drag","x":x,"y":y,"to_x":to_x,"to_y":to_y})),
            Self { click: None, to: None, scroll: None, drag: None, text: Some(ref text), press: None, .. } => {
                ("window.type", json!({"text":text}))
            }
            Self { click: None, to: None, scroll: None, drag: None, text: None, press: Some(ref keys), .. } => {
                ("window.press", json!({"keys":keys}))
            }
            _ => return Err("a step has exactly one of click, type, press, scroll, drag and move"),
        };
        let pointer = action == "window.point";
        if !pointer && (self.button.is_some() || self.with.is_some()) {
            return Err("button and with go only with the pointer; write a chord as press: ctrl+s");
        }
        if self.count.is_some() && self.click.is_none() && self.press.is_none() {
            return Err("count goes only with click and press");
        }
        let args = args.as_object_mut().map(std::mem::take).unwrap_or_default();
        let extra = [
            ("button", self.button.map(Value::from)),
            ("count", self.count.map(Value::from)),
            ("with", self.with.map(Value::from)),
        ];
        let extra = extra.into_iter().filter_map(|(name, value)| Some((name.to_owned(), value?)));
        Ok((action, args.into_iter().chain(extra).collect()))
    }
}

#[derive(Deserialize)]
struct Request {
    id: String,
    rev: i64,
    steps: Vec<Step>,
}

/// The clock the compositor compares with: it also runs while the computer sleeps.
fn boot_ms() -> i64 {
    let now = clock_gettime(ClockId::Boottime);
    now.tv_sec * 1000 + now.tv_nsec / 1_000_000
}

/// The refusal of an input whose first `done` steps were sent.
fn after(done: usize, mut reply: Value) -> Value {
    reply["error"]["done"] = done.into();
    reply
}

fn stale() -> Value {
    err(
        Code::Conflict,
        "stale: the desktop was paused since that look",
        "look at the window again and use its new rev",
        &ENTRY.example(),
    )
}

pub async fn run(dir: &Path, args: &Map<String, Value>, agent: &str, grant: &Grant) -> Result<Value, Value> {
    let invalid = |reason: &str| err(Code::InvalidArgument, reason, "see window.input in help", &ENTRY.example());
    ENTRY.check_args(args).map_err(crate::proto::failed)?;
    let mut look_args = args.clone();
    look_args.remove("steps");
    look_args.remove("rev");
    let request: Request = serde_json::from_value(Value::Object(args.clone())).map_err(|e| invalid(&e.to_string()))?;
    let total = request.steps.len();
    if !(1..=MAX_STEPS).contains(&total) {
        return Err(invalid("steps is a list of 1 to 20"));
    }
    look::check(&look_args)?;
    // Every step is checked before the first one is sent.
    let steps = request.steps.into_iter().map(Step::action).collect::<Result<Vec<_>, _>>().map_err(invalid)?;
    let shared = &grant.registry;
    let Some((link, gate)) = shared.preview(&request.id) else {
        return Err(err(Code::NotFound, &format!("no window {}", request.id), "list the windows", &ENTRY.example()));
    };
    let mut opened = Vec::new();
    let mut outside = false;
    let mut effect = Value::Null;
    let mut stopped = None;
    let mut done = 0;
    let mut open = true;
    for (action, mut args) in steps {
        if grant.changes.has_changed().unwrap_or(true) {
            return Err(after(done, err(Code::Cancelled, "desktop access changed", "", "")));
        }
        if !shared.looked_since_pause(&request.id, request.rev) {
            return Err(after(done, stale()));
        }
        // Many slow steps outlast the time after which an agent counts as quiet.
        shared.agents.acted(agent, grant, &request.id);
        args.insert("id".into(), request.id.as_str().into());
        // The first look's rev for all steps: a menu or dialog that one step opens stops the next.
        args.insert("rev".into(), request.rev.into());
        args.insert("sent_ms".into(), boot_ms().into());
        args.insert("agent".into(), agent.into());
        let mut result = match look::query(shared, &link, action, &args).await {
            Ok(result) => result,
            Err(reply) if done == 0 => return Err(reply),
            Err(reply) => {
                stopped = reply["error"]["message"].as_str().map(str::to_owned);
                break;
            }
        };
        done += 1;
        for window in result["opened"].as_array_mut().map(std::mem::take).unwrap_or_default() {
            if grant.reach.sees(&window) {
                opened.push(window);
            } else {
                outside = true;
            }
        }
        effect = result["effect"].take();
        open = !result["rev"].is_null();
        if done < total && (effect == "none" || !open) {
            stopped = Some(if open { "the last step changed nothing" } else { "the window closed" }.to_owned());
            break;
        }
    }
    let mut value = json!({"steps": done, "of": total, "opened": opened, "closed": !open});
    if open {
        look_args.insert("since".into(), request.rev.into());
        // The input is done, so a look that fails must not read as an input that failed.
        match look::run(shared, link, gate, dir, &look_args, Some(grant)).await {
            Ok(mut reply) => {
                let look = reply["value"].take();
                // Pixels decide: an app that drew the same picture again did nothing.
                if effect == "changed"
                    && opened.is_empty()
                    && !outside
                    && look["parts"].as_array().is_some_and(Vec::is_empty)
                {
                    effect = "none".into();
                }
                value["look"] = look;
            }
            Err(reply) => value["look_error"] = reply["error"]["message"].clone(),
        }
    }
    value["effect"] = effect;
    if outside {
        value["opened_outside"] = true.into();
    }
    if let Some(reason) = stopped {
        value["stopped"] = reason.into();
    }
    let mut reply = ok(value);
    reply["changed"] = json!({});
    Ok(reply)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn step(value: Value) -> Result<(&'static str, Value), String> {
        let step: Step = serde_json::from_value(value).map_err(|e| e.to_string())?;
        step.action().map(|(action, args)| (action, Value::Object(args))).map_err(str::to_owned)
    }

    #[test]
    fn a_step_names_one_input() {
        assert_eq!(
            step(json!({"click":[4,5],"count":2,"with":"ctrl"})),
            Ok(("window.point", json!({"kind":"click","x":4,"y":5,"count":2,"with":"ctrl"})))
        );
        assert_eq!(step(json!({"type":"hi"})), Ok(("window.type", json!({"text":"hi"}))));
        assert_eq!(step(json!({"press":"Down","count":3})), Ok(("window.press", json!({"keys":"Down","count":3}))));
        for wrong in [
            json!({}),
            json!({"click":[1,2],"type":"x"}),
            json!({"click":[1]}),
            json!({"type":"x","with":"ctrl"}),
            json!({"scroll":[1,2,0,3],"count":2}),
            json!({"tap":[1,2]}),
        ] {
            assert!(step(wrong.clone()).is_err(), "{wrong}");
        }
    }
}
