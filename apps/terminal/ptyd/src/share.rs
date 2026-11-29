//! Viewers of a session and who sets its size. The window that holds the pty fd is `Owner` in holder.rs; a
//! viewer gets no fd and works only through the holder. `E` is the viewers' screen engine: it lives exactly while
//! the session has a viewer, so a session nobody views parses nothing extra.

pub type ClientId = u64;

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

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Share<E> {
    viewers: Vec<ClientId>,
    size: Size,
    /// Some exactly while `viewers` is not empty.
    engine: Option<E>,
}

impl<E> Default for Share<E> {
    fn default() -> Self {
        Self {
            viewers: Vec::new(),
            size: Size::Window,
            engine: None,
        }
    }
}

impl<E> Share<E> {
    pub fn viewers(&self) -> &[ClientId] {
        &self.viewers
    }

    pub fn size(&self) -> Size {
        self.size
    }

    pub fn is_viewer(&self, client: ClientId) -> bool {
        self.viewers.contains(&client)
    }

    pub fn engine(&mut self) -> Option<&mut E> {
        self.engine.as_mut()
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
        self.viewers.push(client);
        Viewed::Added
    }

    /// True when the size went back to the window because `client` held it.
    pub fn unview(&mut self, client: ClientId) -> bool {
        self.viewers.retain(|&c| c != client);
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

    /// Drops every viewer (the session ended); returns them.
    pub fn end(&mut self) -> Vec<ClientId> {
        self.size = Size::Window;
        self.engine = None;
        std::mem::take(&mut self.viewers)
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
        let mut v = s.viewers.clone();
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
            Take(Size),
            End,
        }
        let mut events = vec![Ev::End, Ev::Take(Size::Window)];
        for c in 1..=3 {
            events.extend([
                Ev::View(c),
                Ev::ViewFails(c),
                Ev::Unview(c),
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
                    Ev::Take(to) => {
                        if next.take_size(to) {
                            assert_eq!(next.size, to);
                        } else {
                            assert_eq!(next, s, "a refused take changed state");
                        }
                    }
                    Ev::End => {
                        next.end();
                        assert_eq!(next, S::default());
                    }
                }
                stack.push((next, depth + 1));
            }
        }
    }
}
