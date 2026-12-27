//! Debian packages: an `ar` archive with two tar files, `control` (what it is, its scripts) and `data` (its files).

use std::collections::HashMap;
use std::io::{self, BufReader, Read, Seek, SeekFrom, Take};
use std::path::Path;

use anyhow::{Context, Result, bail};
use liblzma::bufread::XzDecoder;
use liblzma::stream::{MtStreamBuilder, Stream};

use crate::desktop::{Entry, component, rank};
use crate::{Look, MAX_ICON, MAX_TEXT, best_icon, icon_pixels, picture_kind};

const MAGIC: u64 = 8;
const HEADER: usize = 60;
/// Together, so a package full of pictures cannot fill the memory.
const MAX_KEPT: u64 = 48 * 1024 * 1024;
const THREADS: u32 = 4;
const XZ_MEMORY: u64 = 768 * 1024 * 1024;

struct Member {
    name: String,
    start: u64,
    size: u64,
}

/// The members, and how long the file should be. A package that was cut short has members that end after the file; one cut
/// before its last header has no `data`.
fn members<F: Read + Seek>(file: &mut F, size: u64) -> Result<(Vec<Member>, u64)> {
    let (mut found, mut at) = (Vec::new(), MAGIC);
    while at < size && found.len() < 16 {
        file.seek(SeekFrom::Start(at))?;
        let mut header = [0; HEADER];
        if file.read_exact(&mut header).is_err() {
            return Ok((found, 0));
        }
        if header[58..60] != *b"`\n" {
            bail!("not a package: a broken header at {at}");
        }
        let text = |part: &[u8]| String::from_utf8_lossy(part).trim().trim_end_matches('/').to_owned();
        let bytes: u64 = text(&header[48..58]).parse().context("the length of a member")?;
        let start = at + HEADER as u64;
        found.push(Member { name: text(&header[..16]), start, size: bytes });
        at = start.saturating_add(bytes).saturating_add(bytes % 2);
    }
    // Some tools leave out the last byte that only makes the length even.
    let whole = found.last().map_or(0, |last| last.start.saturating_add(last.size));
    Ok((found, whole))
}

fn unpacked<'a, F: Read + Seek>(file: &'a mut F, member: &Member) -> Result<Box<dyn Read + 'a>> {
    file.seek(SeekFrom::Start(member.start))?;
    let part: Take<&mut F> = file.take(member.size);
    let part = BufReader::with_capacity(256 * 1024, part);
    let kind = member.name.rsplit_once(".tar").map_or("", |(_, kind)| kind);
    Ok(match kind {
        "" => Box::new(part),
        ".gz" => Box::new(flate2::bufread::GzDecoder::new(part)),
        // Large packages are made in blocks, which unpack side by side.
        ".xz" => Box::new(XzDecoder::new_stream(
            part,
            MtStreamBuilder::new().threads(THREADS).memlimit_threading(XZ_MEMORY).memlimit_stop(XZ_MEMORY).decoder()?,
        )),
        ".lzma" => Box::new(XzDecoder::new_stream(part, Stream::new_lzma_decoder(XZ_MEMORY)?)),
        ".zst" => Box::new(zstd::stream::read::Decoder::with_buffer(part)?),
        other => bail!("packed in a way that is not known here: {other}"),
    })
}

/// The fields of a control file; a line that starts with a space goes on with the one before.
fn fields(text: &str) -> HashMap<String, String> {
    let mut found: HashMap<String, String> = HashMap::new();
    let mut last = String::new();
    for line in text.lines() {
        if line.starts_with([' ', '\t']) {
            if let Some(value) = found.get_mut(&last) {
                value.push('\n');
                value.push_str(line.trim());
            }
        } else if let Some((key, value)) = line.split_once(':') {
            last = key.trim().to_lowercase();
            found.insert(last.clone(), value.trim().to_owned());
        }
    }
    found
}

/// `Jane Doe <jane@a.org>` and `Jane Doe https://a.org` without the address.
fn maker(maintainer: &str) -> String {
    let end = maintainer.find(['<']).or_else(|| maintainer.find("http")).unwrap_or(maintainer.len());
    let name = maintainer[..end].trim();
    if name.is_empty() || name.contains('@') { String::new() } else { name.to_owned() }
}

/// "1:2.3-4+66" as people write it: "2.3".
pub fn plain_version(version: &str) -> String {
    let version = version.split_once(':').map_or(version, |(_, rest)| rest);
    let version = version.rsplit_once('-').map_or(version, |(upstream, _)| upstream);
    version.split(['+', '~']).next().filter(|v| !v.is_empty()).unwrap_or(version).to_owned()
}

fn small(entry: &mut impl Read, limit: u64) -> io::Result<Vec<u8>> {
    let mut bytes = Vec::new();
    entry.take(limit).read_to_end(&mut bytes)?;
    Ok(bytes)
}

/// "./usr/share/x" and "/usr/share/x" are "usr/share/x".
fn plain(path: &str) -> &str {
    path.trim_start_matches("./").trim_start_matches('/')
}

pub fn look<F: Read + Seek>(
    file: &mut F,
    languages: &[String],
    look: &mut Look,
    first: &mut dyn FnMut(&Look),
) -> Result<Vec<u8>> {
    let (members, whole) = members(file, look.size)?;
    let member = |start: &str| members.iter().find(|m| m.name.starts_with(start));
    let data = member("data.tar");
    look.whole = if data.is_some() { whole } else { 0 };
    look.cut = data.is_none() || whole > look.size;
    if let Some(control) = member("control.tar").filter(|c| c.start + c.size <= look.size) {
        read_control(file, control, look)?;
    }
    first(look);
    match data {
        Some(data) if !look.cut => read_data(file, data, languages, look),
        _ => Ok(Vec::new()),
    }
}

fn read_control<F: Read + Seek>(file: &mut F, member: &Member, look: &mut Look) -> Result<()> {
    let mut archive = tar::Archive::new(unpacked(file, member)?);
    for entry in archive.entries()? {
        let mut entry = entry?;
        let path = entry.path()?.to_string_lossy().into_owned();
        let text = |entry: &mut _| Ok::<_, io::Error>(String::from_utf8_lossy(&small(entry, MAX_TEXT)?).into_owned());
        match plain(&path) {
            "control" => {
                let fields = fields(&text(&mut entry)?);
                let get = |key: &str| fields.get(key).cloned().unwrap_or_default();
                look.package = get("package");
                look.version = get("version");
                look.architecture = get("architecture");
                look.maker = maker(&get("maintainer"));
                look.homepage = get("homepage");
                get("description").lines().next().unwrap_or_default().clone_into(&mut look.summary);
                look.installed = get("installed-size").parse::<u64>().unwrap_or(0).saturating_mul(1024);
            }
            "postinst" | "preinst" => look.updates |= text(&mut entry)?.contains("sources.list.d"),
            _ => {}
        }
    }
    if look.package.is_empty() {
        bail!("a package without a name");
    }
    Ok(())
}

/// Every file that can be the app's desktop file, `AppStream` file or icon, kept while the archive goes by.
#[derive(Default)]
struct Kept {
    files: HashMap<String, Vec<u8>>,
    links: HashMap<String, String>,
    bytes: u64,
    /// Where the files stand, without what they hold.
    pictures: Vec<String>,
}

fn is_picture(path: &str) -> bool {
    let end = path.rsplit('.').next().unwrap_or_default();
    end.eq_ignore_ascii_case("png") || end.eq_ignore_ascii_case("svg")
}

fn wanted(path: &str) -> Option<u64> {
    let ends = |end: &str| path.ends_with(end);
    if path.starts_with("usr/share/applications/") && ends(".desktop") {
        return Some(MAX_TEXT);
    }
    if (path.starts_with("usr/share/metainfo/") || path.starts_with("usr/share/appdata/")) && ends(".xml") {
        return Some(MAX_TEXT);
    }
    let folder = path.starts_with("usr/share/icons/hicolor/") && path.contains("/apps/");
    ((folder || path.starts_with("usr/share/pixmaps/")) && is_picture(path)).then_some(MAX_ICON)
}

fn read_data<F: Read + Seek>(file: &mut F, member: &Member, languages: &[String], look: &mut Look) -> Result<Vec<u8>> {
    let mut kept = Kept::default();
    let mut archive = tar::Archive::new(unpacked(file, member)?);
    for entry in archive.entries()? {
        let mut entry = entry?;
        let path = entry.path()?.to_string_lossy().into_owned();
        let path = plain(&path);
        look.updates |= path.starts_with("etc/apt/sources.list.d/") && !path.ends_with('/');
        if entry.header().entry_type().is_symlink()
            && is_picture(path)
            && let Some(target) = entry.link_name()?
        {
            kept.links.insert(path.to_owned(), resolve(path, &target.to_string_lossy()));
        }
        if !entry.header().entry_type().is_file() {
            continue;
        }
        if is_picture(path) && kept.pictures.len() < 100_000 {
            kept.pictures.push(path.to_owned());
        }
        let size = entry.header().size()?;
        if let Some(limit) = wanted(path)
            && size <= limit
            && kept.bytes + size <= MAX_KEPT
        {
            kept.bytes += size;
            kept.files.insert(path.to_owned(), small(&mut entry, limit)?);
        }
    }
    drop(archive);
    let icon = describe(&kept, languages, look);
    let Some(path) = icon else { return Ok(Vec::new()) };
    let bytes = match kept.files.remove(&path) {
        Some(bytes) => bytes,
        // An icon beside the program, /opt/App/icon.png: known only now, so once more through the archive.
        None => fetch(file, member, &path)?,
    };
    picture_kind(&bytes).clone_into(&mut look.icon);
    Ok(if look.icon.is_empty() { Vec::new() } else { bytes })
}

/// Fills in the app and tells where its icon stands.
fn describe(kept: &Kept, languages: &[String], look: &mut Look) -> Option<String> {
    let text = |path: &str| kept.files.get(path).map(|b| String::from_utf8_lossy(b).into_owned()).unwrap_or_default();
    let mut entries: Vec<(String, Entry)> = kept
        .files
        .keys()
        .filter(|path| path.ends_with(".desktop"))
        .map(|path| {
            let stem = path.rsplit('/').next().unwrap_or_default().trim_end_matches(".desktop");
            (stem.to_owned(), Entry::read(&text(path)))
        })
        .collect();
    entries.sort_by_key(|(stem, entry)| (std::cmp::Reverse(rank(stem, entry, &look.package)), stem.clone()));
    let mut described: Vec<&String> =
        kept.files.keys().filter(|path| Path::new(path).extension().is_some_and(|end| end == "xml")).collect();
    described.sort();
    if let Some(path) = described.first() {
        look.component = component(&text(path)).0;
    }
    let Some((stem, entry)) = entries.into_iter().find(|(_, entry)| entry.is_app()) else {
        look.no_app = true;
        return None;
    };
    look.name = entry.text("Name", languages);
    let comment = entry.text("Comment", languages);
    // "Obsidian: Obsidian" says nothing.
    if !comment.is_empty() && !comment.eq_ignore_ascii_case(&look.name) {
        look.summary = comment;
    }
    look.launch = stem;
    entry.get("StartupWMClass").clone_into(&mut look.window);
    find_icon(kept, entry.get("Icon"))
}

fn find_icon(kept: &Kept, icon: &str) -> Option<String> {
    let follow = |path: &str| {
        let mut path = path.to_owned();
        for _ in 0..8 {
            match kept.links.get(&path) {
                Some(next) => path.clone_from(next),
                None => break,
            }
        }
        kept.pictures.contains(&path).then_some(path)
    };
    if icon.starts_with('/') {
        return follow(plain(icon)).filter(|path| is_picture(path));
    }
    if icon.is_empty() {
        return None;
    }
    let named = |path: &&String| {
        let name = path.rsplit('/').next().unwrap_or_default();
        let bare = name.rsplit_once('.').map_or(name, |(bare, _)| bare);
        wanted(path).is_some() && (bare == icon || name == icon)
    };
    let mut paths: Vec<&String> = kept.pictures.iter().chain(kept.links.keys()).filter(named).collect();
    paths.sort();
    let sizes: Vec<u32> = paths.iter().map(|path| icon_pixels(path)).collect();
    follow(paths.get(best_icon(&sizes)?)?)
}

/// Where a link in `path` leads, inside the package.
fn resolve(path: &str, target: &str) -> String {
    if target.starts_with('/') {
        return plain(target).to_owned();
    }
    let mut parts: Vec<&str> = path.split('/').collect();
    parts.pop();
    for part in target.split('/') {
        match part {
            "" | "." => {}
            ".." => drop(parts.pop()),
            part => parts.push(part),
        }
    }
    parts.join("/")
}

fn fetch<F: Read + Seek>(file: &mut F, member: &Member, wanted: &str) -> Result<Vec<u8>> {
    let mut archive = tar::Archive::new(unpacked(file, member)?);
    for entry in archive.entries()? {
        let mut entry = entry?;
        let found = plain(&entry.path()?.to_string_lossy()) == wanted;
        if found && entry.header().size()? <= MAX_ICON {
            return Ok(small(&mut entry, MAX_ICON)?);
        }
    }
    Ok(Vec::new())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::Kind;
    use std::io::Cursor;

    const PNG: &[u8] = b"\x89PNG\r\n\x1a\nrest";

    enum File<'a> {
        Is(&'a [u8]),
        Link(&'a str),
    }

    fn tar_of(files: &[(&str, File)]) -> Vec<u8> {
        let mut builder = tar::Builder::new(Vec::new());
        for (path, file) in files {
            let mut header = tar::Header::new_gnu();
            header.set_mode(0o644);
            match file {
                File::Is(bytes) => {
                    header.set_size(bytes.len() as u64);
                    builder.append_data(&mut header, path, *bytes).unwrap();
                }
                File::Link(target) => {
                    header.set_entry_type(tar::EntryType::Symlink);
                    header.set_size(0);
                    builder.append_link(&mut header, path, target).unwrap();
                }
            }
        }
        builder.into_inner().unwrap()
    }

    fn deb(parts: &[(&str, &[u8])]) -> Vec<u8> {
        let mut out = b"!<arch>\n".to_vec();
        for (name, bytes) in [("debian-binary", &b"2.0\n"[..])].iter().chain(parts) {
            out.extend(format!("{name:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\n", 0, 0, 0, 100_644, bytes.len()).bytes());
            out.extend(*bytes);
            if bytes.len() % 2 == 1 {
                out.push(b'\n');
            }
        }
        out
    }

    fn package(control: &str, postinst: &str, files: &[(&str, File)]) -> Vec<u8> {
        let control =
            tar_of(&[("./control", File::Is(control.as_bytes())), ("./postinst", File::Is(postinst.as_bytes()))]);
        let mut gz = flate2::read::GzEncoder::new(&control[..], flate2::Compression::fast());
        let (mut packed, mut xz) = (Vec::new(), Vec::new());
        gz.read_to_end(&mut packed).unwrap();
        liblzma::read::XzEncoder::new(&tar_of(files)[..], 1).read_to_end(&mut xz).unwrap();
        deb(&[("control.tar.gz", &packed), ("data.tar.xz", &xz)])
    }

    fn read(bytes: Vec<u8>) -> Result<(Look, Vec<u8>)> {
        crate::look(&mut Cursor::new(bytes), &[], &mut |_| {})
    }

    const CONTROL: &str = "Package: notes\nVersion: 1:2.3-4\nArchitecture: amd64\nInstalled-Size: 12\n\
                           Maintainer: The Notes team <hi@notes.org>\nHomepage: https://notes.org\n\
                           Description: Write things down\n More about it.\n";
    const ENTRY: &str = "[Desktop Entry]\nType=Application\nName=Notes\nExec=/opt/Notes/notes\nIcon=notes\n";

    #[test]
    fn a_package_tells_what_it_is() -> Result<()> {
        let files = [
            ("./usr/share/applications/notes.desktop", File::Is(ENTRY.as_bytes())),
            (
                "./usr/share/applications/notes-link.desktop",
                File::Is(b"[Desktop Entry]\nName=L\nExec=x\nNoDisplay=true"),
            ),
            ("./usr/share/icons/hicolor/48x48/apps/notes.png", File::Is(b"small")),
            ("./usr/share/icons/hicolor/256x256/apps/notes.png", File::Is(PNG)),
        ];
        let bytes = package(CONTROL, "echo deb > /etc/apt/sources.list.d/notes.list", &files);
        let mut early = Vec::new();
        let (look, icon) = crate::look(&mut Cursor::new(&bytes), &[], &mut |look| early.push(look.clone()))?;
        assert_eq!((early.len(), early[0].package.as_str(), early[0].name.as_str()), (1, "notes", ""));
        assert_eq!((look.kind, look.cut, look.size, look.installed), (Kind::Deb, false, bytes.len() as u64, 12 * 1024));
        assert_eq!((look.name.as_str(), look.summary.as_str()), ("Notes", "Write things down"));
        assert_eq!((look.maker.as_str(), look.launch.as_str(), look.icon.as_str()), ("The Notes team", "notes", "png"));
        assert!(look.updates && !look.no_app);
        assert_eq!(icon, PNG);
        Ok(())
    }

    #[test]
    fn an_icon_beside_the_program_is_found_through_its_link() -> Result<()> {
        let files = [
            ("./opt/Notes/icon.png", File::Is(PNG)),
            ("./usr/share/applications/notes.desktop", File::Is(ENTRY.as_bytes())),
            ("./usr/share/pixmaps/notes.png", File::Link("../../../opt/Notes/icon.png")),
        ];
        assert_eq!(read(package(CONTROL, "", &files))?.1, PNG);
        Ok(())
    }

    #[test]
    fn a_download_that_was_cut_short_knows_how_much_is_missing() -> Result<()> {
        let files = [("./usr/share/applications/notes.desktop", File::Is(ENTRY.as_bytes()))];
        let whole = package(CONTROL, "", &files);
        let (look, _) = read(whole[..whole.len() - 40].to_vec())?;
        assert!(look.cut && look.whole.abs_diff(whole.len() as u64) <= 1, "{look:?}");
        assert_eq!(look.package, "notes", "the name is still there");
        let (early, _) = read(whole[..100].to_vec())?;
        assert!(early.cut && early.whole == 0);
        assert!(!read(whole)?.0.cut);
        Ok(())
    }

    #[test]
    fn a_package_without_an_app_says_so() -> Result<()> {
        let (look, icon) = read(package(CONTROL, "", &[("./usr/lib/libx.so", File::Is(b"x"))]))?;
        assert!(look.no_app && icon.is_empty() && look.name.is_empty());
        Ok(())
    }

    #[test]
    fn broken_packages_are_errors_and_nothing_worse() {
        let good = package(CONTROL, "", &[("./usr/share/applications/notes.desktop", File::Is(ENTRY.as_bytes()))]);
        for at in (72..good.len()).step_by(7) {
            let mut bad = good.clone();
            bad[at] ^= 0xff;
            drop(read(bad));
        }
        assert!(read(deb(&[("control.tar", &tar_of(&[])), ("data.tar", &tar_of(&[]))])).is_err());
    }

    #[test]
    fn makers_and_versions_read_as_people_write_them() {
        assert_eq!(maker("Balena Ltd. <hello@balena.io>"), "Balena Ltd.");
        assert_eq!(maker("VSCodium Team https://github.com/x"), "VSCodium Team");
        assert_eq!(maker("root@localhost"), "");
        assert_eq!(plain_version("1:2.3-4"), "2.3");
        assert_eq!(plain_version("1.19.1+66"), "1.19.1");
        assert_eq!(plain_version("131.0.6778.85-1"), "131.0.6778.85");
    }
}
