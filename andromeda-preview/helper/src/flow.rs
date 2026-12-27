//! What the pages say, in the order they are read, for reading them aloud and for showing them as text that
//! flows.

use crate::decode::{Pdf, sealed};
use crate::proto::{ERR_RANGE, Msg, OP_FLOW_REPLY, OP_FLOWING_REPLY};
use andromeda_pdf::flow::{After, Kind, Spoken};
use rustix::fd::OwnedFd;

fn long(v: usize) -> [u8; 4] {
    u32::try_from(v).unwrap_or(u32::MAX).to_le_bytes()
}

#[allow(clippy::cast_possible_truncation)]
fn place(area: [f64; 4], bytes: &mut Vec<u8>) {
    bytes.extend(area.iter().flat_map(|v| (*v as f32).to_le_bytes()));
}

fn words(all: &[Spoken], bytes: &mut Vec<u8>) {
    for word in all {
        bytes.extend(long(word.at.start));
        bytes.extend(long(word.at.end));
        place(word.area, bytes);
    }
}

impl Pdf {
    /// What page `index` says, as `OP_FLOW_REPLY` has it.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the file cannot be read.
    pub fn flow(&mut self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        if index >= self.count() {
            return Err(ERR_RANGE);
        }
        let mut flow = std::mem::take(&mut self.flow);
        let said = self.reading(|doc| flow.page(doc, index as usize))?;
        self.flow = flow;
        let mut bytes = Vec::new();
        for one in &said {
            let after: u32 = match one.after {
                After::Break => 0,
                After::Cell => 1,
                After::Same => 2,
            };
            bytes.extend(after.to_le_bytes());
            bytes.extend(long(one.text.len()));
            bytes.extend(long(one.words.len()));
            bytes.extend(one.text.as_bytes());
            words(&one.words, &mut bytes);
        }
        let fd = if said.is_empty() { None } else { Some(sealed("preview-flow", &bytes)?) };
        Ok((Msg::new(OP_FLOW_REPLY, index, u32::try_from(said.len()).unwrap_or(0), 0, 0), fd))
    }
    /// Page `index` as blocks that flow, as `OP_FLOWING_REPLY` has them.
    ///
    /// # Errors
    /// `ERR_RANGE` for a page past the end, `ERR_DECODE` when the file cannot be read.
    pub fn flowing(&mut self, index: u32) -> Result<(Msg, Option<OwnedFd>), u32> {
        if index >= self.count() {
            return Err(ERR_RANGE);
        }
        let mut flow = std::mem::take(&mut self.flow);
        let blocks = self.reading(|doc| flow.blocks(doc, index as usize))?;
        self.flow = flow;
        let mut bytes = Vec::new();
        for one in &blocks {
            let kind: u32 = match one.kind {
                Kind::Text => 0,
                Kind::Item => 1,
                Kind::Note => 2,
                Kind::Figure => 3,
                Kind::Heading(n) => 4 + u32::from(n),
            };
            bytes.extend(kind.to_le_bytes());
            bytes.extend((one.align as u32).to_le_bytes());
            place(one.area, &mut bytes);
            bytes.extend(long(one.text.len()));
            bytes.extend(long(one.words.len()));
            bytes.extend(long(one.spans.len()));
            bytes.extend(one.text.as_bytes());
            words(&one.words, &mut bytes);
            for span in &one.spans {
                bytes.extend(long(span.at.start));
                bytes.extend(long(span.at.end));
                bytes.extend((u32::from(span.bold) | u32::from(span.italic) << 1).to_le_bytes());
            }
        }
        let fd = if blocks.is_empty() { None } else { Some(sealed("preview-flowing", &bytes)?) };
        Ok((Msg::new(OP_FLOWING_REPLY, index, u32::try_from(blocks.len()).unwrap_or(0), 0, 0), fd))
    }
}
