use std::collections::HashMap;
use std::fs::File;
use std::hash::{DefaultHasher, Hasher};
use std::io::Read;
use std::os::unix::fs::FileExt;
use std::path::Path;

use anyhow::{Context, Result, ensure};
use rustix::fs::{Mode, OFlags, open};
use serde::Deserialize;
use serde_json::Value;

use super::{Changes, Part, Rect};

const TILE: u32 = 32;

#[derive(Deserialize)]
pub(super) struct Frame {
    pub changes: Changes,
    pub pid: u32,
    pub title: String,
    pub width: u32,
    pub height: u32,
    stride: u32,
    pub x: i64,
    pub y: i64,
    pub scale: f64,
    #[serde(skip)]
    pub data: Vec<u8>,
}

#[derive(Clone, Copy)]
struct Stamp {
    hash: u64,
    content_rev: i64,
}

#[derive(Clone)]
pub struct History {
    pub rev: i64,
    content: Rect,
    scale: f64,
    tiles: Vec<Stamp>,
    popups: HashMap<Rect, Stamp>,
}

impl History {
    pub fn quiet(&mut self, changes: &Changes) {
        if changes.rev >= self.rev {
            let count = self.popups.len();
            self.popups.retain(|rect, _| changes.popups.iter().any(|p| p.rect == *rect));
            if self.popups.len() != count {
                self.rev = changes.rev;
            }
        }
    }
}

impl Frame {
    pub fn open(dir: &Path, value: Value) -> Result<Self> {
        let path = Path::new(value["path"].as_str().context("missing capture path")?);
        let name = path.file_name().context("missing capture file name")?;
        ensure!(dir.join(name).as_os_str() == path.as_os_str(), "capture outside runtime directory");
        let opened = open(path, OFlags::RDONLY | OFlags::NOFOLLOW | OFlags::NONBLOCK | OFlags::CLOEXEC, Mode::empty());
        std::fs::remove_file(path).context("unlink capture")?;
        let mut file = File::from(opened.context("open capture")?);
        let mut frame: Self = serde_json::from_value(value)?;
        frame.changes.validate()?;
        let bounds = Rect { x: frame.x, y: frame.y, width: frame.width, height: frame.height };
        ensure!(bounds.valid() && frame.scale.is_finite() && frame.scale > 0.0, "invalid capture geometry");
        let row = frame.width * 4;
        let meta = file.metadata()?;
        ensure!(
            meta.is_file() && frame.stride >= row && meta.len() == u64::from(frame.stride) * u64::from(frame.height),
            "invalid capture size or stride"
        );
        for rect in std::iter::once(frame.changes.content()).chain(frame.changes.popups.iter().map(|p| p.rect)) {
            ensure!(
                rect.x >= frame.x
                    && rect.y >= frame.y
                    && frame.offset(rect.right(), frame.x) <= frame.width
                    && frame.offset(rect.bottom(), frame.y) <= frame.height,
                "capture does not cover window or popup"
            );
        }
        frame.data = vec![0; (row * frame.height) as usize];
        if frame.stride == row {
            file.read_exact(&mut frame.data)?;
        } else {
            for (y, bytes) in (0..frame.height).zip(frame.data.chunks_exact_mut(row as usize)) {
                file.read_exact_at(bytes, u64::from(y) * u64::from(frame.stride))?;
            }
        }
        Ok(frame)
    }

    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
    fn offset(&self, point: i64, origin: i64) -> u32 {
        ((point - origin) as f64 * self.scale).round() as u32
    }

    pub fn crop(&self, rect: Rect) -> (u32, u32, u32, u32) {
        let x = self.offset(rect.x, self.x).min(self.width - 1);
        let y = self.offset(rect.y, self.y).min(self.height - 1);
        let right = self.offset(rect.right(), self.x).max(x + 1);
        let bottom = self.offset(rect.bottom(), self.y).max(y + 1);
        (x, y, right - x, bottom - y)
    }

    fn stamp(&self, rect: Rect, old: Option<&Stamp>) -> Stamp {
        let (x, y, width, height) = self.crop(rect);
        let mut hash = DefaultHasher::new();
        hash.write_u32(width);
        for row in y..y + height {
            let start = ((row * self.width + x) * 4) as usize;
            hash.write(&self.data[start..start + (width * 4) as usize]);
        }
        let hash = hash.finish();
        match old {
            Some(prior) if prior.hash == hash => *prior,
            _ => Stamp { hash, content_rev: self.changes.rev },
        }
    }

    pub fn filter(&self, previous: Option<&History>, since: Option<i64>) -> Result<(History, Vec<Part>)> {
        let changes = &self.changes;
        let content = changes.content();
        let previous = previous
            .filter(|h| h.content == content && h.scale.to_bits() == self.scale.to_bits() && h.rev <= changes.rev);
        let mut history =
            History { rev: changes.rev, content, scale: self.scale, tiles: Vec::new(), popups: HashMap::new() };
        let mut parts = Vec::new();
        let mut boxes = vec![None::<Rect>; changes.areas.len()];
        for y in (0..content.height).step_by(TILE as usize) {
            for x in (0..content.width).step_by(TILE as usize) {
                let tile = Rect {
                    x: x.into(),
                    y: y.into(),
                    width: TILE.min(content.width - x),
                    height: TILE.min(content.height - y),
                };
                let old = previous.and_then(|h| h.tiles.get(history.tiles.len()));
                let stamp = self.stamp(tile, old);
                history.tiles.push(stamp);
                if !changes.whole && since.is_some_and(|rev| stamp.content_rev > rev) {
                    for (area, bounds) in changes.areas.iter().zip(&mut boxes) {
                        if tile.intersects(*area) {
                            *bounds = Some(match *bounds {
                                None => tile,
                                Some(b) => b.union(tile)?,
                            });
                        }
                    }
                }
            }
        }
        if changes.whole || since.is_none() {
            parts.push(Part::new(content, false));
        } else {
            parts.extend(boxes.into_iter().flatten().map(|rect| Part::new(rect, false)));
        }
        for popup in &changes.popups {
            let old = previous.and_then(|h| h.popups.get(&popup.rect));
            let stamp = self.stamp(popup.rect, old);
            history.popups.insert(popup.rect, stamp);
            if popup.changed && since.is_none_or(|rev| stamp.content_rev > rev) {
                parts.push(Part::new(popup.rect, true));
            }
        }
        Ok((history, parts))
    }
}

impl Rect {
    pub fn union(self, other: Self) -> Result<Self> {
        let x = self.x.min(other.x);
        let y = self.y.min(other.y);
        Ok(Self {
            x,
            y,
            width: (self.right().max(other.right()) - x).try_into()?,
            height: (self.bottom().max(other.bottom()) - y).try_into()?,
        })
    }
}
