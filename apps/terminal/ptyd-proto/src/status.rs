//! OSC 7501 program status (spec rev 0.4, mitchellh.com/writing/program-status-osc7501), ported from ghostty
//! 1.0.1 `src/terminal/osc/parsers/program_status.zig` (MIT). A program reports its state; the terminal answers
//! only the `?` query.

/// Longest body after `7501;`: a 4096-byte sequence less `ESC ] 7501;` and `ESC \`.
pub const MAX_BODY: usize = 4096 - 7 - 2;
const MAX_KEY: usize = 16;
const MAX_MSG_ENCODED: usize = 2732;
const MAX_MSG: usize = 2048;
const MAX_TITLE_ENCODED: usize = 256;
const MAX_TITLE: usize = 192;
const MAX_APP: usize = 32;
const MAX_ID: usize = 128;
const MAX_ID_SEGMENT: usize = 32;
const MAX_ID_DEPTH: usize = 8;

const QUERY_REPLY: &[u8] = b"?:states=idle,working,done,blocked,error:kinds=permission,question,auth";

/// How an OSC ended; a query reply repeats it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Terminator {
    Bel,
    St,
}

/// The whole reply to a `?` query.
pub fn reply(term: Terminator) -> Vec<u8> {
    let end: &[u8] = match term {
        Terminator::Bel => b"\x07",
        Terminator::St => b"\x1b\\",
    };
    [b"\x1b]7501;", QUERY_REPLY, end].concat()
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Permission,
    Question,
    Auth,
}

/// `progress` is a percentage, 0..=100.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum State {
    Idle,
    Working { progress: Option<u8> },
    Blocked { kind: Option<Kind>, progress: Option<u8> },
    Done,
    Error,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Status {
    pub state: State,
    pub app: Option<String>,
    pub title: Option<String>,
    pub msg: Option<String>,
}

/// `id` names a record: empty is the root, else names joined by '/'.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Report {
    Query,
    Set { id: String, status: Status },
    /// Removes the record `id` and every record under it.
    Clear { id: String },
}

/// Applies `report` to a session's root record. Returns true when the record changed.
pub fn apply(root: &mut Option<Status>, report: Report) -> bool {
    let next = match report {
        Report::Set { id, status } if id.is_empty() => Some(status),
        Report::Clear { id } if id.is_empty() => None,
        Report::Query | Report::Set { .. } | Report::Clear { .. } => return false,
    };
    let changed = *root != next;
    *root = next;
    changed
}

/// A new shell prompt drops `working`, `blocked` and `idle`; `done` and `error` stay for the user to find (spec
/// rev 0.4, record lifetime). Returns true when the record changed.
pub fn on_prompt(root: &mut Option<Status>) -> bool {
    match root.as_ref().map(|s| s.state) {
        Some(State::Idle | State::Working { .. } | State::Blocked { .. }) => {
            *root = None;
            true
        }
        Some(State::Done | State::Error) | None => false,
    }
}

const NAME_BYTES: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.+-";

fn is_name_byte(b: u8) -> bool {
    NAME_BYTES.contains(&b)
}

fn is_value_byte(b: u8) -> bool {
    is_name_byte(b) || b",/=".contains(&b)
}

fn is_name(s: &[u8]) -> bool {
    !s.is_empty() && s.iter().all(|&b| is_name_byte(b))
}

fn valid_id(id: &[u8]) -> bool {
    id.len() <= MAX_ID
        && id.split(|&b| b == b'/').count() <= MAX_ID_DEPTH
        && id.split(|&b| b == b'/').all(|s| s.len() <= MAX_ID_SEGMENT && is_name(s))
}

/// Parses the body after `7501;`. None discards the report.
pub fn parse(body: &[u8]) -> Option<Report> {
    if body.len() > MAX_BODY {
        return None;
    }
    if body == b"?" {
        return Some(Report::Query);
    }
    let (mut state, mut id, mut kind, mut progress, mut app, mut title, mut msg) =
        (None, None, None, None, None, None, None);
    for field in body.split(|&b| b == b':') {
        let Some(eq) = field.iter().position(|&b| b == b'=') else {
            continue;
        };
        let key = field[..eq].trim_ascii();
        let value = field[eq + 1..].trim_ascii();
        if key.len() > MAX_KEY {
            return None;
        }
        let limit = match key {
            b"id" if !valid_id(value) => return None,
            b"app" => MAX_APP,
            b"title" => MAX_TITLE_ENCODED,
            b"msg" => MAX_MSG_ENCODED,
            _ => usize::MAX,
        };
        if value.len() > limit {
            return None;
        }
        // The last value of a key with only value bytes wins.
        if !value.iter().all(|&b| is_value_byte(b)) {
            continue;
        }
        let slot = match key {
            b"state" => &mut state,
            b"id" => &mut id,
            b"kind" => &mut kind,
            b"progress" => &mut progress,
            b"app" => &mut app,
            b"title" => &mut title,
            b"msg" => &mut msg,
            _ => continue,
        };
        *slot = Some(value);
    }
    let title = text(title, MAX_TITLE)?;
    let msg = text(msg, MAX_MSG)?;
    let progress = progress.and_then(percent);
    let id = String::from_utf8(id.unwrap_or_default().to_vec()).ok()?;
    let state = match state? {
        b"idle" => State::Idle,
        b"working" => State::Working { progress },
        b"blocked" => State::Blocked {
            kind: match kind {
                Some(b"permission") => Some(Kind::Permission),
                Some(b"question") => Some(Kind::Question),
                Some(b"auth") => Some(Kind::Auth),
                _ => None,
            },
            progress,
        },
        b"done" => State::Done,
        b"error" => State::Error,
        b"clear" => return Some(Report::Clear { id }),
        _ => return None,
    };
    let app = app.filter(|a| is_name(a)).map(|a| String::from_utf8_lossy(a).into_owned());
    Some(Report::Set { id, status: Status { state, app, title, msg } })
}

/// Decodes a base64 text value: Ok(None) when absent or empty, Err when it does not decode to safe UTF-8 of at
/// most `max` bytes (the caller discards the report).
fn text(value: Option<&[u8]>, max: usize) -> Option<Option<String>> {
    let Some(value) = value.filter(|v| !v.is_empty()) else {
        return Some(None);
    };
    let bytes = base64(value).filter(|b| b.len() <= max)?;
    let s = String::from_utf8(bytes).ok()?;
    s.chars().all(|c| !matches!(c, '\0'..='\x1f' | '\x7f'..='\u{9f}')).then_some(Some(s))
}

/// Digits only, 0..=100.
fn percent(value: &[u8]) -> Option<u8> {
    if value.is_empty() || !value.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let mut n: u32 = 0;
    for &b in value {
        n = n.checked_mul(10)?.checked_add(u32::from(b - b'0'))?;
    }
    u8::try_from(n).ok().filter(|&p| p <= 100)
}

/// Standard alphabet; padding is optional, but a padded value must be complete. Leftover bits must be zero.
fn base64(value: &[u8]) -> Option<Vec<u8>> {
    let data = if value.ends_with(b"=") {
        if !value.len().is_multiple_of(4) {
            return None;
        }
        let pad = value.iter().rev().take_while(|&&b| b == b'=').count();
        if pad > 2 {
            return None;
        }
        &value[..value.len() - pad]
    } else {
        value
    };
    if data.len() % 4 == 1 {
        return None;
    }
    let mut out = Vec::with_capacity(data.len() * 3 / 4);
    let (mut acc, mut bits) = (0u32, 0u32);
    for &b in data {
        let v = match b {
            b'A'..=b'Z' => b - b'A',
            b'a'..=b'z' => b - b'a' + 26,
            b'0'..=b'9' => b - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            _ => return None,
        };
        acc = (acc << 6) | u32::from(v);
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            out.push((acc >> bits) as u8);
            acc &= (1 << bits) - 1;
        }
    }
    (acc == 0).then_some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn set(body: &str) -> Status {
        match parse(body.as_bytes()) {
            Some(Report::Set { status, .. }) => status,
            other => panic!("{body:?}: {other:?}"),
        }
    }

    fn status(state: State) -> Status {
        Status { state, app: None, title: None, msg: None }
    }

    #[test]
    fn query_and_minimal_report() {
        assert_eq!(parse(b"?"), Some(Report::Query));
        assert_eq!(set("state=idle"), status(State::Idle));
    }

    #[test]
    fn all_keys() {
        let body = "state=blocked:kind=permission:progress=42:id=tf/plan:app=terraform:title=UGxhbg==:\
                    msg=QXBwbHkgMyB0byBhZGQsIDEgdG8gY2hhbmdlLCAwIHRvIGRlc3Ryb3k/";
        assert_eq!(
            parse(body.as_bytes()),
            Some(Report::Set {
                id: "tf/plan".into(),
                status: Status {
                    state: State::Blocked { kind: Some(Kind::Permission), progress: Some(42) },
                    app: Some("terraform".into()),
                    title: Some("Plan".into()),
                    msg: Some("Apply 3 to add, 1 to change, 0 to destroy?".into()),
                },
            })
        );
    }

    #[test]
    fn padding_whitespace_and_last_value() {
        assert_eq!(set("state=done:msg=UGxhbg").msg.as_deref(), Some("Plan"));
        let s = set(" state = working :\tapp=cargo\t");
        assert_eq!((s.state, s.app.as_deref()), (State::Working { progress: None }, Some("cargo")));
        let s = set("state=idle:app=a:state=done:app=b");
        assert_eq!((s.state, s.app.as_deref()), (State::Done, Some("b")));
        let s = set("garbage:=x:Bad=1:app=b@d:future=yes:state=working:app=ok:::");
        assert_eq!((s.state, s.app.as_deref()), (State::Working { progress: None }, Some("ok")));
    }

    #[test]
    fn kind_and_progress_follow_the_state() {
        assert_eq!(set("state=working:kind=auth:progress=10").state, State::Working { progress: Some(10) });
        assert_eq!(set("state=done:kind=auth:progress=10").state, State::Done);
        assert_eq!(set("state=blocked:kind=dance").state, State::Blocked { kind: None, progress: None });
        for (value, want) in [
            ("0", Some(0)),
            ("100", Some(100)),
            ("101", None),
            ("256", None),
            ("99999999999999999999", None),
            ("-1", None),
            ("+1", None),
            ("4.5", None),
            ("1_0", None),
            ("007", Some(7)),
            ("", None),
        ] {
            assert_eq!(set(&format!("state=working:progress={value}")).state, State::Working { progress: want });
        }
        assert_eq!(set("state=idle:app=a/b").app, None);
    }

    #[test]
    fn ids() {
        let long = "a".repeat(32);
        for id in ["a", "build/test", "A-Z_0.9+", &long, "a/b/c/d/e/f/g/h"] {
            assert_eq!(parse(format!("state=clear:id={id}").as_bytes()), Some(Report::Clear { id: id.into() }));
        }
        let over_segment = "a".repeat(33);
        let over_total = format!("{}a", format!("{}/", "a".repeat(31)).repeat(4));
        assert_eq!(over_total.len(), 129);
        for id in [
            "", "/", "a/", "/a", "a//b", "a,b", "a=b", "a@b", "a b", "a%20b", &over_segment, "a/b/c/d/e/f/g/h/i",
            &over_total,
        ] {
            assert_eq!(parse(format!("state=clear:id={id}").as_bytes()), None, "{id:?}");
            assert_eq!(parse(format!("state=clear:id={id}:id=a").as_bytes()), None, "{id:?}");
        }
    }

    #[test]
    fn text_must_be_safe_utf8() {
        assert_eq!(parse(format!("state=idle:app=@{}", "a".repeat(32)).as_bytes()), None);
        for body in [
            "state=done:msg=a",
            "state=done:msg=QQ=",
            "state=done:title=a",
            "state=done:msg=YQpi",
            "state=done:msg=wps=",
            "state=done:msg=/w==",
        ] {
            assert_eq!(parse(body.as_bytes()), None, "{body}");
        }
        assert_eq!(set("state=done:msg=5a6J5YWo").msg.as_deref(), Some("安全"));
        let s = set("state=done:msg=:title=");
        assert_eq!((s.msg, s.title), (None, None));
    }

    #[test]
    fn discarded_reports() {
        for body in ["", "app=cargo", "state=sleeping", "state=", "state=IDLE"] {
            assert_eq!(parse(body.as_bytes()), None, "{body:?}");
        }
        assert!(parse(format!("state=idle:{}=1", "a".repeat(16)).as_bytes()).is_some());
        assert_eq!(parse(format!("state=idle:{}=1", "a".repeat(17)).as_bytes()), None);
        assert_eq!(parse(format!("state=idle:app={}", "a".repeat(33)).as_bytes()), None);
        assert_eq!(parse(format!("state=idle:app={}:app=ok", "a".repeat(33)).as_bytes()), None);
        assert!(parse(format!("state=idle:title={}", "QUFB".repeat(64)).as_bytes()).is_some());
        assert_eq!(parse(format!("state=idle:title={}", "QUFB".repeat(65)).as_bytes()), None);
        assert!(parse(format!("state=idle:msg={}QUE", "QUFB".repeat(682)).as_bytes()).is_some());
        assert_eq!(parse(format!("state=idle:msg={}", "QUFB".repeat(683)).as_bytes()), None);
        assert!(parse(format!("state=idle:{}", "x".repeat(4076)).as_bytes()).is_some());
        assert_eq!(parse(format!("state=idle:{}", "x".repeat(4077)).as_bytes()), None);
    }

    #[test]
    fn only_root_reports_change_the_session() {
        let mut root = None;
        assert!(apply(&mut root, parse(b"state=working").unwrap()));
        assert!(!apply(&mut root, parse(b"state=working").unwrap()));
        assert!(!apply(&mut root, parse(b"state=done:id=sub").unwrap()));
        assert!(!apply(&mut root, parse(b"state=clear:id=sub").unwrap()));
        assert!(!apply(&mut root, Report::Query));
        assert_eq!(root, Some(status(State::Working { progress: None })));
        assert!(apply(&mut root, parse(b"state=clear").unwrap()));
        assert_eq!(root, None);
    }

    #[test]
    fn a_prompt_keeps_only_done_and_error() {
        for (body, kept) in [
            (&b"state=idle"[..], false),
            (b"state=working", false),
            (b"state=blocked", false),
            (b"state=done", true),
            (b"state=error", true),
        ] {
            let mut root = None;
            apply(&mut root, parse(body).unwrap());
            assert_eq!(on_prompt(&mut root), !kept);
            assert_eq!(root.is_some(), kept);
        }
    }
}
