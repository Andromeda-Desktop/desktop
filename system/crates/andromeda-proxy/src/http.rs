//! HTTP/1.x heads and body framing, as much as a proxy needs.

use std::io;

use tokio::io::{AsyncBufRead, AsyncBufReadExt, AsyncReadExt, AsyncWrite, AsyncWriteExt};

pub const HEAD_LIMIT: usize = 64 * 1024;
const HEADERS: usize = 128;

#[derive(Debug)]
pub enum HeadError {
    TooLarge,
    Invalid,
    Io(io::Error),
}

impl From<io::Error> for HeadError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

/// One line with its `\n`, at most `limit` bytes; empty at the end of the stream.
async fn line<R: AsyncBufRead + Unpin>(from: &mut R, limit: usize) -> io::Result<Vec<u8>> {
    let mut line = Vec::new();
    (&mut *from).take(limit as u64 + 1).read_until(b'\n', &mut line).await?;
    Ok(line)
}

/// The next head up to its empty line; `None` when the stream ends before it begins.
pub async fn read_head<R: AsyncBufRead + Unpin>(from: &mut R) -> Result<Option<Vec<u8>>, HeadError> {
    let mut head = Vec::new();
    loop {
        let next = line(from, HEAD_LIMIT - head.len()).await?;
        if next.is_empty() {
            return if head.is_empty() { Ok(None) } else { Err(HeadError::Invalid) };
        }
        if head.len() + next.len() > HEAD_LIMIT {
            return Err(HeadError::TooLarge);
        }
        if !next.ends_with(b"\n") {
            return Err(HeadError::Invalid);
        }
        let empty = next == b"\r\n" || next == b"\n";
        // Empty lines before the start line are allowed and mean nothing.
        if empty && head.is_empty() {
            continue;
        }
        head.extend_from_slice(&next);
        if empty {
            return Ok(Some(head));
        }
    }
}

#[derive(Debug, Default)]
pub struct Headers(pub Vec<(String, Vec<u8>)>);

impl Headers {
    fn parsed(headers: &[httparse::Header<'_>]) -> Self {
        Self(headers.iter().map(|h| (h.name.to_owned(), h.value.to_vec())).collect())
    }

    pub fn all<'a>(&'a self, name: &'a str) -> impl Iterator<Item = &'a [u8]> {
        self.0.iter().filter(move |(n, _)| n.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_slice())
    }

    /// The comma-separated words of every header of this name, lower case.
    pub fn words(&self, name: &str) -> Vec<String> {
        self.all(name)
            .flat_map(|value| {
                String::from_utf8_lossy(value).split(',').map(|w| w.trim().to_ascii_lowercase()).collect::<Vec<_>>()
            })
            .filter(|word| !word.is_empty())
            .collect()
    }

    pub fn write(&self, out: &mut Vec<u8>, keep: impl Fn(&str) -> bool) {
        for (name, value) in &self.0 {
            if keep(&name.to_ascii_lowercase()) {
                out.extend_from_slice(name.as_bytes());
                out.extend_from_slice(b": ");
                out.extend_from_slice(value);
                out.extend_from_slice(b"\r\n");
            }
        }
    }
}

#[derive(Debug)]
pub struct Request {
    pub method: String,
    pub target: String,
    /// The `x` of HTTP/1.x.
    pub minor: u8,
    pub headers: Headers,
}

#[derive(Debug)]
pub struct Response {
    pub minor: u8,
    pub status: u16,
    pub reason: String,
    pub headers: Headers,
}

pub fn parse_request(head: &[u8]) -> Result<Request, HeadError> {
    let mut slots = [httparse::EMPTY_HEADER; HEADERS];
    let mut parsed = httparse::Request::new(&mut slots);
    let status = parsed.parse(head).map_err(|_| HeadError::Invalid)?;
    match (status.is_complete(), parsed.method, parsed.path, parsed.version) {
        (true, Some(method), Some(target), Some(minor)) => Ok(Request {
            method: method.to_owned(),
            target: target.to_owned(),
            minor,
            headers: Headers::parsed(parsed.headers),
        }),
        _ => Err(HeadError::Invalid),
    }
}

pub fn parse_response(head: &[u8]) -> Result<Response, HeadError> {
    let mut slots = [httparse::EMPTY_HEADER; HEADERS];
    let mut parsed = httparse::Response::new(&mut slots);
    let status = parsed.parse(head).map_err(|_| HeadError::Invalid)?;
    match (status.is_complete(), parsed.version, parsed.code) {
        (true, Some(minor), Some(code)) => Ok(Response {
            minor,
            status: code,
            reason: parsed.reason.unwrap_or_default().to_owned(),
            headers: Headers::parsed(parsed.headers),
        }),
        _ => Err(HeadError::Invalid),
    }
}

/// Where a message's body ends.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Body {
    Empty,
    Length(u64),
    Chunked,
    /// Where the connection ends; responses only.
    Close,
}

fn length(headers: &Headers) -> Result<Option<u64>, HeadError> {
    let mut found = None;
    for word in headers.words("content-length") {
        if !word.bytes().all(|b| b.is_ascii_digit()) {
            return Err(HeadError::Invalid);
        }
        let value: u64 = word.parse().map_err(|_| HeadError::Invalid)?;
        if found.replace(value).is_some_and(|earlier| earlier != value) {
            return Err(HeadError::Invalid);
        }
    }
    Ok(found)
}

/// Rejects what two servers could frame differently.
pub fn request_body(request: &Request) -> Result<Body, HeadError> {
    let coding = request.headers.words("transfer-encoding");
    let length = length(&request.headers)?;
    match (coding.last().map(String::as_str), length) {
        (None, None | Some(0)) => Ok(Body::Empty),
        (None, Some(length)) => Ok(Body::Length(length)),
        (Some("chunked"), None) => Ok(Body::Chunked),
        (Some(_), _) => Err(HeadError::Invalid),
    }
}

pub fn response_body(response: &Response, method: &str) -> Result<Body, HeadError> {
    if method == "HEAD" || matches!(response.status, 100..=199 | 204 | 304) {
        return Ok(Body::Empty);
    }
    let coding = response.headers.words("transfer-encoding");
    if let Some(last) = coding.last() {
        return Ok(if last == "chunked" { Body::Chunked } else { Body::Close });
    }
    Ok(match length(&response.headers)? {
        Some(0) => Body::Empty,
        Some(length) => Body::Length(length),
        None => Body::Close,
    })
}

/// Which side of a body's passage failed.
#[derive(Debug)]
pub enum Cut {
    /// It could not be read whole: it ended early or is not well framed.
    From(io::Error),
    To(io::Error),
}

impl std::fmt::Display for Cut {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::From(e) => write!(f, "reading: {e}"),
            Self::To(e) => write!(f, "writing: {e}"),
        }
    }
}

fn short() -> Cut {
    Cut::From(io::Error::new(io::ErrorKind::UnexpectedEof, "the body ended early"))
}

fn bad(what: &'static str) -> Cut {
    Cut::From(io::Error::new(io::ErrorKind::InvalidData, what))
}

async fn put<W: AsyncWrite + Unpin>(to: &mut W, bytes: &[u8]) -> Result<(), Cut> {
    to.write_all(bytes).await.map_err(Cut::To)
}

async fn flush<W: AsyncWrite + Unpin>(to: &mut W) -> Result<(), Cut> {
    to.flush().await.map_err(Cut::To)
}

/// Passes `count` bytes on, a buffer at a time.
async fn copy<R, W>(from: &mut R, to: &mut W, mut count: u64) -> Result<(), Cut>
where
    R: AsyncBufRead + Unpin,
    W: AsyncWrite + Unpin,
{
    while count > 0 {
        let have = from.fill_buf().await.map_err(Cut::From)?;
        if have.is_empty() {
            return Err(short());
        }
        let take = usize::try_from(count).map_or(have.len(), |count| have.len().min(count));
        put(to, &have[..take]).await?;
        flush(to).await?;
        from.consume(take);
        count -= take as u64;
    }
    Ok(())
}

/// Passes one body on as it is framed.
pub async fn copy_body<R, W>(from: &mut R, to: &mut W, body: Body) -> Result<(), Cut>
where
    R: AsyncBufRead + Unpin,
    W: AsyncWrite + Unpin,
{
    match body {
        Body::Empty => Ok(()),
        Body::Length(length) => copy(from, to, length).await,
        Body::Close => loop {
            let have = from.fill_buf().await.map_err(Cut::From)?;
            if have.is_empty() {
                return flush(to).await;
            }
            let count = have.len();
            put(to, have).await?;
            flush(to).await?;
            from.consume(count);
        },
        Body::Chunked => loop {
            let size_line = line(from, 1024).await.map_err(Cut::From)?;
            let digits = size_line.split(|&b| matches!(b, b';' | b'\r' | b'\n')).next().unwrap_or_default();
            let size = std::str::from_utf8(digits)
                .ok()
                .map(str::trim)
                .filter(|d| !d.is_empty() && d.bytes().all(|b| b.is_ascii_hexdigit()))
                .and_then(|d| u64::from_str_radix(d, 16).ok())
                .filter(|_| size_line.ends_with(b"\n"))
                .ok_or_else(|| bad("bad chunk size"))?;
            put(to, &size_line).await?;
            if size == 0 {
                let mut left = HEAD_LIMIT;
                loop {
                    let trailer = line(from, left).await.map_err(Cut::From)?;
                    if !trailer.ends_with(b"\n") {
                        return Err(short());
                    }
                    left = left.checked_sub(trailer.len()).ok_or_else(|| bad("trailers too large"))?;
                    put(to, &trailer).await?;
                    if trailer == b"\r\n" || trailer == b"\n" {
                        return flush(to).await;
                    }
                }
            }
            copy(from, to, size).await?;
            let end = line(from, 2).await.map_err(Cut::From)?;
            if end != b"\r\n" && end != b"\n" {
                return Err(bad("bad chunk end"));
            }
            put(to, &end).await?;
            flush(to).await?;
        },
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn framing_ends_where_the_message_ends() {
        for (body, wire) in
            [(Body::Length(3), &b"abc"[..]), (Body::Chunked, b"3;x=y\r\nabc\r\n0\r\nTrailer: 1\r\n\r\n")]
        {
            let input = [wire, b"GET next"].concat();
            let mut from = &input[..];
            let mut to = Vec::new();
            copy_body(&mut from, &mut to, body).await.unwrap();
            assert_eq!((to.as_slice(), from), (wire, &b"GET next"[..]));
        }
        for wire in [&b"zz\r\n"[..], b"3\r\nabcX\r\n0\r\n\r\n", b"3\r\nab"] {
            let mut from = wire;
            assert!(copy_body(&mut from, &mut Vec::new(), Body::Chunked).await.is_err());
        }
        let request = |headers: &str| parse_request(format!("POST / HTTP/1.1\r\n{headers}\r\n").as_bytes()).unwrap();
        for bad in [
            "Content-Length: 1\r\nTransfer-Encoding: chunked\r\n",
            "Content-Length: 1\r\nContent-Length: 2\r\n",
            "Content-Length: +1\r\n",
            "Transfer-Encoding: chunked, gzip\r\n",
        ] {
            assert!(request_body(&request(bad)).is_err(), "{bad}");
        }
    }
}
