//! What the speech list says about a model beside its files.

use serde::Deserialize;

pub const FOLDER: &str = "speech";

pub type Model = andromeda_models::Model<About>;

#[derive(Clone, Copy, Debug, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    Voice,
    Listen,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Self::Voice => "voice",
            Self::Listen => "listen",
        }
    }
}

#[derive(Clone, Debug, Deserialize)]
pub struct About {
    pub kind: Kind,
    pub language: String,
}

impl About {
    /// Whether `language` is one of its tags, which stand apart by spaces.
    pub fn speaks(&self, language: &str) -> bool {
        self.language.split_whitespace().any(|tag| tag == language)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_shipped_list_is_valid_and_has_a_voice_and_a_listening_model() {
        let models: Vec<Model> = andromeda_models::parse(include_str!("../../../data/speech-models.toml")).unwrap();
        for kind in [Kind::Voice, Kind::Listen] {
            assert!(models.iter().any(|m| m.about.kind == kind && m.about.speaks("en")));
        }
    }
}
