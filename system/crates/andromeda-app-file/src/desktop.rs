//! Desktop files and `AppStream` files: only the few lines the store needs.

use quick_xml::Reader;
use quick_xml::events::Event;

/// The [Desktop Entry] of a desktop file.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Entry {
    lines: Vec<(String, String)>,
}

impl Entry {
    pub fn read(text: &str) -> Self {
        let mut lines = Vec::new();
        let mut inside = false;
        for line in text.lines().map(str::trim) {
            if line.starts_with('[') {
                inside = line == "[Desktop Entry]";
            } else if inside
                && !line.starts_with('#')
                && let Some((key, value)) = line.split_once('=')
            {
                lines.push((key.trim_end().to_owned(), value.trim_start().to_owned()));
            }
        }
        Self { lines }
    }

    pub fn get(&self, key: &str) -> &str {
        self.lines.iter().find(|(k, _)| k == key).map_or("", |(_, v)| v)
    }

    /// The value for the first of `languages` that has one (`ne_NP`, then `ne`), else the plain one.
    pub fn text(&self, key: &str, languages: &[String]) -> String {
        for language in languages {
            let language = language.split(['.', '@']).next().unwrap_or_default();
            for form in [language, language.split('_').next().unwrap_or_default()] {
                let value = self.get(&format!("{key}[{form}]"));
                if !form.is_empty() && !value.is_empty() {
                    return value.to_owned();
                }
            }
        }
        self.get(key).to_owned()
    }

    /// Something to open from the launcher.
    pub fn is_app(&self) -> bool {
        matches!(self.get("Type"), "Application" | "")
            && !self.get("Exec").is_empty()
            && self.get("NoDisplay") != "true"
            && self.get("Hidden") != "true"
    }
}

/// How well a desktop file fits the app itself, and not one of its helpers (a link handler, a second window).
pub fn rank(stem: &str, entry: &Entry, package: &str) -> u32 {
    let command = entry.get("Exec").split_whitespace().next().unwrap_or_default();
    let command = command.rsplit('/').next().unwrap_or_default().trim_matches('"');
    let same = |name: &str| !package.is_empty() && name.eq_ignore_ascii_case(package);
    u32::from(entry.is_app()) * 4 + u32::from(same(stem)) * 2 + u32::from(same(command))
}

/// (id, the newest version, who made it) of an `AppStream` file.
pub fn component(xml: &str) -> (String, String, String) {
    let (mut id, mut version, mut maker) = Default::default();
    let mut reader = Reader::from_str(xml);
    let mut path: Vec<String> = Vec::new();
    loop {
        match reader.read_event() {
            Ok(Event::Start(start)) => {
                let name = String::from_utf8_lossy(start.name().as_ref()).into_owned();
                release(&start, &name, &mut version);
                path.push(name);
            }
            Ok(Event::Empty(start)) => {
                let name = String::from_utf8_lossy(start.name().as_ref()).into_owned();
                release(&start, &name, &mut version);
            }
            Ok(Event::End(_)) => drop(path.pop()),
            Ok(Event::Text(text)) => {
                let text = String::from_utf8_lossy(&text).trim().to_owned();
                let at: Vec<&str> = path.iter().map(String::as_str).collect();
                let wanted: &mut String = match at[..] {
                    [_, "id"] => &mut id,
                    [_, "developer_name"] | [_, "developer", "name"] => &mut maker,
                    _ => continue,
                };
                if wanted.is_empty() {
                    *wanted = text;
                }
            }
            Ok(Event::Eof) | Err(_) => return (id, version, maker),
            Ok(_) => {}
        }
    }
}

fn release(start: &quick_xml::events::BytesStart, name: &str, version: &mut String) {
    // The newest release stands first.
    if name == "release" && version.is_empty() {
        let found = start.attributes().flatten().find(|a| a.key.as_ref() == b"version");
        *version = found.map(|a| String::from_utf8_lossy(&a.value).into_owned()).unwrap_or_default();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const FILE: &str = "[Desktop Entry]\nName=Notes\nName[ne]=टिपोट\nExec=/opt/Notes/notes %U\nType=Application\n\
                        [Desktop Action new]\nName=New\nExec=notes --new\n";

    #[test]
    fn a_name_comes_in_the_persons_language() {
        let entry = Entry::read(FILE);
        assert_eq!(entry.text("Name", &["ne_NP.UTF-8".into(), "en_US".into()]), "टिपोट");
        assert_eq!(entry.text("Name", &["fr_FR".into()]), "Notes");
        assert_eq!(entry.get("Exec"), "/opt/Notes/notes %U", "not the one of an action");
        assert!(entry.is_app());
        assert!(!Entry::read(&FILE.replace("Type=", "NoDisplay=true\nType=")).is_app());
    }

    #[test]
    fn the_app_comes_before_its_helpers() {
        let app = Entry::read(FILE);
        let link = Entry::read(&FILE.replace("Type=", "NoDisplay=true\nType="));
        assert!(rank("com.x.Notes", &app, "notes") > rank("notes-link", &link, "notes"));
        assert!(rank("notes", &app, "notes") > rank("notes-viewer", &app, "notes"));
    }

    #[test]
    fn an_appstream_file_tells_id_version_and_maker() {
        let xml = "<?xml version=\"1.0\"?><component type=\"desktop-application\"><id>org.a.A</id>\
                   <developer id=\"a\"><name>The A team</name></developer><provides><id>old.desktop</id></provides>\
                   <releases><release version=\"2.1\" date=\"2026-01-01\"/><release version=\"2.0\"/></releases></component>";
        assert_eq!(component(xml), ("org.a.A".into(), "2.1".into(), "The A team".into()));
        assert_eq!(component("<a><b"), Default::default());
    }
}
