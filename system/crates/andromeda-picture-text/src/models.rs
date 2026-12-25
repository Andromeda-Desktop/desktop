//! What the picture text list says about a model beside its files, and where a model's files are.

use crate::script::Script;
use serde::Deserialize;
use std::path::{Path, PathBuf};

pub const FOLDER: &str = "picture-text";

/// The files of the included model: the detector, the two Latin readers and the classifier that turns lines.
pub const DETECT: &str = "detect.onnx";
pub const FAST: &str = "fast.onnx";
pub const ACCURATE: &str = "accurate.onnx";
pub const TURN: &str = "turn.onnx";
/// The one file of a downloaded model: its reader.
pub const READ: &str = "read.onnx";

pub type Model = andromeda_models::Model<About>;

#[derive(Clone, Debug, Deserialize)]
pub struct About {
    /// The scripts it reads, apart by spaces.
    pub scripts: String,
    /// Part of the package: under the list's folder, not downloaded.
    #[serde(default)]
    pub included: bool,
}

/// The dictionary of a reader, shipped beside the list: the fast reader's is "fast", the others have their model's.
pub fn keys(shipped: &Path, reader: &str) -> PathBuf {
    shipped.join("keys").join(format!("{reader}.txt"))
}

/// The downloaded reader of a script.
pub fn downloaded(data: &Path, script: Script) -> PathBuf {
    data.join(script.name()).join(READ)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_shipped_list_has_the_included_latin_model_and_a_download_for_each_other_script() {
        let models: Vec<Model> =
            andromeda_models::parse(include_str!("../../../data/picture-text-models.toml")).unwrap();
        let names: Vec<_> = models.iter().map(|m| (m.name.as_str(), m.about.included)).collect();
        let mut wanted = vec![("latin", true)];
        wanted.extend(Script::OTHERS.map(|s| (s.name(), false)));
        assert_eq!(names, wanted);
        let files = |i: usize| models[i].files.iter().map(|f| f.file.as_str()).collect::<Vec<_>>();
        assert_eq!(files(0), [DETECT, FAST, ACCURATE, TURN]);
        assert!((1..4).all(|i| files(i) == [READ]));
    }
}
