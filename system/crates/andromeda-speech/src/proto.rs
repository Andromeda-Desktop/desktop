//! What the service and its sandboxed child say to each other over the child's stdin and stdout: frames of a
//! little-endian u32 length and a tagged body. The child answers each request with one reply, after one `Ready`.

use anyhow::{Result, bail, ensure};
use std::io::{Read, Write};

/// Larger than any request or reply: a chunk of sound or a few seconds of capture.
pub const LARGEST_FRAME: usize = 8 << 20;

#[derive(Debug, PartialEq)]
pub enum Request {
    /// Starts a sentence; answered with its first chunk.
    Say { rate: f32, text: String },
    /// The next chunk of the sentence, at this rate.
    Next { rate: f32 },
    /// Interleaved samples of one stream.
    Hear { id: u32, channels: u8, samples: Vec<i16> },
    /// Ends a stream.
    Forget { id: u32 },
}

/// A word that begins in a chunk: its bytes in the sentence and the chunk's sample it begins at.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Word {
    pub start: u32,
    pub end: u32,
    pub at: u32,
}

#[derive(Debug, PartialEq)]
pub enum Reply {
    /// The model is loaded. `rate` is the sample rate of its sound.
    Ready {
        rate: u32,
    },
    Chunk {
        last: bool,
        words: Vec<Word>,
        samples: Vec<i16>,
    },
    /// The loudness of the samples heard and the text they added.
    Heard {
        level: f32,
        text: String,
    },
    Done,
}

struct Body<'a>(&'a [u8]);

impl Body<'_> {
    fn take<const N: usize>(&mut self) -> Result<[u8; N]> {
        let Some((head, rest)) = self.0.split_first_chunk::<N>() else { bail!("short frame") };
        self.0 = rest;
        Ok(*head)
    }

    fn u32(&mut self) -> Result<u32> {
        Ok(u32::from_le_bytes(self.take()?))
    }

    fn f32(&mut self) -> Result<f32> {
        Ok(f32::from_le_bytes(self.take()?))
    }

    fn samples(&mut self) -> Result<Vec<i16>> {
        let (pairs, rest) = std::mem::take(&mut self.0).as_chunks::<2>();
        ensure!(rest.is_empty(), "half a sample");
        Ok(pairs.iter().map(|&pair| i16::from_le_bytes(pair)).collect())
    }

    fn text(&mut self) -> Result<String> {
        Ok(String::from_utf8(std::mem::take(&mut self.0).to_vec())?)
    }
}

fn push_samples(out: &mut Vec<u8>, samples: &[i16]) {
    out.extend(samples.iter().flat_map(|s| s.to_le_bytes()));
}

impl Request {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        match self {
            Self::Say { rate, text } => {
                out.push(1);
                out.extend(rate.to_le_bytes());
                out.extend(text.as_bytes());
            }
            Self::Next { rate } => {
                out.push(2);
                out.extend(rate.to_le_bytes());
            }
            Self::Hear { id, channels, samples } => {
                out.push(3);
                out.extend(id.to_le_bytes());
                out.push(*channels);
                push_samples(&mut out, samples);
            }
            Self::Forget { id } => {
                out.push(4);
                out.extend(id.to_le_bytes());
            }
        }
        out
    }

    pub fn decode(body: &[u8]) -> Result<Self> {
        let mut body = Body(body);
        let [tag] = body.take()?;
        let request = match tag {
            1 => Self::Say { rate: body.f32()?, text: body.text()? },
            2 => Self::Next { rate: body.f32()? },
            3 => {
                let id = body.u32()?;
                let [channels] = body.take()?;
                Self::Hear { id, channels, samples: body.samples()? }
            }
            4 => Self::Forget { id: body.u32()? },
            other => bail!("unknown request {other}"),
        };
        ensure!(body.0.is_empty(), "long frame");
        Ok(request)
    }
}

impl Reply {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::new();
        match self {
            Self::Ready { rate } => {
                out.push(1);
                out.extend(rate.to_le_bytes());
            }
            Self::Chunk { last, words, samples } => {
                out.push(2);
                out.push(u8::from(*last));
                out.extend((words.len() as u32).to_le_bytes());
                for word in words {
                    for value in [word.start, word.end, word.at] {
                        out.extend(value.to_le_bytes());
                    }
                }
                push_samples(&mut out, samples);
            }
            Self::Heard { level, text } => {
                out.push(3);
                out.extend(level.to_le_bytes());
                out.extend(text.as_bytes());
            }
            Self::Done => out.push(4),
        }
        out
    }

    pub fn decode(body: &[u8]) -> Result<Self> {
        let mut body = Body(body);
        let [tag] = body.take()?;
        let reply = match tag {
            1 => Self::Ready { rate: body.u32()? },
            2 => {
                let [last] = body.take()?;
                let count = body.u32()? as usize;
                ensure!(count <= body.0.len() / 12, "more words than the frame holds");
                let words = (0..count)
                    .map(|_| Ok(Word { start: body.u32()?, end: body.u32()?, at: body.u32()? }))
                    .collect::<Result<_>>()?;
                Self::Chunk { last: last != 0, words, samples: body.samples()? }
            }
            3 => Self::Heard { level: body.f32()?, text: body.text()? },
            4 => Self::Done,
            other => bail!("unknown reply {other}"),
        };
        ensure!(body.0.is_empty(), "long frame");
        Ok(reply)
    }
}

pub fn write_frame(out: &mut impl Write, body: &[u8]) -> Result<()> {
    out.write_all(&(body.len() as u32).to_le_bytes())?;
    out.write_all(body)?;
    Ok(out.flush()?)
}

/// The next frame's body; none at the end of the stream.
pub fn read_frame(input: &mut impl Read) -> Result<Option<Vec<u8>>> {
    let mut head = [0; 4];
    let mut got = 0;
    while got < head.len() {
        match input.read(&mut head[got..]) {
            Ok(0) if got == 0 => return Ok(None),
            Ok(0) => bail!("cut frame"),
            Ok(n) => got += n,
            Err(error) if error.kind() == std::io::ErrorKind::Interrupted => {}
            Err(error) => return Err(error.into()),
        }
    }
    let length = u32::from_le_bytes(head) as usize;
    ensure!(length <= LARGEST_FRAME, "frame of {length} bytes");
    let mut body = vec![0; length];
    input.read_exact(&mut body)?;
    Ok(Some(body))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_is_sent_is_what_arrives() {
        for request in [
            Request::Say { rate: 1.5, text: "Grüße.".into() },
            Request::Next { rate: 0.5 },
            Request::Hear { id: 7, channels: 2, samples: vec![i16::MIN, 0, 1, i16::MAX] },
            Request::Forget { id: 7 },
        ] {
            assert_eq!(Request::decode(&request.encode()).unwrap(), request);
        }
        let words = vec![Word { start: 0, end: 6, at: 12 }];
        for reply in [
            Reply::Ready { rate: 22_050 },
            Reply::Chunk { last: true, words, samples: vec![-1, 2] },
            Reply::Heard { level: 0.25, text: " word".into() },
            Reply::Done,
        ] {
            assert_eq!(Reply::decode(&reply.encode()).unwrap(), reply);
        }
    }

    #[test]
    fn a_broken_frame_is_an_error() {
        let chunk_with_no_room_for_its_words = [2, 0, 255, 255, 255, 255];
        for body in [&[][..], &[9], &[2, 0], &[3, 1, 0, 0, 0, 2, 5], &[1, 0, 0, 0, 0, 0xff], &[4, 1, 0, 0, 0, 0]] {
            assert!(Request::decode(body).is_err(), "{body:?}");
        }
        assert!(Reply::decode(&chunk_with_no_room_for_its_words).is_err());
        let huge = u32::MAX.to_le_bytes();
        let cut = [5, 0, 0, 0, 1];
        for stream in [&huge[..], &cut, &[1, 0]] {
            assert!(read_frame(&mut &*stream).is_err(), "{stream:?}");
        }
        assert_eq!(read_frame(&mut &[][..]).unwrap(), None);
    }
}
