//! The pixels a caller hands over: a memfd that nobody can change or shrink any more, read row by row and turned
//! into what the models take. They are held in memory only.

use rustix::fs::{SealFlags, fcntl_get_seals};
use std::fs::File;
use std::os::fd::OwnedFd;
use std::os::unix::fs::FileExt;

/// The most pixels of one picture.
pub const LARGEST: u64 = 64_000_000;
/// The most bytes between the starts of two rows, far past any padding of the largest picture.
const WIDEST_ROW: u32 = 1 << 28;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Format {
    Bgrx,
    Bgra,
    Rgba,
    Rgb,
}

impl Format {
    fn parse(name: &str) -> Option<Self> {
        match name {
            "bgrx" => Some(Self::Bgrx),
            "bgra" => Some(Self::Bgra),
            "rgba" => Some(Self::Rgba),
            "rgb" => Some(Self::Rgb),
            _ => None,
        }
    }

    fn bytes(self) -> usize {
        match self {
            Self::Rgb => 3,
            Self::Bgrx | Self::Bgra | Self::Rgba => 4,
        }
    }

    /// Adds one row as blue, green, red; straight alpha is read over white.
    fn convert(self, row: &[u8], out: &mut Vec<u8>) {
        let over_white = |value: u8, alpha: u8| {
            let (value, alpha) = (u32::from(value), u32::from(alpha));
            ((value * alpha + 255 * (255 - alpha) + 127) / 255) as u8
        };
        for p in row.chunks_exact(self.bytes()) {
            match self {
                Self::Bgrx => out.extend_from_slice(&p[..3]),
                Self::Rgb => out.extend([p[2], p[1], p[0]]),
                Self::Bgra => out.extend([p[0], p[1], p[2]].map(|v| over_white(v, p[3]))),
                Self::Rgba => out.extend([p[2], p[1], p[0]].map(|v| over_white(v, p[3]))),
            }
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub enum Refused {
    TooLarge,
    Bad(&'static str),
}

/// A picture that was checked.
#[derive(Debug)]
pub struct Pixels {
    file: File,
    pub width: u32,
    pub height: u32,
    stride: u32,
    format: Format,
}

impl Pixels {
    pub fn check(fd: OwnedFd, width: u32, height: u32, stride: u32, format: &str) -> Result<Self, Refused> {
        let format = Format::parse(format).ok_or(Refused::Bad("unknown format"))?;
        if width == 0 || height == 0 {
            return Err(Refused::Bad("an empty picture"));
        }
        if u64::from(width) * u64::from(height) > LARGEST {
            return Err(Refused::TooLarge);
        }
        if stride > WIDEST_ROW || u64::from(stride) < u64::from(width) * format.bytes() as u64 {
            return Err(Refused::Bad("the stride does not fit the width"));
        }
        // Only a memfd has seals: without them the caller could change or cut the pixels while they are read.
        let sealed = SealFlags::WRITE | SealFlags::SHRINK;
        if !fcntl_get_seals(&fd).is_ok_and(|seals| seals.contains(sealed)) {
            return Err(Refused::Bad("not a memfd sealed against writing and shrinking"));
        }
        let file = File::from(fd);
        let size = file.metadata().map_err(|_| Refused::Bad("no size"))?.len();
        if size != u64::from(stride) * u64::from(height) {
            return Err(Refused::Bad("the size is not stride times height"));
        }
        Ok(Self { file, width, height, stride, format })
    }

    pub fn count(&self) -> u64 {
        u64::from(self.width) * u64::from(self.height)
    }

    /// The `count` rows from `first` on, three bytes a pixel.
    pub fn rows(&self, first: u32, count: u32) -> std::io::Result<Vec<u8>> {
        let line = self.width as usize * self.format.bytes();
        let mut out = Vec::with_capacity(self.width as usize * count as usize * 3);
        let mut row = vec![0; line];
        for y in first..first + count {
            self.file.read_exact_at(&mut row, u64::from(y) * u64::from(self.stride))?;
            self.format.convert(&row, &mut out);
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rustix::fs::{MemfdFlags, fcntl_add_seals, memfd_create};
    use std::io::Write;

    fn memfd(content: &[u8], seals: SealFlags) -> OwnedFd {
        let fd = memfd_create("test", MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING).unwrap();
        let mut file = File::from(fd);
        file.write_all(content).unwrap();
        let fd = OwnedFd::from(file);
        fcntl_add_seals(&fd, seals).unwrap();
        fd
    }

    fn sealed(content: &[u8]) -> OwnedFd {
        memfd(content, SealFlags::WRITE | SealFlags::SHRINK)
    }

    #[test]
    fn only_a_sealed_memfd_of_the_stated_size_is_read() {
        let refused = |fd, w, h, stride, format| Pixels::check(fd, w, h, stride, format).err();
        let pixels = [7; 32];
        assert_eq!(refused(sealed(&pixels), 4, 2, 16, "bgrx"), None);
        assert_eq!(refused(sealed(&pixels), 8000, 8001, 32000, "bgrx"), Some(Refused::TooLarge));
        for (fd, width, height, stride, format) in [
            (memfd(&pixels, SealFlags::SHRINK), 4, 2, 16, "bgrx"),
            (memfd(&pixels, SealFlags::WRITE), 4, 2, 16, "bgrx"),
            (File::open("/dev/zero").unwrap().into(), 4, 2, 16, "bgrx"),
            (sealed(&pixels[..31]), 4, 2, 16, "bgrx"),
            (sealed(&pixels), 4, 1, 16, "bgrx"),
            (sealed(&pixels), 5, 2, 16, "bgrx"),
            (sealed(&pixels), 0, 2, 16, "bgrx"),
            (sealed(&pixels), 4, 2, 16, "yuyv"),
        ] {
            assert!(matches!(refused(fd, width, height, stride, format), Some(Refused::Bad(_))), "{width} {format}");
        }
    }

    #[test]
    fn rows_become_blue_green_red_with_alpha_over_white() {
        // One pixel a row, each row padded by a byte or more.
        for (format, stride, row, wanted) in [
            ("bgrx", 5, &[1, 2, 3, 0, 9][..], [1, 2, 3]),
            ("rgb", 4, &[1, 2, 3, 9], [3, 2, 1]),
            ("bgra", 5, &[0, 0, 0, 0, 9], [255, 255, 255]),
            ("rgba", 5, &[10, 20, 30, 255, 9], [30, 20, 10]),
            ("rgba", 5, &[0, 0, 0, 128, 9], [127, 127, 127]),
        ] {
            let content = [row, row].concat();
            let pixels = Pixels::check(sealed(&content), 1, 2, stride, format).unwrap();
            assert_eq!(pixels.rows(1, 1).unwrap(), wanted, "{format}");
            assert_eq!(pixels.rows(0, 2).unwrap().len(), 6);
        }
    }
}
