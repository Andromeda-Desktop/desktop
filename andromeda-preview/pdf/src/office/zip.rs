//! A zip archive, as Word and Excel files are.

use std::io::Write as _;

#[derive(Default)]
pub struct Zip {
    out: Vec<u8>,
    list: Vec<u8>,
    count: u16,
}

impl Zip {
    /// Adds a file. Pictures are packed already and go in as they are.
    pub fn add(&mut self, name: &str, data: &[u8]) {
        let packed = if name.ends_with(".png") || name.ends_with(".jpeg") {
            None
        } else {
            let mut z = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::new(6));
            z.write_all(data).and_then(|()| z.finish()).ok().filter(|p| p.len() < data.len())
        };
        let body = packed.as_deref().unwrap_or(data);
        let mut crc = flate2::Crc::new();
        crc.update(data);
        let at = u32::try_from(self.out.len()).unwrap_or(u32::MAX);
        let mut head = Vec::with_capacity(26);
        // Version 2.0, names in UTF-8, how it is packed, and the first day this format knows.
        for v in [20_u16, 0x800, if packed.is_some() { 8 } else { 0 }, 0, 0x21] {
            head.extend_from_slice(&v.to_le_bytes());
        }
        for v in [crc.sum(), u32::try_from(body.len()).unwrap_or(u32::MAX), u32::try_from(data.len()).unwrap_or(u32::MAX)] {
            head.extend_from_slice(&v.to_le_bytes());
        }
        head.extend_from_slice(&u16::try_from(name.len()).unwrap_or(0).to_le_bytes());
        head.extend_from_slice(&[0, 0]);
        self.out.extend_from_slice(b"PK\x03\x04");
        self.out.extend_from_slice(&head);
        self.out.extend_from_slice(name.as_bytes());
        self.out.extend_from_slice(body);
        self.list.extend_from_slice(b"PK\x01\x02\x14\x00");
        self.list.extend_from_slice(&head);
        self.list.extend_from_slice(&[0; 10]);
        self.list.extend_from_slice(&at.to_le_bytes());
        self.list.extend_from_slice(name.as_bytes());
        self.count += 1;
    }

    #[must_use]
    pub fn finish(mut self) -> Vec<u8> {
        let (at, long) = (u32::try_from(self.out.len()).unwrap_or(u32::MAX), u32::try_from(self.list.len()).unwrap_or(u32::MAX));
        self.out.append(&mut self.list);
        self.out.extend_from_slice(b"PK\x05\x06\0\0\0\0");
        for v in [self.count, self.count] {
            self.out.extend_from_slice(&v.to_le_bytes());
        }
        self.out.extend_from_slice(&long.to_le_bytes());
        self.out.extend_from_slice(&at.to_le_bytes());
        self.out.extend_from_slice(&[0, 0]);
        self.out
    }
}
