//! `andromeda-raw thumbnail <size> <input> <output.png>`: a freedesktop thumbnailer for raw files in which the camera kept
//! no picture that `raw_preview.cpp` can show.
//! `andromeda-raw develop`: develops one raw file. It reads the file's length (u64) and bytes, then the camera's own picture: its
//! full width and height, the width and height of a smaller one (u32 each, all 0: there is none) and that one's red,
//! green, blue and alpha bytes, upright. It writes the photo's width and height (u32) and its two pictures
//! (`andromeda_raw::Photo`). Numbers are little-endian. Any failure ends it without a picture.

use andromeda_raw::calm::calm;
use andromeda_raw::libraw::LibRaw;
use andromeda_raw::picture::{Picture, fitted};
use andromeda_raw::{Camera, SAMPLE, develop};
use anyhow::{Context, Result, bail, ensure};
use std::ffi::OsString;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

/// More than any camera writes.
const LARGEST: u64 = 1 << 30;

fn main() -> Result<()> {
    env_logger::init();
    let args: Vec<OsString> = std::env::args_os().skip(1).collect();
    match args.as_slice() {
        [what] if what == "develop" => from_editor(),
        [what, size, from, to] if what == "thumbnail" => {
            thumbnail(size.to_str().context("the size")?.parse()?, Path::new(from), Path::new(to))
        }
        _ => bail!("usage: andromeda-raw develop | thumbnail <size> <input> <output.png>"),
    }
}

fn from_editor() -> Result<()> {
    let libraw = LibRaw::load()?;
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Document)?;
    let mut input = std::io::stdin().lock();
    let mut size = [0; 8];
    input.read_exact(&mut size)?;
    let file = read(&mut input, u64::from_le_bytes(size))?;
    let camera = camera(&mut input).context("the camera's picture")?;
    let mut raw = libraw.develop(&file)?;
    drop(file);
    calm(&mut raw);
    let photo = develop(&raw, camera.as_ref())?;
    drop(raw);
    let mut out = std::io::stdout().lock();
    out.write_all(&u32::try_from(photo.width)?.to_le_bytes())?;
    out.write_all(&u32::try_from(photo.height)?.to_le_bytes())?;
    out.write_all(photo.shown.as_flattened())?;
    out.write_all(photo.beyond.as_flattened())?;
    out.flush()?;
    Ok(())
}

fn read(input: &mut impl Read, size: u64) -> Result<Vec<u8>> {
    ensure!(size > 0 && size <= LARGEST, "a file of {size} bytes");
    let mut file = vec![];
    file.try_reserve_exact(usize::try_from(size)?)?;
    input.take(size).read_to_end(&mut file)?;
    ensure!(file.len() as u64 == size, "the file ends early");
    Ok(file)
}

fn thumbnail(size: usize, from: &Path, to: &Path) -> Result<()> {
    let libraw = LibRaw::load()?;
    let mut from = std::fs::File::open(from).context("open")?;
    let to = std::io::BufWriter::new(std::fs::File::create(to).context("create")?);
    andromeda_sandbox::enter(andromeda_sandbox::Profile::Document)?;
    let length = from.seek(SeekFrom::End(0))?;
    from.rewind()?;
    let raw = libraw.develop(&read(&mut from, length)?)?;
    let photo = develop(&raw, None)?;
    drop(raw);
    let small =
        Picture::shrunk(photo.width, photo.height, fitted(photo.width, photo.height, size.clamp(16, 4096)), |x, y| {
            let [r, g, b, _] = photo.shown[y * photo.width + x];
            [r, g, b].map(f32::from)
        });
    let mut encoder = png::Encoder::new(to, u32::try_from(small.width)?, u32::try_from(small.height)?);
    encoder.set_color(png::ColorType::Rgb);
    encoder.set_compression(png::Compression::Fast);
    let bytes: Vec<u8> = small.rgb.iter().flatten().map(|v| (v + 0.5) as u8).collect();
    encoder.write_header()?.write_image_data(&bytes)?;
    Ok(())
}

fn camera(input: &mut impl Read) -> Result<Option<Camera>> {
    let mut four = [0; 4];
    let mut number = || -> Result<usize> {
        input.read_exact(&mut four)?;
        Ok(usize::try_from(u32::from_le_bytes(four))?)
    };
    let (fw, fh, width, height) = (number()?, number()?, number()?, number()?);
    if width == 0 || height == 0 {
        return Ok(None);
    }
    ensure!(width <= SAMPLE && height <= SAMPLE && fw >= width && fh >= height && fw.max(fh) < 1 << 17, "its size");
    let mut bytes = vec![0; width * height * 4];
    input.read_exact(&mut bytes)?;
    let rgb = bytes.as_chunks::<4>().0.iter().map(|p| [p[0], p[1], p[2]].map(|v| f32::from(v) / 255.0)).collect();
    Ok(Some(Camera { full: (fw, fh), picture: Picture { width, height, rgb } }))
}
