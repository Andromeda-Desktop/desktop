//! Viewers of a session and who sets its size. The window that holds the pty fd is `Owner` in holder.rs; a
//! viewer gets no fd and works only through the holder. `E` is the viewers' screen engine: it lives exactly while
//! the session has a viewer, so a session nobody views parses nothing extra.

use crate::frame::{Frame, Screen};

pub type ClientId = u64;

/// The screen a viewer shows; `Worker` in the holder, a stub in tests.
pub trait Screens {
    /// The newest screen ready now; None while the engine starts.
    fn screen(&mut self) -> Option<&Screen>;
}

/// Where one viewer's frames stand. At most one frame is in flight, and the holder keeps at most two screens per
/// viewer, however slow it is.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Sync {
    /// `acked`: the frame the viewer last applied and its screen; None before the first.
    Idle { acked: Option<(u64, Screen)> },
    InFlight { sent: (u64, Screen) },
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Viewer {
    client: ClientId,
    sync: Sync,
    /// Per log, the newest mark this viewer got.
    delivered: [u64; 2],
}

/// The session's growing logs that viewers get after `View`, then as they grow, at most once per frame round.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Log {
    /// Marked by the newest ended command's number.
    Commands = 0,
    /// Marked by the chat's revision.
    Chat = 1,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Size {
    /// The fd client sets the size on its fd; with no fd client the pty keeps its last size.
    Window,
    /// Always a member of `Share::viewers`.
    Viewer(ClientId),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Viewed {
    Added,
    Already,
    /// The first viewer's engine did not start; nothing changed.
    NoEngine,
}

/// What `Share::end` hands over.
pub struct Ended<E> {
    pub viewers: Vec<ClientId>,
    pub engine: Option<E>,
    /// The number for a last frame; above every frame given out.
    pub seq: u64,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Share<E> {
    viewers: Vec<Viewer>,
    size: Size,
    /// Some exactly while `viewers` is not empty.
    engine: Option<E>,
    /// The engine may have changed, or an idle viewer may lack the newest screen, since the last `frames`.
    stale: bool,
    /// The last frame number given out.
    seq: u64,
    /// Per log, its newest mark.
    newest: [u64; 2],
}

impl<E> Default for Share<E> {
    fn default() -> Self {
        Self {
            viewers: Vec::new(),
            size: Size::Window,
            engine: None,
            stale: false,
            seq: 0,
            newest: [0; 2],
        }
    }
}

impl<E> Share<E> {
    pub fn viewers(&self) -> impl Iterator<Item = ClientId> + '_ {
        self.viewers.iter().map(|v| v.client)
    }

    pub fn size(&self) -> Size {
        self.size
    }

    pub fn is_viewer(&self, client: ClientId) -> bool {
        self.viewers.iter().any(|v| v.client == client)
    }

    pub fn engine(&mut self) -> Option<&mut E> {
        self.engine.as_mut()
    }

    pub fn engine_ref(&self) -> Option<&E> {
        self.engine.as_ref()
    }

    /// For an engine that fell behind; no change without viewers.
    pub fn replace_engine(&mut self, engine: E) {
        if self.engine.is_some() {
            self.engine = Some(engine);
            self.stale = true;
        }
    }

    /// The engine has a newer screen: the viewers then get frames.
    pub fn changed(&mut self) {
        self.stale |= self.engine.is_some();
    }

    /// True when `frames` may have a frame to send, or `log_sends` has something.
    pub fn wants_frames(&self) -> bool {
        self.stale && self.viewers.iter().any(|v| matches!(v.sync, Sync::Idle { .. }))
            || self.viewers.iter().any(|v| v.delivered != self.newest)
    }

    /// `log` grew to `mark`.
    pub fn set_newest(&mut self, log: Log, mark: u64) {
        self.newest[log as usize] = mark;
    }

    /// Each `ready` viewer that lacks part of `log`, with the mark it has; each then has it all. A viewer that is not
    /// ready keeps its mark and gets the rest in a later round.
    pub fn log_sends(&mut self, log: Log, ready: impl Fn(ClientId) -> bool) -> Vec<(ClientId, u64)> {
        let (i, newest) = (log as usize, self.newest[log as usize]);
        self.viewers
            .iter_mut()
            .filter(|v| v.delivered[i] < newest && ready(v.client))
            .map(|v| (v.client, std::mem::replace(&mut v.delivered[i], newest)))
            .collect()
    }

    /// The viewer applied frame `seq`. False (and no change) for any other frame than the one in flight.
    pub fn ack(&mut self, client: ClientId, seq: u64) -> bool {
        let Some(v) = self.viewers.iter_mut().find(|v| v.client == client) else {
            return false;
        };
        match &mut v.sync {
            Sync::InFlight { sent } if sent.0 == seq => {
                let sent = std::mem::take(sent);
                v.sync = Sync::Idle { acked: Some(sent) };
                self.stale = true;
                true
            }
            Sync::InFlight { .. } | Sync::Idle { .. } => false,
        }
    }

    /// `start` runs only for the first viewer.
    pub fn view(&mut self, client: ClientId, start: impl FnOnce() -> Option<E>) -> Viewed {
        if self.is_viewer(client) {
            return Viewed::Already;
        }
        if self.engine.is_none() {
            match start() {
                Some(e) => self.engine = Some(e),
                None => return Viewed::NoEngine,
            }
        }
        self.viewers.push(Viewer { client, sync: Sync::Idle { acked: None }, delivered: [0; 2] });
        self.stale = true;
        Viewed::Added
    }

    /// True when the size went back to the window because `client` held it.
    pub fn unview(&mut self, client: ClientId) -> bool {
        self.viewers.retain(|v| v.client != client);
        if self.viewers.is_empty() {
            self.engine = None;
        }
        if self.size == Size::Viewer(client) {
            self.size = Size::Window;
            return true;
        }
        false
    }

    /// False (and no change) when `to` names a client that does not view.
    pub fn take_size(&mut self, to: Size) -> bool {
        if let Size::Viewer(c) = to
            && !self.is_viewer(c)
        {
            return false;
        }
        self.size = to;
        true
    }

    /// True when `client` held the size and gave it back to the window.
    pub fn release_size(&mut self, client: ClientId) -> bool {
        if self.size == Size::Viewer(client) {
            self.size = Size::Window;
            return true;
        }
        false
    }

    /// Drops every viewer and the engine (the session ended, or the engine failed); returns them.
    pub fn end(&mut self) -> Ended<E> {
        self.size = Size::Window;
        self.stale = false;
        self.seq += 1;
        Ended {
            viewers: std::mem::take(&mut self.viewers).into_iter().map(|v| v.client).collect(),
            engine: self.engine.take(),
            seq: self.seq,
        }
    }
}

impl<E: Screens> Share<E> {
    /// A frame for each idle viewer whose screen is not the newest; each of them then has it in flight.
    pub fn frames(&mut self) -> Vec<(ClientId, Frame)> {
        let mut out = Vec::new();
        let Some(engine) = self.engine.as_mut() else {
            return out;
        };
        self.stale = false;
        // A starting engine wakes the holder when ready, which marks the share stale again.
        let Some(screen) = engine.screen() else {
            return out;
        };
        for v in &mut self.viewers {
            let Sync::Idle { acked } = &mut v.sync else {
                continue;
            };
            if acked.as_ref().is_some_and(|(_, s)| s == screen) {
                continue;
            }
            self.seq += 1;
            let frame = screen.diff(acked.as_ref().map(|(n, s)| (*n, s)), self.seq);
            v.sync = Sync::InFlight { sent: (self.seq, screen.clone()) };
            out.push((v.client, frame));
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The engine is the number of the start that made it.
    type S = Share<u32>;

    fn holds(s: &S) {
        assert_eq!(
            s.engine.is_some(),
            !s.viewers.is_empty(),
            "engine without viewers or viewers without one: {s:?}"
        );
        let mut v: Vec<ClientId> = s.viewers().collect();
        v.sort_unstable();
        v.dedup();
        assert_eq!(v.len(), s.viewers.len(), "a viewer twice: {s:?}");
        if let Size::Viewer(c) = s.size {
            assert!(s.is_viewer(c), "size held by a non-viewer: {s:?}");
        }
    }

    /// Every sequence of up to 5 events over 3 clients keeps the invariants; one engine serves all viewers
    /// until the last leaves.
    #[test]
    fn every_event_sequence_keeps_size_with_a_viewer() {
        #[derive(Clone, Copy, Debug)]
        enum Ev {
            View(ClientId),
            ViewFails(ClientId),
            Unview(ClientId),
            Release(ClientId),
            Take(Size),
            End,
        }
        let mut events = vec![Ev::End, Ev::Take(Size::Window)];
        for c in 1..=3 {
            events.extend([
                Ev::View(c),
                Ev::ViewFails(c),
                Ev::Unview(c),
                Ev::Release(c),
                Ev::Take(Size::Viewer(c)),
            ]);
        }
        let mut stack = vec![(S::default(), 0usize)];
        let mut starts = 0u32;
        while let Some((s, depth)) = stack.pop() {
            holds(&s);
            if depth == 5 {
                continue;
            }
            for &e in &events {
                let mut next = s.clone();
                match e {
                    Ev::View(c) => {
                        let was = next.is_viewer(c);
                        let engine = next.engine;
                        starts += 1;
                        let got = next.view(c, || Some(starts));
                        assert_eq!(got, if was { Viewed::Already } else { Viewed::Added });
                        assert!(next.is_viewer(c));
                        if engine.is_some() {
                            assert_eq!(next.engine, engine, "a second viewer replaced the engine");
                        }
                    }
                    Ev::ViewFails(c) => {
                        let got = next.view(c, || None);
                        if s.engine.is_none() {
                            assert_eq!(got, Viewed::NoEngine);
                            assert_eq!(next, s, "a failed start changed state");
                        } else {
                            assert_ne!(got, Viewed::NoEngine, "an engine started twice");
                        }
                    }
                    Ev::Unview(c) => {
                        let held = next.size == Size::Viewer(c);
                        assert_eq!(next.unview(c), held);
                        assert!(!next.is_viewer(c));
                    }
                    Ev::Release(c) => {
                        let held = next.size == Size::Viewer(c);
                        assert_eq!(next.release_size(c), held);
                        assert_eq!(next.size, if held { Size::Window } else { s.size });
                        assert_eq!(next.is_viewer(c), s.is_viewer(c), "a release changed the viewers");
                    }
                    Ev::Take(to) => {
                        if next.take_size(to) {
                            assert_eq!(next.size, to);
                        } else {
                            assert_eq!(next, s, "a refused take changed state");
                        }
                    }
                    Ev::End => {
                        next.end();
                        assert_eq!(next, S { seq: next.seq, ..S::default() });
                    }
                }
                stack.push((next, depth + 1));
            }
        }
    }

    /// The screen is None while the engine starts.
    #[derive(Debug, Clone, PartialEq, Eq, Default)]
    struct Stub(Option<Screen>);
    impl Screens for Stub {
        fn screen(&mut self) -> Option<&Screen> {
            self.0.as_ref()
        }
    }

    /// Seeded joins, leaves, engine starts, screen changes, command ends, frame rounds and acks (right and wrong) over
    /// 3 viewers that apply what they get. After each frame round every viewer has a frame in flight or shows the
    /// newest screen, and every viewer that was not stalled has every ended command exactly once since it joined; a
    /// starting engine sends no frame and wants no frame round; a viewer always shows the screen of the frame it last applied; no
    /// round sends while `wants_frames` is false.
    #[test]
    fn every_viewer_reaches_the_newest_screen_one_frame_at_a_time() {
        for seed in 1..=300u64 {
            let mut r = seed.wrapping_mul(0x9e37_79b9_7f4a_7c15);
            let mut next = || {
                r ^= r << 13;
                r ^= r >> 7;
                r ^= r << 17;
                r
            };
            let mut s: Share<Stub> = Share::default();
            let mut shown: [Option<(u64, Screen)>; 3] = Default::default();
            let mut inbox: [Vec<Frame>; 3] = Default::default();
            let mut title = 0u32;
            let (mut ended, mut got) = (0u64, [0u64; 3]);
            for step in 0..120 {
                let ctx = format!("seed {seed} step {step}");
                let c = (next() % 3) as usize;
                let id = c as ClientId + 1;
                match next() % 7 {
                    0 => {
                        if s.view(id, || Some(Stub(None))) == Viewed::Added
                        {
                            shown[c] = None;
                            inbox[c].clear();
                            got[c] = 0;
                        }
                    }
                    1 => {
                        s.unview(id);
                        inbox[c].clear();
                    }
                    2 => {
                        if let Some(e) = s.engine() {
                            title += 1;
                            let started = Screen { rows: 1, lines: vec![crate::frame::Line::default()], ..Screen::default() };
                            e.0.get_or_insert(started).title = title.to_string();
                        }
                        s.changed();
                    }
                    3 => {
                        let wanted = s.wants_frames();
                        let frames = s.frames();
                        let stalled = (next() % 2) as ClientId + 1;
                        let commands = s.log_sends(Log::Commands, |v| v != stalled);
                        assert!(wanted || frames.is_empty() && commands.is_empty(), "{ctx}: a send while nothing was wanted");
                        for (to, had) in commands {
                            let i = (to - 1) as usize;
                            assert_eq!(had, got[i], "{ctx}: viewer {to} would get commands twice or miss some");
                            got[i] = ended;
                        }
                        for v in s.viewers.iter().filter(|v| v.client != stalled) {
                            assert_eq!(got[(v.client - 1) as usize], ended, "{ctx}: viewer {} lacks commands", v.client);
                        }
                        let starting = s.engine.as_ref().is_some_and(|e| e.0.is_none());
                        assert!(!starting || frames.is_empty(), "{ctx}: frames from a starting engine");
                        for (to, f) in frames {
                            let i = (to - 1) as usize;
                            assert!(inbox[i].is_empty(), "{ctx}: a second frame in flight");
                            inbox[i].push(f);
                        }
                        assert!(!starting || !s.stale, "{ctx}: a starting engine wants frame rounds");
                        let newest = s.engine.as_ref().and_then(|e| e.0.clone());
                        for v in s.viewers.iter().filter(|_| !starting) {
                            match &v.sync {
                                Sync::InFlight { .. } => {}
                                Sync::Idle { acked } => assert_eq!(
                                    acked.as_ref().map(|a| &a.1),
                                    newest.as_ref(),
                                    "{ctx}: an idle viewer left behind"
                                ),
                            }
                        }
                    }
                    4 => {
                        if let Some(f) = inbox[c].pop() {
                            let mut screen = shown[c].as_ref().map(|x| x.1.clone()).unwrap_or_default();
                            let applied = shown[c].as_ref().map_or(0, |x| x.0);
                            assert!(screen.apply(&f, applied), "{ctx}: a frame on the wrong base");
                            shown[c] = Some((f.seq, screen));
                            assert!(s.ack(id, f.seq), "{ctx}: the ack of the frame in flight was refused");
                        }
                    }
                    5 => {
                        ended += 1;
                        s.set_newest(Log::Commands, ended);
                    }
                    _ => {
                        let before = s.clone();
                        assert!(!s.ack(id, next() % 4 + s.seq + 1), "{ctx}: an ack of an unsent frame");
                        assert_eq!(s, before, "{ctx}: a wrong ack changed state");
                    }
                }
                for v in &s.viewers {
                    let i = (v.client - 1) as usize;
                    if let (Sync::Idle { acked: Some(a) }, Some(sh)) = (&v.sync, &shown[i]) {
                        assert_eq!(a, sh, "{ctx}: the holder and viewer {} disagree", v.client);
                    }
                }
            }
        }
    }
}
