//! Andromeda's own: what stands in for the fonts that Nepali and Hindi documents name.

const PREETI: &[&str] = &["Andromeda Preeti Keys"];
const HIMALI: &[&str] = &["Andromeda Himali Keys"];
const BISHALL: &[&str] = &["Andromeda Bishall Keys"];
const PLAIN: &[&str] = &["Noto Sans Devanagari", "Lohit Devanagari", "Mukta", "Kalimati", "Noto Sans"];
const BOOK: &[&str] = &["Noto Serif Devanagari", "Tiro Devanagari Hindi", "Kalimati", "Noto Sans Devanagari", "Lohit Devanagari", "Noto Serif"];

/// Preeti and its kin draw Nepali in the places of Latin letters, so only a font made the same way can stand in: the
/// names go with andromeda-preview/fonts/30-andromeda-old-nepali.conf. The fonts for Devanagari of Word itself come
/// after them. `family` is in lower case.
pub(crate) fn substitutes(family: &str) -> Option<&'static [&'static str]> {
    Some(match family {
        "preeti" | "preeti normal" | "preeti bold" | "preeti modified" | "kantipur" | "sagarmatha" | "ganess" | "ganesh" | "aakriti"
        | "navjeevan" | "shreenath" | "himalli" | "himalb" | "himallbold" | "himal bold" | "jagahimali" => PREETI,
        "himali" | "fontasy himali" | "fontasy_himali_tt" | "fontasy_himali_tt normal" | "pcs nepali" | "suryodaya" => HIMALI,
        "bishall" => BISHALL,
        "mangal" | "nirmala ui" | "utsaah" | "kalimati" | "kanjirowa" | "devanagari mt" | "devanagari sangam mn" => PLAIN,
        "kokila" | "aparajita" | "sanskrit text" | "sanskrit 2003" => BOOK,
        _ => return None,
    })
}
