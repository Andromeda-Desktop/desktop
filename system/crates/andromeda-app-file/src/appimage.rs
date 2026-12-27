//! `AppImage`s: a small program (the runtime) with a packed file system behind it. The runtime mounts that file system and
//! starts `AppRun` in it; here it is only read.

use std::io::{BufReader, Read, Seek, SeekFrom};
use std::path::{Component, Path, PathBuf};

use anyhow::{Context, Result, bail};
use backhand::{FilesystemReader, InnerNode, Node, SquashfsFileReader};

use crate::desktop::{Entry, component};
use crate::{Look, MAX_ICON, MAX_TEXT, best_icon, icon_pixels, picture_kind};

const SQUASHFS: &[u8] = b"hsqs";
/// Runtimes are 200 KB to 2 MB.
const MAX_RUNTIME: u64 = 64 * 1024 * 1024;

/// Where the program ends and the file system begins: after the ELF file's last table or section.
pub fn payload<F: Read + Seek>(file: &mut F) -> Result<u64> {
    let mut head = [0; 64];
    file.rewind()?;
    file.read_exact(&mut head).context("the program's header")?;
    if head[..4] != *b"\x7fELF" || head[5] != 1 {
        bail!("not a program of this kind of computer");
    }
    let half = |at: usize| u64::from(u16::from_le_bytes([head[at], head[at + 1]]));
    let word = |at: usize| head[at..at + 4].iter().rev().fold(0, |sum, b| sum << 8 | u64::from(*b));
    let long = |at: usize| word(at) | word(at + 4) << 32;
    let (table, entry, count) =
        if head[4] == 2 { (long(40), half(58), half(60)) } else { (word(32), half(46), half(48)) };
    let end = table.checked_add(entry * count).context("the program's header")?;
    if end == 0 || end > MAX_RUNTIME {
        bail!("the program's header points outside of it");
    }
    Ok(end)
}

fn architecture(machine: u8) -> &'static str {
    match machine {
        3 => "i386",
        40 => "armhf",
        62 => "amd64",
        183 => "arm64",
        _ => "",
    }
}

pub fn look<F: Read + Seek + Send>(
    file: &mut F,
    languages: &[String],
    look: &mut Look,
    first: &mut dyn FnMut(&Look),
) -> Result<Vec<u8>> {
    let mut head = [0; 64];
    if file.read_exact(&mut head).is_err() {
        look.cut = true;
        first(look);
        return Ok(Vec::new());
    }
    architecture(head[18]).clone_into(&mut look.architecture);
    let start = payload(file)?;
    let mut magic = [0; 48];
    file.seek(SeekFrom::Start(start))?;
    if start + 48 > look.size || file.read_exact(&mut magic).is_err() {
        look.cut = true;
        first(look);
        return Ok(Vec::new());
    }
    look.old_runtime = needs_old_fuse(file, start)?;
    if !magic.starts_with(SQUASHFS) {
        // Type 1 is a CD image; DwarFS and what comes after it only their own runtime reads.
        look.closed = true;
        first(look);
        return Ok(Vec::new());
    }
    let used = u64::from_le_bytes(magic[40..48].try_into()?);
    look.whole = start.saturating_add(used);
    look.cut = look.whole > look.size;
    first(look);
    if look.cut {
        return Ok(Vec::new());
    }
    describe(&open(file, start)?, languages, look)
}

/// The first runtimes load libfuse 2 by name; the newer ones have all they need in themselves.
fn needs_old_fuse<F: Read + Seek>(file: &mut F, end: u64) -> Result<bool> {
    let mut runtime = Vec::new();
    file.rewind()?;
    file.take(end).read_to_end(&mut runtime)?;
    Ok(runtime.windows(12).any(|part| part == b"libfuse.so.2"))
}

pub fn open<'a, F: Read + Seek + Send + 'a>(file: &'a mut F, start: u64) -> Result<Image<'a>> {
    let reader = BufReader::with_capacity(256 * 1024, file);
    let files = FilesystemReader::from_reader_with_offset(reader, start).map_err(|e| anyhow::anyhow!("{e}"))?;
    Ok(Image(files))
}

pub struct Image<'a>(FilesystemReader<'a>);

impl Image<'_> {
    pub fn files(&self) -> impl Iterator<Item = &Node<SquashfsFileReader>> {
        self.0.files()
    }

    pub fn reader<'b>(&'b self, file: &'b SquashfsFileReader) -> impl Read + 'b {
        self.0.file(file).reader()
    }

    /// The file at `path`, through links that stay inside.
    fn find(&self, path: &Path) -> Option<&Node<SquashfsFileReader>> {
        let mut path = inside(Path::new("/"), path)?;
        for _ in 0..16 {
            let node = self.files().find(|node| node.fullpath == path)?;
            match &node.inner {
                InnerNode::Symlink(link) => path = inside(path.parent()?, &link.link)?,
                InnerNode::File(_) => return Some(node),
                _ => return None,
            }
        }
        None
    }

    fn read(&self, path: &Path, limit: u64) -> Option<Vec<u8>> {
        let InnerNode::File(file) = &self.find(path)?.inner else { return None };
        if file.file_len() as u64 > limit {
            return None;
        }
        let mut bytes = Vec::new();
        self.reader(file).take(limit).read_to_end(&mut bytes).ok()?;
        Some(bytes)
    }
}

/// `path` from `folder`, as an absolute path of the image; `None` when it leaves it.
fn inside(folder: &Path, path: &Path) -> Option<PathBuf> {
    let mut found = PathBuf::from("/");
    for part in folder.join(path).components() {
        match part {
            Component::Normal(part) => found.push(part),
            Component::ParentDir if !found.pop() => return None,
            _ => {}
        }
    }
    Some(found)
}

fn describe(image: &Image, languages: &[String], look: &mut Look) -> Result<Vec<u8>> {
    look.installed = image
        .files()
        .filter_map(|node| match &node.inner {
            InnerNode::File(file) => Some(file.file_len() as u64),
            _ => None,
        })
        .fold(0, u64::saturating_add);
    // The one at the top is the app's; the format asks for exactly one.
    let top = |node: &&Node<SquashfsFileReader>| {
        node.fullpath.parent() == Some(Path::new("/")) && node.fullpath.extension().is_some_and(|e| e == "desktop")
    };
    let mut found: Vec<(&Path, String, Entry)> = image
        .files()
        .filter(top)
        .filter_map(|node| {
            let text = String::from_utf8_lossy(&image.read(&node.fullpath, MAX_TEXT)?).into_owned();
            let entry = Entry::read(&text);
            Some((node.fullpath.as_path(), text, entry))
        })
        .collect();
    found.sort_by_key(|(path, _, entry)| (!entry.is_app(), path.to_path_buf()));
    let Some((path, text, entry)) = found.into_iter().next() else {
        bail!("an AppImage without a desktop file");
    };
    look.launch = path.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
    look.name = entry.text("Name", languages);
    let comment = entry.text("Comment", languages);
    if !comment.eq_ignore_ascii_case(&look.name) {
        look.summary = comment;
    }
    entry.get("StartupWMClass").clone_into(&mut look.window);
    entry.get("X-AppImage-Version").clone_into(&mut look.version);
    look.no_app = !entry.is_app();
    look.desktop = text;
    let described = image.files().find(|node| {
        let path = node.fullpath.to_string_lossy();
        (path.contains("/share/metainfo/") || path.contains("/share/appdata/")) && path.ends_with(".xml")
    });
    if let Some(xml) = described.and_then(|node| image.read(&node.fullpath, MAX_TEXT)) {
        let (id, version, maker) = component(&String::from_utf8_lossy(&xml));
        look.component = id;
        look.maker = maker;
        if look.version.is_empty() {
            look.version = version;
        }
    }
    let icon = icon(image, entry.get("Icon"));
    picture_kind(&icon).clone_into(&mut look.icon);
    Ok(if look.icon.is_empty() { Vec::new() } else { icon })
}

fn icon(image: &Image, name: &str) -> Vec<u8> {
    let name = name.rsplit('/').next().unwrap_or_default();
    let bare = [".png", ".svg"].iter().find_map(|end| name.strip_suffix(end)).unwrap_or(name);
    let mut paths: Vec<String> = Vec::new();
    if !bare.is_empty() {
        let files = image.files().map(|node| node.fullpath.to_string_lossy().into_owned());
        let named = |path: &String| {
            let file = path.rsplit('/').next().unwrap_or_default();
            path.contains("/icons/hicolor/") && (file == format!("{bare}.png") || file == format!("{bare}.svg"))
        };
        paths = files.filter(named).collect();
        paths.sort();
    }
    while !paths.is_empty() {
        let sizes: Vec<u32> = paths.iter().map(|path| icon_pixels(path)).collect();
        let Some(at) = best_icon(&sizes) else { break };
        let bytes = image.read(Path::new(&paths.swap_remove(at)), MAX_ICON).unwrap_or_default();
        if !picture_kind(&bytes).is_empty() {
            return bytes;
        }
    }
    let top = [format!("{bare}.png"), format!("{bare}.svg"), ".DirIcon".to_owned()];
    let mut found = top.iter().filter_map(|path| image.read(Path::new(path), MAX_ICON));
    found.find(|bytes| !picture_kind(bytes).is_empty()).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_file_system_starts_after_the_program() -> Result<()> {
        let mut elf = vec![0; 64];
        elf[..6].copy_from_slice(b"\x7fELF\x02\x01");
        elf[40..48].copy_from_slice(&1000_u64.to_le_bytes());
        elf[58..60].copy_from_slice(&64_u16.to_le_bytes());
        elf[60..62].copy_from_slice(&3_u16.to_le_bytes());
        assert_eq!(payload(&mut std::io::Cursor::new(&elf))?, 1192);
        elf[40..48].copy_from_slice(&u64::MAX.to_le_bytes());
        assert!(payload(&mut std::io::Cursor::new(&elf)).is_err());
        assert!(payload(&mut std::io::Cursor::new(b"short")).is_err());
        Ok(())
    }

    #[test]
    fn links_never_lead_out_of_the_image() {
        let at = |folder: &str, path: &str| inside(Path::new(folder), Path::new(path));
        assert_eq!(at("/", "usr/a.png"), Some("/usr/a.png".into()));
        assert_eq!(at("/usr/share", "../b/./c"), Some("/usr/b/c".into()));
        assert_eq!(at("/usr", "/etc/passwd"), Some("/etc/passwd".into()), "of the image, not of the computer");
        assert_eq!(at("/usr", "../../etc/passwd"), None);
    }
}
