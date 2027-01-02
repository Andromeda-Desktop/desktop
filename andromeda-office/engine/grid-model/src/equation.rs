//! Equations are kept in the file and shown as the picture or the text they carry; nothing here sets them.
//! GridCraft has a crate for that (`gridcraft-math`), which is not taken over; this stands in its place.

/// The longest source that is looked at.
pub const MAX_SOURCE_BYTES: usize = 64 * 1024;

#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct MathError {
    pub span: Option<(usize, usize)>,
    pub message: String,
}

pub static SOURCE_TOO_LONG: std::sync::LazyLock<MathError> = std::sync::LazyLock::new(|| MathError { span: None, message: "too long".to_owned() });

#[derive(Clone, Debug, Default, PartialEq)]
pub struct MathList {
    pub width: f32,
    pub height: f32,
    pub depth: f32,
}

fn not_here() -> MathError {
    MathError { span: None, message: "equations are not set here".to_owned() }
}

/// # Errors
/// Always.
pub fn layout(_source: &str) -> Result<MathList, MathError> {
    Err(not_here())
}

/// # Errors
/// Always.
pub fn check(_source: &str) -> Result<(), MathError> {
    Err(not_here())
}

/// # Errors
/// Always.
pub fn to_omml(_source: &str, _points: f32, _color: Option<[u8; 3]>) -> Result<String, MathError> {
    Err(not_here())
}

impl MathList {
    #[must_use]
    pub fn total_height(&self) -> f32 {
        self.height + self.depth
    }
}
