//! A session's agent chat: what an agent adapter (andromeda-term-hook) posts, kept for the session's viewers, and
//! the state of each permission ask. The holder routes posts, answers and hang-ups here and sends what comes back.

use std::collections::VecDeque;

use crate::proto::{AskState, ChatBody, ChatItem, ChatPost, ToolState};

pub type ClientId = u64;

/// Items a session keeps, oldest dropped first.
pub const MAX_ITEMS: usize = 500;
/// Bytes of an item's text, object or detail.
pub const MAX_TEXT: usize = 64 << 10;
/// Bytes of a key, tool name or choice.
pub const MAX_NAME: usize = 1 << 10;
/// Choices of one ask.
pub const MAX_CHOICES: usize = 16;
/// Bytes of all kept items; older items go first. A `Chat` with every item stays far below the frame limit.
pub const MAX_BYTES: usize = 4 << 20;

/// An ask's state. `Answered` and `Elsewhere` are final.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Ask {
    /// `asker` waits for the answer on its connection.
    Open { asker: ClientId },
    Answered { choice: u32 },
    /// Answered in the terminal, cancelled, timed out, or the session ended.
    Elsewhere,
}

#[derive(Debug, Clone, PartialEq, Eq)]
enum Body {
    User(String),
    Text { key: String, text: String, done: bool },
    Tool { key: String, tool: String, object: String, state: ToolState, duration_ms: u64 },
    /// `tool_key`: the running tool this ask is for, when one matched.
    Ask { tool: String, object: String, detail: String, choices: Vec<String>, tool_key: Option<String>, state: Ask },
    TurnEnd,
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Entry {
    n: u64,
    /// The chat's `rev` at this entry's last change.
    rev: u64,
    body: Body,
}

/// What the holder sends on the chat's behalf.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Effect {
    /// The asker's ask ended without an answer from a viewer: it exits with no decision.
    AskDone(ClientId),
    AskAnswer { asker: ClientId, choice: u32 },
}

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Chat {
    entries: VecDeque<Entry>,
    /// The last item number given out.
    n: u64,
    /// Grows by one per change; a viewer that has seen `rev` lacks exactly the entries above it.
    rev: u64,
}

fn capped(s: String) -> String {
    cut(s, MAX_TEXT)
}

fn cut(mut s: String, max: usize) -> String {
    if s.len() > max {
        let mut end = max;
        while !s.is_char_boundary(end) {
            end -= 1;
        }
        s.truncate(end);
    }
    s
}

impl Chat {
    pub fn rev(&self) -> u64 {
        self.rev
    }

    /// Takes a post from `poster`, which the holder checked runs on the session's tty.
    pub fn post(&mut self, poster: ClientId, post: ChatPost) -> Vec<Effect> {
        let mut effects = Vec::new();
        let name = |s| cut(s, MAX_NAME);
        let post = match post {
            ChatPost::User { text } => ChatPost::User { text: capped(text) },
            ChatPost::Text { key, delta, done } => ChatPost::Text { key: name(key), delta, done },
            ChatPost::ToolStart { key, tool, object } => {
                ChatPost::ToolStart { key: name(key), tool: name(tool), object: capped(object) }
            }
            ChatPost::ToolEnd { key, ok, duration_ms } => ChatPost::ToolEnd { key: name(key), ok, duration_ms },
            ChatPost::Ask { tool, object, detail, choices } => ChatPost::Ask {
                tool: name(tool),
                object: capped(object),
                detail: capped(detail),
                choices: choices.into_iter().take(MAX_CHOICES).map(name).collect(),
            },
            ChatPost::TurnEnd => ChatPost::TurnEnd,
        };
        match post {
            ChatPost::User { text } => {
                self.settle_all(&mut effects);
                self.push(Body::User(text), &mut effects);
            }
            ChatPost::Text { key, delta, done } => {
                let rev = self.rev + 1;
                let open = |e: &&mut Entry| matches!(&e.body, Body::Text { key: k, done: false, .. } if *k == key);
                match self.entries.iter_mut().rev().find(open) {
                    Some(e) => {
                        let Body::Text { text, done: d, .. } = &mut e.body else { unreachable!() };
                        if text.len() + delta.len() <= MAX_TEXT {
                            text.push_str(&delta);
                        } else {
                            *text = capped(std::mem::take(text) + &delta);
                        }
                        *d = done;
                        e.rev = rev;
                        self.rev = rev;
                        self.trim(&mut effects);
                    }
                    None => self.push(Body::Text { key, text: capped(delta), done }, &mut effects),
                }
            }
            ChatPost::ToolStart { key, tool, object } => {
                let body = Body::Tool { key, tool, object, state: ToolState::Running, duration_ms: 0 };
                self.push(body, &mut effects);
            }
            ChatPost::ToolEnd { key, ok, duration_ms } => {
                let rev = self.rev + 1;
                if let Some(e) = self
                    .entries
                    .iter_mut()
                    .rev()
                    .find(|e| matches!(&e.body, Body::Tool { key: k, state: ToolState::Running, .. } if *k == key))
                {
                    let Body::Tool { state, duration_ms: d, .. } = &mut e.body else { unreachable!() };
                    *state = if ok { ToolState::Ok } else { ToolState::Failed };
                    *d = duration_ms;
                    e.rev = rev;
                    self.rev = rev;
                }
                self.settle(|tool_key, _| tool_key == Some(key.as_str()), &mut effects);
            }
            ChatPost::Ask { tool, object, detail, choices } => {
                let tool_key = self.entries.iter().rev().find_map(|e| match &e.body {
                    Body::Tool { key, tool: t, object: o, state: ToolState::Running, .. } if *t == tool && *o == object => {
                        Some(key.clone())
                    }
                    _ => None,
                });
                // An asker has one open ask: AskAnswer does not name it.
                self.settle(|_, asker| asker == poster, &mut Vec::new());
                let state = Ask::Open { asker: poster };
                let body = Body::Ask { tool, object, detail, choices, tool_key, state };
                self.push(body, &mut effects);
            }
            ChatPost::TurnEnd => {
                self.settle_all(&mut effects);
                self.push(Body::TurnEnd, &mut effects);
            }
        }
        effects
    }

    /// A viewer picked `choice` on ask `n`: the asker gets it while the ask is open, else nothing happens.
    pub fn answer(&mut self, n: u64, choice: u32) -> Option<Effect> {
        let rev = self.rev + 1;
        let e = self.entries.iter_mut().find(|e| e.n == n)?;
        let Body::Ask { choices, state, .. } = &mut e.body else { return None };
        let Ask::Open { asker } = *state else { return None };
        if choice as usize >= choices.len() {
            return None;
        }
        *state = Ask::Answered { choice };
        e.rev = rev;
        self.rev = rev;
        Some(Effect::AskAnswer { asker, choice })
    }

    /// `client`'s connection closed: its open asks were answered or cancelled in the terminal, or timed out.
    pub fn hang_up(&mut self, client: ClientId) {
        // The asker is gone, so it gets no AskDone.
        self.settle(|_, asker| asker == client, &mut Vec::new());
    }

    /// The session ended: every open ask ends.
    pub fn end(&mut self) -> Vec<Effect> {
        let mut effects = Vec::new();
        self.settle_all(&mut effects);
        effects
    }

    /// The items changed after `seen`, oldest first.
    pub fn since(&self, seen: u64) -> Vec<ChatItem> {
        self.entries.iter().filter(|e| e.rev > seen).map(Entry::wire).collect()
    }

    fn settle_all(&mut self, effects: &mut Vec<Effect>) {
        self.settle(|_, _| true, effects);
    }

    /// Ends each open ask that `which(tool_key, asker)` picks.
    fn settle(&mut self, which: impl Fn(Option<&str>, ClientId) -> bool, effects: &mut Vec<Effect>) {
        let rev = self.rev + 1;
        let mut changed = false;
        for e in &mut self.entries {
            if let Body::Ask { tool_key, state, .. } = &mut e.body
                && let Ask::Open { asker } = *state
                && which(tool_key.as_deref(), asker)
            {
                *state = Ask::Elsewhere;
                e.rev = rev;
                changed = true;
                effects.push(Effect::AskDone(asker));
            }
        }
        if changed {
            self.rev = rev;
        }
    }

    fn push(&mut self, body: Body, effects: &mut Vec<Effect>) {
        self.n += 1;
        self.rev += 1;
        self.entries.push_back(Entry { n: self.n, rev: self.rev, body });
        self.trim(effects);
    }

    /// Drops the oldest items while more than MAX_ITEMS or MAX_BYTES are kept; a dropped open ask ends. The newest
    /// item always stays.
    fn trim(&mut self, effects: &mut Vec<Effect>) {
        let mut bytes: usize = self.entries.iter().map(Entry::bytes).sum();
        while self.entries.len() > 1 && (self.entries.len() > MAX_ITEMS || bytes > MAX_BYTES) {
            let Some(old) = self.entries.pop_front() else { break };
            bytes -= old.bytes();
            if let Body::Ask { state: Ask::Open { asker }, .. } = old.body {
                effects.push(Effect::AskDone(asker));
            }
        }
    }
}

impl Entry {
    fn bytes(&self) -> usize {
        match &self.body {
            Body::User(text) => text.len(),
            Body::Text { key, text, .. } => key.len() + text.len(),
            Body::Tool { key, tool, object, .. } => key.len() + tool.len() + object.len(),
            Body::Ask { tool, object, detail, choices, tool_key, .. } => {
                tool.len()
                    + object.len()
                    + detail.len()
                    + choices.iter().map(String::len).sum::<usize>()
                    + tool_key.as_ref().map_or(0, String::len)
            }
            Body::TurnEnd => 0,
        }
    }

    fn wire(&self) -> ChatItem {
        let body = match &self.body {
            Body::User(text) => ChatBody::User { text: text.clone() },
            Body::Text { text, done, .. } => ChatBody::Text { text: text.clone(), done: *done },
            Body::Tool { tool, object, state, duration_ms, .. } => {
                ChatBody::Tool { tool: tool.clone(), object: object.clone(), state: *state, duration_ms: *duration_ms }
            }
            Body::Ask { tool, object, detail, choices, state, .. } => ChatBody::Ask {
                tool: tool.clone(),
                object: object.clone(),
                detail: detail.clone(),
                choices: choices.clone(),
                state: match state {
                    Ask::Open { .. } => AskState::Open,
                    Ask::Answered { choice } => AskState::Answered(*choice),
                    Ask::Elsewhere => AskState::Elsewhere,
                },
            },
            Body::TurnEnd => ChatBody::TurnEnd,
        };
        ChatItem { n: self.n, body }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ASKER: ClientId = 7;

    #[derive(Debug, Clone, Copy)]
    enum Event {
        Answer(u32),
        ToolEndOwn,
        ToolEndOther,
        User,
        TurnEnd,
        HangUpAsker,
        HangUpOther,
        End,
    }

    fn tool(key: &str, object: &str) -> ChatPost {
        ChatPost::ToolStart { key: key.into(), tool: "Bash".into(), object: object.into() }
    }

    /// A chat with a running tool `a` (rm x) and `b` (ls), and an ask for `a`, brought to `state`.
    fn chat_with_ask(state: AskState) -> (Chat, u64) {
        let mut c = Chat::default();
        c.post(1, tool("a", "rm x"));
        c.post(1, tool("b", "ls"));
        let ask = ChatPost::Ask { tool: "Bash".into(), object: "rm x".into(), detail: "rm x".into(), choices: vec!["Yes".into(), "No".into()] };
        assert!(c.post(ASKER, ask).is_empty());
        let n = c.n;
        match state {
            AskState::Open => {}
            AskState::Answered(choice) => assert_eq!(c.answer(n, choice), Some(Effect::AskAnswer { asker: ASKER, choice })),
            AskState::Elsewhere => c.hang_up(ASKER),
        }
        (c, n)
    }

    fn ask_state(c: &Chat, n: u64) -> AskState {
        match c.since(0).into_iter().find(|i| i.n == n).map(|i| i.body) {
            Some(ChatBody::Ask { state, .. }) => state,
            other => panic!("no ask {n}: {other:?}"),
        }
    }

    fn apply(c: &mut Chat, n: u64, e: Event) -> Vec<Effect> {
        let end = |key: &str| ChatPost::ToolEnd { key: key.into(), ok: true, duration_ms: 3 };
        match e {
            Event::Answer(choice) => c.answer(n, choice).into_iter().collect(),
            Event::ToolEndOwn => c.post(1, end("a")),
            Event::ToolEndOther => c.post(1, end("b")),
            Event::User => c.post(1, ChatPost::User { text: "go".into() }),
            Event::TurnEnd => c.post(1, ChatPost::TurnEnd),
            Event::HangUpAsker => {
                c.hang_up(ASKER);
                Vec::new()
            }
            Event::HangUpOther => {
                c.hang_up(1);
                Vec::new()
            }
            Event::End => c.end(),
        }
    }

    /// Every (ask state, event) pair: only an open ask moves, to the one state the model names, and its asker hears
    /// of it exactly when it still listens.
    #[test]
    fn every_ask_state_and_event_follow_the_model() {
        use AskState::*;
        let events = [
            Event::Answer(1),
            Event::Answer(2),
            Event::ToolEndOwn,
            Event::ToolEndOther,
            Event::User,
            Event::TurnEnd,
            Event::HangUpAsker,
            Event::HangUpOther,
            Event::End,
        ];
        for from in [Open, Answered(0), Elsewhere] {
            for e in events {
                let (mut c, n) = chat_with_ask(from);
                let rev = c.rev();
                let effects = apply(&mut c, n, e);
                let (want, heard) = match (from, e) {
                    (Open, Event::Answer(1)) => (Answered(1), vec![Effect::AskAnswer { asker: ASKER, choice: 1 }]),
                    (Open, Event::ToolEndOwn | Event::User | Event::TurnEnd | Event::End) => {
                        (Elsewhere, vec![Effect::AskDone(ASKER)])
                    }
                    (Open, Event::HangUpAsker) => (Elsewhere, vec![]),
                    (Open, Event::Answer(_) | Event::ToolEndOther | Event::HangUpOther) => (Open, vec![]),
                    (Answered(_) | Elsewhere, _) => (from, vec![]),
                };
                assert_eq!(ask_state(&c, n), want, "{from:?} + {e:?}");
                assert_eq!(effects, heard, "{from:?} + {e:?}");
                let ask_changed = c.since(rev).iter().any(|i| i.n == n);
                assert_eq!(ask_changed, want != from, "{from:?} + {e:?}: a viewer must get the ask exactly when it changed");
            }
        }
    }

    #[test]
    fn text_deltas_join_one_item_and_viewers_get_only_changes() {
        let mut c = Chat::default();
        let text = |delta: &str, done| ChatPost::Text { key: "m1".into(), delta: delta.into(), done };
        c.post(1, ChatPost::User { text: "hi".into() });
        let seen = c.rev();
        c.post(1, text("ALPHA ", false));
        c.post(1, text("done.", true));
        assert_eq!(c.since(seen), vec![ChatItem { n: 2, body: ChatBody::Text { text: "ALPHA done.".into(), done: true } }]);
        assert!(c.since(c.rev()).is_empty());
    }

    #[test]
    fn an_open_ask_pushed_out_of_the_kept_items_ends() {
        let (mut c, _) = chat_with_ask(AskState::Open);
        let mut effects = Vec::new();
        for i in 0..MAX_ITEMS {
            effects.extend(c.post(1, tool(&format!("k{i}"), "ls")));
        }
        assert_eq!(effects, vec![Effect::AskDone(ASKER)]);
        assert_eq!(c.since(0).len(), MAX_ITEMS);
    }

    /// The Chat a new viewer gets holds every kept item; it must stay a frame the viewer can read.
    #[test]
    fn the_kept_items_fit_one_frame_however_big_the_posts() {
        let mut c = Chat::default();
        let big = "x".repeat(MAX_TEXT * 2);
        for i in 0..200 {
            let choices = vec![big.clone(); MAX_CHOICES * 2];
            c.post(i, ChatPost::Ask { tool: big.clone(), object: big.clone(), detail: big.clone(), choices });
        }
        let msg = crate::proto::HolderMsg::Chat { id: 1, items: c.since(0) }.encode();
        assert!(msg.len() < MAX_BYTES + (64 << 10), "a Chat of {} bytes", msg.len());
        assert!(msg.len() < crate::proto::MAX_FRAME);
    }

    #[test]
    fn a_second_ask_from_one_asker_ends_its_first_and_new_text_starts_after_a_done_one() {
        let (mut c, first) = chat_with_ask(AskState::Open);
        let ask = ChatPost::Ask { tool: "Bash".into(), object: "ls".into(), detail: String::new(), choices: vec!["Yes".into()] };
        assert!(c.post(ASKER, ask).is_empty());
        assert_eq!(ask_state(&c, first), AskState::Elsewhere);
        assert_eq!(c.answer(c.n, 0), Some(Effect::AskAnswer { asker: ASKER, choice: 0 }));

        let text = |delta: &str, done| ChatPost::Text { key: "m".into(), delta: delta.into(), done };
        c.post(1, text("one", true));
        c.post(1, text("two", true));
        let texts: Vec<_> = c.since(0).into_iter().filter_map(|i| match i.body {
            ChatBody::Text { text, .. } => Some(text),
            _ => None,
        }).collect();
        assert_eq!(texts, ["one", "two"]);
    }
}
