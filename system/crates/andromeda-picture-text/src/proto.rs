//! What the service and its sandboxed child say to each other: frames with a tagged body. After one `Ready` the child
//! takes a picture's pixels, finds its lines and reads the ones it is asked for, several at once, in any order.

use crate::geom::Quad;
use crate::script::Script;
use andromeda_service::frame::Body;
use anyhow::{Result, bail, ensure};

/// The pixels of one `Rows` at most: a frame holds them with room to spare.
pub const PIECE: usize = 4 << 20;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Reader {
    Fast,
    Accurate,
    /// The downloaded model of another script.
    Script(Script),
}

impl Reader {
    fn code(self) -> u8 {
        match self {
            Self::Fast => 0,
            Self::Accurate => 1,
            Self::Script(Script::ChineseJapanese) => 2,
            Self::Script(Script::Devanagari) => 3,
            Self::Script(Script::Cyrillic) => 4,
            // The Latin script's readers are the two above.
            Self::Script(Script::Latin) => Self::Accurate.code(),
        }
    }

    fn of(code: u8) -> Result<Self> {
        Ok(match code {
            0 => Self::Fast,
            1 => Self::Accurate,
            2 => Self::Script(Script::ChineseJapanese),
            3 => Self::Script(Script::Devanagari),
            4 => Self::Script(Script::Cyrillic),
            other => bail!("unknown reader {other}"),
        })
    }
}

#[derive(Debug, PartialEq)]
pub enum Request {
    /// A picture of `width` x `height` blue, green and red bytes, which the `Rows` of its job then bring in order.
    Open {
        job: u32,
        width: u32,
        height: u32,
    },
    Rows {
        job: u32,
        data: Vec<u8>,
    },
    /// Answered with `Found`.
    Detect {
        job: u32,
    },
    /// Answered with `Read`. `line`: an index into `Found`.
    Read {
        job: u32,
        line: u32,
        reader: Reader,
    },
    /// Forgets the picture; what is asked of it and not yet read is not answered.
    Close {
        job: u32,
    },
}

#[derive(Clone, Debug, PartialEq)]
pub struct Word {
    /// Bytes of the line's text.
    pub start: u32,
    pub end: u32,
    pub quad: Quad,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct Reading {
    pub text: String,
    pub confidence: f32,
    /// `script::headline` of the line, from the fast reader only.
    pub headline: f32,
    pub words: Vec<Word>,
}

#[derive(Debug, PartialEq)]
pub enum Reply {
    Ready,
    /// The lines in reading order, each with its block.
    Found {
        job: u32,
        lines: Vec<(u32, Quad)>,
    },
    Read {
        job: u32,
        line: u32,
        reader: Reader,
        reading: Reading,
    },
    /// The picture cannot be read.
    Failed {
        job: u32,
    },
}

fn put(out: &mut Vec<u8>, values: &[u32]) {
    out.extend(values.iter().flat_map(|v| v.to_le_bytes()));
}

fn put_quad(out: &mut Vec<u8>, quad: &Quad) {
    out.extend(quad.iter().flatten().flat_map(|v| v.to_le_bytes()));
}

fn quad(body: &mut Body) -> Result<Quad> {
    let mut corners = [[0.0; 2]; 4];
    for value in corners.iter_mut().flatten() {
        *value = body.f32()?;
    }
    Ok(corners)
}

/// A count of items of `size` bytes each, which the rest of the frame can hold.
fn count(body: &mut Body, size: usize) -> Result<usize> {
    let count = body.u32()? as usize;
    ensure!(count <= body.0.len() / size, "more items than the frame holds");
    Ok(count)
}

impl Request {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        match self {
            Self::Open { job, width, height } => {
                out.push(1);
                put(&mut out, &[*job, *width, *height]);
            }
            Self::Rows { job, data } => {
                out.reserve(data.len() + 5);
                out.push(2);
                put(&mut out, &[*job]);
                out.extend_from_slice(data);
            }
            Self::Detect { job } => {
                out.push(3);
                put(&mut out, &[*job]);
            }
            Self::Read { job, line, reader } => {
                out.push(4);
                put(&mut out, &[*job, *line]);
                out.push(reader.code());
            }
            Self::Close { job } => {
                out.push(5);
                put(&mut out, &[*job]);
            }
        }
        out
    }

    pub fn decode(body: &[u8]) -> Result<Self> {
        let mut body = Body(body);
        let request = match body.u8()? {
            1 => Self::Open { job: body.u32()?, width: body.u32()?, height: body.u32()? },
            2 => Self::Rows { job: body.u32()?, data: body.rest().to_vec() },
            3 => Self::Detect { job: body.u32()? },
            4 => Self::Read { job: body.u32()?, line: body.u32()?, reader: Reader::of(body.u8()?)? },
            5 => Self::Close { job: body.u32()? },
            other => bail!("unknown request {other}"),
        };
        body.end()?;
        Ok(request)
    }
}

impl Reply {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        match self {
            Self::Ready => out.push(1),
            Self::Found { job, lines } => {
                out.push(2);
                put(&mut out, &[*job, lines.len() as u32]);
                for (block, quad) in lines {
                    put(&mut out, &[*block]);
                    put_quad(&mut out, quad);
                }
            }
            Self::Read { job, line, reader, reading } => {
                out.push(3);
                put(&mut out, &[*job, *line]);
                out.push(reader.code());
                out.extend(reading.confidence.to_le_bytes());
                out.extend(reading.headline.to_le_bytes());
                put(&mut out, &[reading.words.len() as u32]);
                for word in &reading.words {
                    put(&mut out, &[word.start, word.end]);
                    put_quad(&mut out, &word.quad);
                }
                out.extend(reading.text.as_bytes());
            }
            Self::Failed { job } => {
                out.push(4);
                put(&mut out, &[*job]);
            }
        }
        out
    }

    pub fn decode(body: &[u8]) -> Result<Self> {
        let mut body = Body(body);
        let reply = match body.u8()? {
            1 => Self::Ready,
            2 => {
                let job = body.u32()?;
                let lines =
                    (0..count(&mut body, 36)?).map(|_| Ok((body.u32()?, quad(&mut body)?))).collect::<Result<_>>()?;
                Self::Found { job, lines }
            }
            3 => {
                let (job, line, reader) = (body.u32()?, body.u32()?, Reader::of(body.u8()?)?);
                let (confidence, headline) = (body.f32()?, body.f32()?);
                let words = (0..count(&mut body, 40)?)
                    .map(|_| Ok(Word { start: body.u32()?, end: body.u32()?, quad: quad(&mut body)? }))
                    .collect::<Result<Vec<_>>>()?;
                let text = body.text()?;
                let cut = |at: u32| text.is_char_boundary(at as usize);
                ensure!(words.iter().all(|w| w.start <= w.end && cut(w.start) && cut(w.end)), "words outside the text");
                Self::Read { job, line, reader, reading: Reading { text, confidence, headline, words } }
            }
            4 => Self::Failed { job: body.u32()? },
            other => bail!("unknown reply {other}"),
        };
        body.end()?;
        Ok(reply)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const QUAD: Quad = [[1.0, 2.0], [3.0, 4.0], [5.0, 6.0], [7.0, 8.5]];

    fn read(words: Vec<Word>) -> Reply {
        let reading = Reading { text: "Grüße 12".into(), confidence: 0.5, headline: 0.25, words };
        Reply::Read { job: 7, line: 2, reader: Reader::Script(Script::Cyrillic), reading }
    }

    #[test]
    fn what_is_sent_is_what_arrives_and_a_broken_frame_is_an_error() {
        for request in [
            Request::Open { job: 1, width: 2, height: 3 },
            Request::Rows { job: 1, data: vec![0, 255, 3] },
            Request::Detect { job: 1 },
            Request::Read { job: 1, line: 4, reader: Reader::Accurate },
            Request::Close { job: 1 },
        ] {
            assert_eq!(Request::decode(&request.encode()).unwrap(), request);
        }
        let word = Word { start: 0, end: 7, quad: QUAD };
        for reply in [Reply::Ready, Reply::Found { job: 1, lines: vec![(0, QUAD)] }, read(vec![word.clone()])] {
            assert_eq!(Reply::decode(&reply.encode()).unwrap(), reply);
        }
        // A word that ends inside a letter, and more lines than the frame has room for.
        assert!(Reply::decode(&read(vec![Word { end: 3, ..word }]).encode()).is_err());
        assert!(Reply::decode(&[2, 1, 0, 0, 0, 255, 255, 255, 255]).is_err());
        assert!(Request::decode(&[3, 1, 0, 0, 0, 0]).is_err());
    }
}
