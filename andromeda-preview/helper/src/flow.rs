//! What the pages say, in the order they are read, for reading them aloud.

use crate::decode::{Pdf, sealed};
use crate::proto::{ERR_RANGE, Msg, OP_FLOW_REPLY};
use andromeda_pdf::flow::After;
use rustix::fd::OwnedFd;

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
        let long = |v: usize| u32::try_from(v).unwrap_or(u32::MAX).to_le_bytes();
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
            for word in &one.words {
                bytes.extend(long(word.at.start));
                bytes.extend(long(word.at.end));
                #[allow(clippy::cast_possible_truncation)]
                bytes.extend(word.area.iter().flat_map(|v| (*v as f32).to_le_bytes()));
            }
        }
        let fd = if said.is_empty() { None } else { Some(sealed("preview-flow", &bytes)?) };
        Ok((Msg::new(OP_FLOW_REPLY, index, u32::try_from(said.len()).unwrap_or(0), 0, 0), fd))
    }
}
