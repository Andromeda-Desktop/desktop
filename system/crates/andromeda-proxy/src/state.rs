//! What one proxy of the list is doing. No I/O.

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Reason {
    NoAnswer,
    WrongPassword,
    NeedsPassword,
    WindowsSignIn,
    SetupFile,
}

impl Reason {
    pub fn name(self) -> &'static str {
        match self {
            Self::NoAnswer => "no-answer",
            Self::WrongPassword => "wrong-password",
            Self::NeedsPassword => "needs-password",
            Self::WindowsSignIn => "windows-sign-in",
            Self::SetupFile => "setup-file",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Off,
    /// Its network is not the one in use, or another proxy wins.
    Waiting,
    InUse,
    /// In use, and its last try failed.
    Failing(Reason),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Event {
    SwitchedOn,
    SwitchedOff,
    Chosen,
    NotChosen,
    /// Its settings or the network changed: an earlier failure says nothing about the next try.
    Changed,
    Succeeded,
    Failed(Reason),
    /// Its setup file was read, or answered.
    FileRead,
}

impl State {
    #[must_use]
    pub fn after(self, event: Event) -> Self {
        match (self, event) {
            (_, Event::SwitchedOff)
            | (
                Self::Off,
                Event::Chosen
                | Event::NotChosen
                | Event::Changed
                | Event::Succeeded
                | Event::Failed(_)
                | Event::FileRead,
            ) => Self::Off,
            (Self::Off, Event::SwitchedOn) | (Self::Waiting | Self::InUse | Self::Failing(_), Event::NotChosen) => {
                Self::Waiting
            }
            (
                Self::Waiting,
                Event::SwitchedOn | Event::Changed | Event::Succeeded | Event::Failed(_) | Event::FileRead,
            ) => Self::Waiting,
            (Self::Waiting, Event::Chosen)
            | (Self::InUse, Event::SwitchedOn | Event::Chosen | Event::Changed | Event::Succeeded | Event::FileRead)
            | (Self::Failing(_), Event::Changed | Event::Succeeded)
            | (Self::Failing(Reason::SetupFile), Event::FileRead) => Self::InUse,
            (Self::InUse | Self::Failing(_), Event::Failed(reason))
            | (Self::Failing(reason), Event::SwitchedOn | Event::Chosen)
            | (
                Self::Failing(
                    reason @ (Reason::NoAnswer | Reason::WrongPassword | Reason::NeedsPassword | Reason::WindowsSignIn),
                ),
                Event::FileRead,
            ) => Self::Failing(reason),
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Off => "off",
            Self::Waiting => "waiting",
            Self::InUse => "in-use",
            Self::Failing(_) => "failing",
        }
    }

    /// Empty unless failing.
    pub fn reason(self) -> &'static str {
        match self {
            Self::Failing(reason) => reason.name(),
            Self::Off | Self::Waiting | Self::InUse => "",
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_pair_keeps_the_rules() {
        let reasons =
            [Reason::NoAnswer, Reason::WrongPassword, Reason::NeedsPassword, Reason::WindowsSignIn, Reason::SetupFile];
        let mut states = vec![State::Off, State::Waiting, State::InUse];
        states.extend(reasons.map(State::Failing));
        let mut events = vec![
            Event::SwitchedOn,
            Event::SwitchedOff,
            Event::Chosen,
            Event::NotChosen,
            Event::Changed,
            Event::Succeeded,
            Event::FileRead,
        ];
        events.extend(reasons.map(Event::Failed));
        for &state in &states {
            for &event in &events {
                let next = state.after(event);
                if state == State::Off && event != Event::SwitchedOn {
                    assert_eq!(next, State::Off, "{event:?} switched a proxy on");
                }
                if let State::Failing(reason) = next {
                    assert!(event == Event::Failed(reason) || state == next, "{state:?} {event:?}");
                    assert!(matches!(state, State::InUse | State::Failing(_)), "a proxy not in use failed");
                }
                if next == State::InUse && state != State::InUse {
                    let read = event == Event::FileRead && state == State::Failing(Reason::SetupFile);
                    assert!(read || matches!(event, Event::Chosen | Event::Changed | Event::Succeeded));
                }
                if event == Event::FileRead && state != State::Failing(Reason::SetupFile) {
                    assert_eq!(next, state, "a read file ends nothing but its own failure");
                }
                assert_eq!(next == State::Off, event == Event::SwitchedOff || (state == State::Off && next == state));
            }
        }
    }
}
