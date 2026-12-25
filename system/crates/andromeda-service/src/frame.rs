//! Frames over a child's pipes: a little-endian u32 length and a body. The child reads and writes them blocking, the
//! service on its runtime.

use anyhow::{Context, Result, bail, ensure};
use std::io::{ErrorKind, Read, Write};
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

/// Larger than any request or reply of a child.
pub const LARGEST_FRAME: usize = 8 << 20;

pub fn write_frame(out: &mut impl Write, body: &[u8]) -> Result<()> {
    out.write_all(&u32::try_from(body.len())?.to_le_bytes())?;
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
            Err(error) if error.kind() == ErrorKind::Interrupted => {}
            Err(error) => return Err(error.into()),
        }
    }
    let mut body = vec![0; length(u32::from_le_bytes(head))?];
    input.read_exact(&mut body)?;
    Ok(Some(body))
}

fn length(head: u32) -> Result<usize> {
    let length = head as usize;
    ensure!(length <= LARGEST_FRAME, "frame of {length} bytes");
    Ok(length)
}

pub async fn send(out: &mut (impl AsyncWrite + Unpin), body: &[u8]) -> Result<()> {
    out.write_u32_le(u32::try_from(body.len())?).await?;
    out.write_all(body).await?;
    Ok(out.flush().await?)
}

/// The next frame's body; the end of the stream is an error: a child closes its pipe only when it ends.
pub async fn receive(input: &mut (impl AsyncRead + Unpin)) -> Result<Vec<u8>> {
    let head = input.read_u32_le().await.context("the child ended")?;
    let mut body = vec![0; length(head)?];
    input.read_exact(&mut body).await?;
    Ok(body)
}

/// The fields of a frame's body, taken from its start.
pub struct Body<'a>(pub &'a [u8]);

impl<'a> Body<'a> {
    pub fn take<const N: usize>(&mut self) -> Result<[u8; N]> {
        let Some((head, rest)) = self.0.split_first_chunk::<N>() else { bail!("short frame") };
        self.0 = rest;
        Ok(*head)
    }

    pub fn u8(&mut self) -> Result<u8> {
        let [byte] = self.take()?;
        Ok(byte)
    }

    pub fn u32(&mut self) -> Result<u32> {
        Ok(u32::from_le_bytes(self.take()?))
    }

    pub fn f32(&mut self) -> Result<f32> {
        Ok(f32::from_le_bytes(self.take()?))
    }

    pub fn bytes(&mut self, count: usize) -> Result<&'a [u8]> {
        let (head, rest) = self.0.split_at_checked(count).context("short frame")?;
        self.0 = rest;
        Ok(head)
    }

    /// Everything that is left.
    pub fn rest(&mut self) -> &'a [u8] {
        std::mem::take(&mut self.0)
    }

    /// What is left, as text.
    pub fn text(&mut self) -> Result<String> {
        Ok(String::from_utf8(self.rest().to_vec())?)
    }

    /// The frame has no byte that was not taken.
    pub fn end(&self) -> Result<()> {
        ensure!(self.0.is_empty(), "long frame");
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_frame_arrives_whole_or_is_an_error() {
        let mut stream = Vec::new();
        write_frame(&mut stream, b"one").unwrap();
        write_frame(&mut stream, b"").unwrap();
        let mut input = &stream[..];
        assert_eq!(read_frame(&mut input).unwrap().unwrap(), b"one");
        assert_eq!(read_frame(&mut input).unwrap().unwrap(), b"");
        assert_eq!(read_frame(&mut input).unwrap(), None);
        let huge = u32::MAX.to_le_bytes();
        let cut = [5, 0, 0, 0, 1];
        for stream in [&huge[..], &cut, &[1, 0]] {
            assert!(read_frame(&mut &*stream).is_err(), "{stream:?}");
        }
    }
}
