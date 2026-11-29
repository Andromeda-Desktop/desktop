//! Viewers of a session and who sets its size. The window that holds the pty fd is `Owner` in holder.rs; a
//! viewer gets no fd and works only through the holder.

pub type ClientId = u64;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Size {
    /// The fd client sets the size on its fd; with no fd client the pty keeps its last size.
    Window,
    /// Always a member of `Share::viewers`.
    Viewer(ClientId),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Share {
    viewers: Vec<ClientId>,
    size: Size,
}

impl Default for Share {
    fn default() -> Self {
        Self {
            viewers: Vec::new(),
            size: Size::Window,
        }
    }
}

impl Share {
    pub fn viewers(&self) -> &[ClientId] {
        &self.viewers
    }

    pub fn size(&self) -> Size {
        self.size
    }

    pub fn is_viewer(&self, client: ClientId) -> bool {
        self.viewers.contains(&client)
    }

    /// False when `client` already views.
    pub fn view(&mut self, client: ClientId) -> bool {
        if self.is_viewer(client) {
            return false;
        }
        self.viewers.push(client);
        true
    }

    /// True when the size went back to the window because `client` held it.
    pub fn unview(&mut self, client: ClientId) -> bool {
        self.viewers.retain(|&c| c != client);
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
        std::mem::take(&mut self.viewers)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn holds(s: &Share) {
        let mut v = s.viewers.clone();
        v.sort_unstable();
        v.dedup();
        assert_eq!(v.len(), s.viewers.len(), "a viewer twice: {s:?}");
        if let Size::Viewer(c) = s.size {
            assert!(s.is_viewer(c), "size held by a non-viewer: {s:?}");
        }
    }

    /// Every sequence of up to 5 events over 3 clients keeps both invariants.
    #[test]
    fn every_event_sequence_keeps_size_with_a_viewer() {
        #[derive(Clone, Copy, Debug)]
        enum Ev {
            View(ClientId),
            Unview(ClientId),
            Take(Size),
            End,
        }
        let mut events = vec![Ev::End, Ev::Take(Size::Window)];
        for c in 1..=3 {
            events.extend([Ev::View(c), Ev::Unview(c), Ev::Take(Size::Viewer(c))]);
        }
        let mut stack = vec![(Share::default(), 0usize)];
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
                        assert_eq!(next.view(c), !was);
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
                        assert_eq!(next, Share::default());
                    }
                }
                stack.push((next, depth + 1));
            }
        }
    }
}
