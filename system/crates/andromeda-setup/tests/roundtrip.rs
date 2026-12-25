#![allow(clippy::unwrap_used, clippy::expect_used)]

mod common;

use andromeda_setup::compare::compare;
use andromeda_setup::file::{self, Trees};
use andromeda_setup::scopes::Class;
use common::{all, built, chosen, read, scopes, table};
use proptest::prelude::*;
use toml::{Table, Value};

/// Every path a setup may carry.
fn listed() -> Vec<(String, String)> {
    let scopes = scopes();
    let owners: Vec<String> = scopes.owners().map(str::to_owned).collect();
    owners
        .iter()
        .flat_map(|owner| {
            scopes
                .paths(owner)
                .iter()
                .filter(|(_, class)| !matches!(class, Class::Never | Class::Derived))
                .map(|(path, _)| (owner.clone(), path.clone()))
        })
        .collect()
}

fn scalar() -> impl Strategy<Value = Value> {
    prop_oneof![
        any::<bool>().prop_map(Value::Boolean),
        any::<i64>().prop_map(Value::Integer),
        (-1.0e9..1.0e9_f64).prop_map(Value::Float),
        "[a-zA-Z0-9 #_./é│漢-]{0,24}".prop_map(Value::String),
    ]
}

fn value() -> impl Strategy<Value = Value> {
    prop_oneof![4 => scalar(), 1 => prop::collection::vec(scalar(), 0..4).prop_map(Value::Array)]
}

/// Puts `value` at `path`; a place already taken by something else stays as it is.
fn put(table: &mut Table, segments: &[&str], names: &[String], item: usize, value: Value) {
    let Some((first, rest)) = segments.split_first() else { return };
    let (name, array) = first.strip_suffix("[]").map_or((*first, false), |name| (name, true));
    let (name, names) = match names.split_first() {
        Some((pick, others)) if name.starts_with('<') => (pick.clone(), others),
        _ => (name.to_owned(), names),
    };
    if rest.is_empty() && !array {
        table.entry(name).or_insert(value);
    } else if array {
        let Some(items) = table.entry(name).or_insert_with(|| Value::Array(Vec::new())).as_array_mut() else { return };
        if item >= items.len() {
            items.push(Value::Table(Table::new()));
        }
        let index = item.min(items.len() - 1);
        if let Some(inner) = items[index].as_table_mut() {
            put(inner, rest, names, item, value);
        }
    } else if let Some(inner) = table.entry(name).or_insert_with(|| Value::Table(Table::new())).as_table_mut() {
        put(inner, rest, names, item, value);
    }
}

fn setups() -> impl Strategy<Value = Trees> {
    let paths = listed();
    let pick = (0..paths.len(), prop::collection::vec("[a-z]{1,4}[0-9]?|Mod\\+[A-Z]|a\\.b c", 2), 0..3_usize, value());
    prop::collection::vec(pick, 1..60).prop_map(move |picks| {
        let mut trees = Trees::new();
        for (index, names, item, value) in picks {
            let (owner, path) = &paths[index];
            let segments: Vec<&str> = path.split('.').collect();
            put(trees.entry(owner.clone()).or_default(), &segments, &names, item, value);
        }
        trees
    })
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 96, failure_persistence: None, ..ProptestConfig::default() })]

    #[test]
    fn written_and_read_again_is_equal(trees in setups(), extra in value()) {
        let dir = tempfile::tempdir().unwrap();
        let owners: Vec<(&str, Table)> = trees.iter().map(|(owner, tree)| (owner.as_str(), tree.clone())).collect();
        let mut inputs = chosen(&owners);
        // A default that nothing chose.
        let audio = Value::Table(Table::from_iter([("sound_volume".to_owned(), extra)]));
        let mut unchosen = Trees::new();
        if !trees.get("shell").is_some_and(|shell| shell.contains_key("audio")) {
            inputs.full.entry("shell".to_owned()).or_default().insert("audio".to_owned(), audio.clone());
            unchosen.insert("shell".to_owned(), Table::from_iter([("audio".to_owned(), audio)]));
        }
        let (setup, left) = built(dir.path(), &inputs, all());
        prop_assert_eq!(left, []);
        // Every listed value is carried as the owner printed it, and the lock holds what nothing chose.
        prop_assert_eq!(&setup.trees, &inputs.merged);
        prop_assert_eq!(&setup.lock, &unchosen);

        let tar = dir.path().join("a.andromeda-setup");
        let folder = dir.path().join("folder");
        file::write_tar(&setup, &tar, false).unwrap();
        file::write_folder(&setup, &folder, false).unwrap();
        for path in [&tar, &folder] {
            let back = read(path).unwrap();
            prop_assert_eq!(&back.trees, &setup.trees);
            prop_assert_eq!(&back.lock, &setup.lock);
            prop_assert_eq!(&back.head, &setup.head);
            let comparison = compare(&scopes(), &back, &setup);
            prop_assert_eq!(comparison.differences().count(), 0);
        }
        for name in ["setup.toml", "setup.lock"] {
            let again = std::fs::read_to_string(folder.join(name)).unwrap();
            prop_assert!(common::holds(&std::fs::read(&tar).unwrap(), &again), "{name} differs between the forms");
        }
    }
}

#[test]
fn same_state_gives_the_same_bytes() {
    let dir = tempfile::tempdir().unwrap();
    let shell = table("[dock]\nposition = 'left'\nenabled = true\n[theme]\nmode = 'dark'");
    let (mut setup, _) = built(dir.path(), &chosen(&[("shell", shell)]), all());
    let file = |name: &str| dir.path().join(name);
    setup.head.created = Some("2026-12-23T22:00:00Z".parse().unwrap());
    file::write_tar(&setup, &file("one"), false).unwrap();
    file::write_tar(&setup, &file("two"), false).unwrap();
    let bytes = std::fs::read(file("one")).unwrap();
    assert_eq!(bytes, std::fs::read(file("two")).unwrap());

    let mut archive = tar::Archive::new(bytes.as_slice());
    let mut names = Vec::new();
    for entry in archive.entries().unwrap() {
        let entry = entry.unwrap();
        let header = entry.header();
        assert_eq!((header.mtime().unwrap(), header.uid().unwrap(), header.gid().unwrap()), (0, 0, 0));
        assert_eq!(header.mode().unwrap(), 0o644);
        names.push(entry.path().unwrap().into_owned());
    }
    assert_eq!(names[..2], ["setup.toml", "setup.lock"].map(std::path::PathBuf::from));
}

#[test]
fn a_file_is_not_replaced_without_force() {
    let dir = tempfile::tempdir().unwrap();
    let (setup, _) = built(dir.path(), &chosen(&[("shell", table("dock.enabled = true"))]), all());
    let target = dir.path().join("mine");
    std::fs::write(&target, "keep me").unwrap();
    assert!(file::write_tar(&setup, &target, false).is_err());
    assert_eq!(std::fs::read_to_string(&target).unwrap(), "keep me");
    file::write_tar(&setup, &target, true).unwrap();
    assert_eq!(read(&target).unwrap().trees, setup.trees);
    assert_eq!(std::fs::read_dir(dir.path()).unwrap().count(), 1, "a temporary file was left");
}

#[test]
fn a_changed_default_is_counted_and_numbers_and_colours_compare_by_value() {
    let dir = tempfile::tempdir().unwrap();
    let chosen_by_user = table("[appearance]\naccent = '#AABBCC'\ncorner_radius = 8");
    let side = |merged: &Table, full: &str| {
        let mut inputs = chosen(&[("compositor", merged.clone())]);
        inputs.full = common::trees(&[("compositor", table(full))]);
        built(dir.path(), &inputs, all()).0
    };
    let file = side(&chosen_by_user, "[appearance]\nborder_width = 2");
    let here = side(&table("[appearance]\naccent = '#aabbcc'\ncorner_radius = 8.0"), "[appearance]\nborder_width = 3");
    let comparison = compare(&scopes(), &file, &here);
    let paths: Vec<&str> = comparison.differences().map(|(_, d)| d.path.as_str()).collect();
    assert_eq!(paths, ["appearance.border_width"]);
    assert_eq!(comparison.defaults, 1);
}

#[test]
fn window_rules_compare_entry_by_entry_and_other_lists_whole() {
    let dir = tempfile::tempdir().unwrap();
    let side = |opacity: f64, presets: &str| {
        let rules = format!("[[window_rule]]\nopacity = 1.0\n[[window_rule]]\nopacity = {opacity:?}");
        let text = format!("layout.extent_presets = {presets}\n{rules}");
        built(dir.path(), &chosen(&[("compositor", table(&text))]), all()).0
    };
    let comparison = compare(&scopes(), &side(0.9, "[1, 2]"), &side(0.5, "[1, 3]"));
    let paths: Vec<&str> = comparison.differences().map(|(_, d)| d.path.as_str()).collect();
    assert_eq!(paths, ["layout.extent_presets", "window_rule[1].opacity"]);
}
