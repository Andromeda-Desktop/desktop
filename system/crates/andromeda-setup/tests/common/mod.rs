#![allow(dead_code, clippy::unwrap_used, clippy::expect_used)]

pub mod desktop;

use andromeda_setup::file::{self, Setup, Trees};
use andromeda_setup::filter::{Inputs, Options, build};
use andromeda_setup::gather::Pictures;
use andromeda_setup::scopes::Scopes;
use andromeda_setup::{Fail, LeftOut, Part};
use std::collections::BTreeSet;
use std::path::Path;
use toml::Table;

/// A program made of `text`. Another process makes it: a child that another test starts could hold a file written here
/// open for writing, and then it does not start.
pub fn program(path: &Path, text: &str) {
    let source = tempfile::NamedTempFile::new().unwrap();
    std::fs::write(&source, text).unwrap();
    let made = std::process::Command::new("install").args(["-m", "755"]).arg(source.path()).arg(path).status().unwrap();
    assert!(made.success());
}

pub fn scopes() -> Scopes {
    Scopes::load().unwrap()
}

pub fn all() -> BTreeSet<Part> {
    Part::ALL.into_iter().collect()
}

pub fn default_parts() -> BTreeSet<Part> {
    Part::DEFAULT.into_iter().collect()
}

pub fn table(text: &str) -> Table {
    toml::from_str(text).unwrap()
}

pub fn trees(owners: &[(&str, Table)]) -> Trees {
    owners.iter().map(|(owner, table)| ((*owner).to_owned(), table.clone())).collect()
}

/// Inputs where the user chose everything that is in effect.
pub fn chosen(owners: &[(&str, Table)]) -> Inputs {
    Inputs { merged: trees(owners), full: trees(owners), andromeda: "andromeda v1".to_owned(), ..Inputs::default() }
}

pub fn built(home: &Path, inputs: &Inputs, parts: BTreeSet<Part>) -> (Setup, Vec<LeftOut>) {
    let options = Options { parts, name: "My setup".to_owned(), created: None };
    build(&scopes(), inputs, &options, &mut Pictures::new(home))
}

pub fn read(path: &Path) -> anyhow::Result<Setup> {
    file::read(file::open(path)?, &scopes())
}

pub fn code(path: &Path) -> &'static str {
    let error = read(path).expect_err("the setup was accepted");
    error.downcast_ref::<Fail>().unwrap_or_else(|| panic!("no code: {error:#}")).code
}

/// Every byte of both forms of a setup.
pub fn all_bytes(setup: &Setup, dir: &Path) -> Vec<u8> {
    let tar = dir.join("out.andromeda-setup");
    file::write_tar(setup, &tar, true).unwrap();
    let folder = dir.join("folder");
    file::write_folder(setup, &folder, true).unwrap();
    let mut bytes = std::fs::read(tar).unwrap();
    let mut left = vec![folder];
    while let Some(dir) = left.pop() {
        for entry in std::fs::read_dir(dir).unwrap() {
            let path = entry.unwrap().path();
            bytes.extend(path.to_str().unwrap().rsplit_once("folder/").unwrap().1.as_bytes());
            if path.is_dir() {
                left.push(path);
            } else {
                bytes.extend(std::fs::read(path).unwrap());
            }
        }
    }
    bytes
}

pub fn holds(bytes: &[u8], text: &str) -> bool {
    bytes.windows(text.len()).any(|window| window == text.as_bytes())
}

/// A PNG chunk; its CRC is not looked at.
pub fn chunk(name: [u8; 4], data: &[u8]) -> Vec<u8> {
    let length = u32::try_from(data.len()).unwrap().to_be_bytes();
    [&length[..], &name, data, &[0; 4]].concat()
}

/// A PNG as far as its chunks go, with `pixels` for its image data.
pub fn png(pixels: &str) -> Vec<u8> {
    let head = chunk(*b"IHDR", &[0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0, 0]);
    let data = chunk(*b"IDAT", pixels.as_bytes());
    [b"\x89PNG\r\n\x1a\n".to_vec(), head, data, chunk(*b"IEND", b"")].concat()
}
