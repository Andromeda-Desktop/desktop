//! Lines that apt prints, read the same way by the app store and by andromeda-update-helper.

/// Bytes to download in `--print-uris`: `'address' file bytes hash` lines. A file that is here already costs nothing.
pub fn uri_bytes(text: &str) -> u64 {
    let lines = text.lines().filter(|line| line.starts_with('\'') && !line.starts_with("'file:"));
    lines.filter_map(|line| line.split_whitespace().nth(2)?.parse::<u64>().ok()).sum()
}

/// The packages that apt cannot find for an install, in either way it tells: " notes : Depends: libold (>= 1) but it is
/// not installable", where the next lines of the same package start with "Depends:", and since apt 3 "notes Depends libold
/// (>= 1)" with "but none of the choices are installable:" under it.
pub fn missing(text: &str) -> Vec<String> {
    let first = |needs: &str| needs.trim().split([' ', ':', '|']).next().unwrap_or_default().to_owned();
    // One that exists and still does not come only tells that something behind it is missing.
    let (mut found, mut held): (Vec<String>, Vec<String>) = Default::default();
    let mut last = "";
    for line in text.lines() {
        if line.trim().starts_with("but none of the choices are installable") {
            let needs = last.split_once(" Depends ").or_else(|| last.split_once(" PreDepends "));
            found.extend(needs.map(|(_, needs)| first(needs)));
        } else if let Some((needs, why)) = line.split_once("Depends: ").and_then(|(_, rest)| rest.split_once(" but ")) {
            if why.contains("not installable") || why.contains("is to be installed") {
                found.push(first(needs));
            } else if why.contains("not going to be installed") {
                held.push(first(needs));
            }
        }
        last = line;
    }
    let mut names = if found.is_empty() { held } else { found };
    let mut seen = std::collections::HashSet::new();
    names.retain(|name| !name.is_empty() && seen.insert(name.clone()));
    names
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_what_comes_over_the_network_counts() {
        let text = "'http://a/b_1%2b1.deb' b_1+1.deb 191112 MD5Sum:9c\n'http://a/c.deb' c.deb 88 SHA256:1\n\
                    'file:/tmp/x/app.deb' app.deb 5000 SHA256:2\nReading 7 8 9\n";
        assert_eq!(uri_bytes(text), 191_200);
    }

    #[test]
    fn a_missing_package_has_a_name() {
        let old = "Reading package lists...\n notes : Depends: libold:amd64 (>= 1) but it is not installable\n         \
                   PreDepends: libc6 (>= 9) but 2.42 is to be installed\n         Depends: libold but it is not installable\n";
        assert_eq!(missing(old), ["libold", "libc6"]);
        let new = "E: Unable to satisfy dependencies. Reached two conflicting assignments:\n   \
                   1. notes:amd64=1.0 is selected for install\n   2. notes:amd64 Depends libold (>= 2) | libolder\n      \
                   but none of the choices are installable:\n      [no choices]\n";
        assert_eq!(missing(new), ["libold"]);
        let held = "notes : Depends: libhere but it is not going to be installed\n";
        assert_eq!(missing(&format!("{held}{new}")), ["libold"]);
        assert_eq!(missing(held), ["libhere"]);
        assert!(missing("Reading package lists...").is_empty());
    }
}
