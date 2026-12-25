#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::Part;
use andromeda_setup::apps::Apps;
use common::{read, table};
use std::path::Path;

/// `format-1.andromeda-setup` was saved by the first version that wrote format 1; it is never written again.
#[test]
fn reads_a_setup_saved_in_format_1() {
    let file = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/format-1.andromeda-setup");
    let setup = read(&file).unwrap();
    let names = |items: &[&str]| items.iter().map(|s| (*s).to_owned()).collect();

    assert_eq!(setup.head.name, "My setup");
    assert_eq!(setup.head.parts, Part::ALL.into_iter().collect());
    assert_eq!(
        setup.trees["compositor"],
        table("appearance.corner_radius = 12\nkeybinds.'Mod+q' = 'close'\ninput.keyboard.layout = 'de'\n")
    );
    assert_eq!(setup.trees["app.terminal"], table("text.size = 14\n"));
    assert_eq!(setup.trees["shell"]["dock"]["position"].as_str(), Some("left"));
    assert_eq!(
        setup.apps,
        Apps {
            repo: names(&["cowsay", "figlet"]),
            tools: names(&["ripgrep"]),
            aur: names(&["yay"]),
            flatpak: names(&["org.gnome.Calculator"]),
        }
    );
    assert_eq!(setup.system, table("language = 'de_DE.UTF-8'\ntimezone = 'Europe/Berlin'\n"));
    assert_eq!(setup.head.own, ["notes.txt"]);
    assert!(setup.files.contains_key("files/home/notes.txt"));
    assert_eq!(setup.files.keys().filter(|name| name.starts_with("images/")).count(), 1);
}
