//! What the user lets one agent reach. The only place that decides it; no I/O.

use std::collections::BTreeSet;

/// The part of the desktop an agent may see and act on.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Scope {
    /// A hidden desktop of its own, never the user's windows.
    Separate,
    Windows(BTreeSet<String>),
    All,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Access {
    /// Never asked, or stopped by the user: the next call asks.
    None,
    Asking,
    Starting,
    Running(Scope),
    Paused(Scope),
    /// The user works on its hidden desktop, and it waits.
    Taken,
    /// The user said no. It holds until the agent's program ends, so an agent cannot nag.
    Refused,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Event {
    Ask,
    Started,
    Allow(Scope),
    Refuse,
    /// The sheet went away without an answer.
    Dismiss,
    Pause,
    Resume,
    TakeOver,
    /// Nobody shows the user that they are in control.
    Unwatched,
    Stop,
    WindowClosed(String),
    /// `window` is a dialog of `of`: it comes with the window it belongs to.
    Dialog {
        window: String,
        of: String,
    },
}

impl Access {
    /// The access after `event`; `None` when the event does not apply.
    pub fn after(&self, event: Event) -> Option<Self> {
        match (self, event) {
            (Self::None, Event::Ask) => Some(Self::Asking),
            (Self::Asking, Event::Allow(Scope::Separate)) => Some(Self::Starting),
            (Self::Starting, Event::Started) | (Self::Taken, Event::Resume) => Some(Self::Running(Scope::Separate)),
            (Self::Asking, Event::Allow(Scope::Windows(ids))) if ids.is_empty() => None,
            (Self::Asking, Event::Allow(scope)) => Some(Self::Running(scope)),
            (Self::Asking, Event::Refuse) => Some(Self::Refused),
            (Self::Asking, Event::Unwatched)
            | (Self::Asking | Self::Starting, Event::Dismiss)
            | (Self::Starting | Self::Running(_) | Self::Paused(_) | Self::Taken, Event::Stop) => Some(Self::None),
            (Self::Running(scope), Event::Pause) => Some(Self::Paused(scope.clone())),
            (Self::Paused(scope), Event::Resume) => Some(Self::Running(scope.clone())),
            (Self::Running(Scope::Separate) | Self::Paused(Scope::Separate), Event::TakeOver) => Some(Self::Taken),
            (Self::Taken, Event::Pause | Event::Unwatched) => Some(Self::Paused(Scope::Separate)),
            (Self::Running(Scope::Windows(ids)), Event::WindowClosed(id)) => without(ids, &id, Self::Running),
            (Self::Paused(Scope::Windows(ids)), Event::WindowClosed(id)) => without(ids, &id, Self::Paused),
            (Self::Running(Scope::Windows(ids)), Event::Dialog { window, of }) => {
                with(ids, window, &of).map(Self::Running)
            }
            (Self::Paused(Scope::Windows(ids)), Event::Dialog { window, of }) => {
                with(ids, window, &of).map(Self::Paused)
            }
            _ => None,
        }
    }
}

fn with(ids: &BTreeSet<String>, window: String, of: &str) -> Option<Scope> {
    if !ids.contains(of) || ids.contains(&window) {
        return None;
    }
    let mut ids = ids.clone();
    ids.insert(window);
    Some(Scope::Windows(ids))
}

/// The last picked window takes the access with it.
fn without(ids: &BTreeSet<String>, id: &str, state: fn(Scope) -> Access) -> Option<Access> {
    let mut left = ids.clone();
    left.remove(id).then(|| if left.is_empty() { Access::None } else { state(Scope::Windows(left)) })
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    fn windows(ids: &[&str]) -> Scope {
        Scope::Windows(ids.iter().map(|id| (*id).to_owned()).collect())
    }

    fn scope(access: &Access) -> Option<&Scope> {
        match access {
            Access::Running(scope) | Access::Paused(scope) => Some(scope),
            Access::Taken => Some(&Scope::Separate),
            Access::None | Access::Asking | Access::Starting | Access::Refused => None,
        }
    }

    #[test]
    fn every_pair_keeps_the_rules() {
        let scopes = [Scope::Separate, windows(&["w1"]), windows(&["w1", "w2"]), Scope::All];
        let mut states = vec![Access::None, Access::Asking, Access::Starting, Access::Refused, Access::Taken];
        states.extend(scopes.iter().cloned().flat_map(|s| [Access::Running(s.clone()), Access::Paused(s)]));
        let mut events = vec![Event::Ask, Event::Refuse, Event::Dismiss, Event::Pause, Event::Resume, Event::Stop];
        events.push(Event::Started);
        events.extend([Event::TakeOver, Event::Unwatched]);
        events.extend(["w1", "w9"].map(|id| Event::WindowClosed(id.to_owned())));
        events.extend(
            [("w3", "w1"), ("w3", "w9"), ("w1", "w2")]
                .map(|(window, of)| Event::Dialog { window: window.to_owned(), of: of.to_owned() }),
        );
        events.extend(scopes.into_iter().chain([windows(&[])]).map(Event::Allow));
        assert_eq!(Access::Asking.after(Event::Allow(Scope::Separate)), Some(Access::Starting));
        assert_eq!(Access::Starting.after(Event::Started), Some(Access::Running(Scope::Separate)));
        for event in [Event::Dismiss, Event::Stop] {
            assert_eq!(Access::Starting.after(event), Some(Access::None));
        }

        for state in &states {
            for event in &events {
                let Some(next) = state.after(event.clone()) else { continue };
                assert_ne!(*state, Access::Refused, "a refusal ended by {event:?}");
                assert_ne!(scope(&next), Some(&windows(&[])), "access to no window");
                if next == Access::Starting {
                    assert_eq!((state, event), (&Access::Asking, &Event::Allow(Scope::Separate)));
                }
                match (scope(state), scope(&next)) {
                    (None, Some(Scope::Separate)) => assert_eq!((state, event), (&Access::Starting, &Event::Started)),
                    (None, Some(new)) => {
                        assert_eq!((state, event), (&Access::Asking, &Event::Allow(new.clone())), "access unasked");
                    }
                    (Some(Scope::Windows(old)), Some(Scope::Windows(new))) => {
                        let joined: Vec<_> = new.difference(old).collect();
                        match event {
                            Event::Dialog { window, of } => {
                                assert_eq!(joined, [window]);
                                assert!(old.contains(of), "a dialog of another window joined");
                            }
                            _ => assert!(joined.is_empty()),
                        }
                    }
                    (Some(old), Some(new)) => assert_eq!(old, new, "access changed by {event:?}"),
                    (_, None) => {}
                }
                if matches!((state, &next), (Access::Paused(_) | Access::Taken, Access::Running(_))) {
                    assert_eq!(*event, Event::Resume);
                }
                if next == Access::Taken {
                    assert_eq!(*event, Event::TakeOver);
                }
                assert!(*event != Event::Unwatched || !matches!(next, Access::Asking | Access::Taken));
            }
            let ends = |event| state.after(event) == Some(Access::None);
            assert!(scope(state).is_none() || ends(Event::Stop), "{state:?} cannot be stopped");
        }
    }
}
