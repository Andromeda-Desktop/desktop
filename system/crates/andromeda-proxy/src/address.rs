//! What a user pastes as a proxy's address. No I/O, and no error repeats the input: it can hold a password.

use std::fmt;

use crate::keyring::Secret;
use crate::list::Kind;
use crate::route::HostPort;

#[derive(Debug)]
pub struct Pasted {
    pub kind: Kind,
    /// `host:port` for a proxy, the URL of a setup file; never with a name or password.
    pub address: String,
    pub user: Option<String>,
    pub password: Option<Secret>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    Empty,
    Scheme,
    Host,
    Port,
    Path,
    KindMismatch,
    SignIn,
    SetupSignIn,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Self::Empty => "the address is empty",
            Self::Scheme => {
                "the address starts with something the proxy settings do not know; use http://, https://, \
                             socks5:// or the link of a setup file"
            }
            Self::Host => "the address has no valid computer name",
            Self::Port => "add the port after the computer name, like proxy.example:8080",
            Self::Path => {
                "that is a web page, not a proxy; a setup file's link ends in .pac or .dat, or starts with pac+"
            }
            Self::KindMismatch => "the address says it is another kind of proxy",
            Self::SignIn => "the name or password in the address cannot be used",
            Self::SetupSignIn => {
                "a setup file's link cannot carry a name or password; add the link, then enter them when its proxy asks"
            }
        })
    }
}

impl std::error::Error for Error {}

fn decode(text: &str) -> Option<String> {
    let mut out = Vec::with_capacity(text.len());
    let mut bytes = text.bytes();
    while let Some(byte) = bytes.next() {
        if byte == b'%' {
            let hex = [bytes.next()?, bytes.next()?];
            if !hex.iter().all(u8::is_ascii_hexdigit) {
                return None;
            }
            out.push(u8::from_str_radix(std::str::from_utf8(&hex).ok()?, 16).ok()?);
        } else {
            out.push(byte);
        }
    }
    String::from_utf8(out).ok()
}

/// A name as `Basic` sign-in can carry it.
pub fn valid_user(user: &str) -> bool {
    user.len() <= 255 && !user.contains(':') && !user.chars().any(char::is_control)
}

/// `kind` is what the user picked, if they did; it says what a bare `host:port` is.
pub fn parse(input: &str, kind: Option<Kind>) -> Result<Pasted, Error> {
    let text = input.trim();
    if text.is_empty() {
        return Err(Error::Empty);
    }
    let (marked, text) = match text.get(..4) {
        Some(head) if head.eq_ignore_ascii_case("pac+") => (true, &text[4..]),
        _ => (false, text),
    };
    let (scheme, rest) = match text.split_once("://") {
        Some((scheme, rest)) => (Some(scheme.to_ascii_lowercase()), rest),
        None => (None, text),
    };
    let scheme = scheme.as_deref();
    if !matches!(scheme, None | Some("http" | "https" | "socks5" | "socks" | "file")) {
        return Err(Error::Scheme);
    }
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let (mut authority, tail) = rest.split_at(end);
    let (mut user, mut password) = (None, None);
    if let Some((sign_in, host)) = authority.rsplit_once('@') {
        authority = host;
        let (name, secret) = sign_in.split_once(':').map_or((sign_in, None), |(n, s)| (n, Some(s)));
        let name = decode(name).filter(|name| valid_user(name)).ok_or(Error::SignIn)?;
        user = Some(name);
        if let Some(secret) = secret {
            let secret = decode(secret).ok_or(Error::SignIn)?;
            password = (!secret.is_empty()).then(|| Secret::new(secret));
        }
    }
    let path = tail.split(['?', '#']).next().unwrap_or_default().to_ascii_lowercase();
    let script_path = matches!(path.rsplit_once('.'), Some((_, "pac" | "dat")));
    let setup = marked
        || scheme == Some("file")
        || kind == Some(Kind::Setup)
        || (matches!(scheme, Some("http" | "https")) && script_path);
    if setup {
        if !matches!(scheme, Some("http" | "https" | "file")) {
            return Err(Error::Scheme);
        }
        if kind.is_some_and(|kind| kind != Kind::Setup) {
            return Err(Error::KindMismatch);
        }
        // Which proxy the file will name is not known here, so nothing typed now could be meant for it.
        if user.is_some() || password.is_some() {
            return Err(Error::SetupSignIn);
        }
        let scheme = scheme.unwrap_or_default();
        if scheme == "file" {
            if !authority.is_empty() || !tail.starts_with('/') {
                return Err(Error::Path);
            }
        } else {
            check_authority(authority)?;
        }
        return Ok(Pasted { kind: Kind::Setup, address: format!("{scheme}://{authority}{tail}"), user, password });
    }
    if !matches!(tail, "" | "/") {
        return Err(Error::Path);
    }
    let said = match scheme {
        Some("http") => Some(Kind::Http),
        Some("https") => Some(Kind::Https),
        Some("socks5" | "socks") => Some(Kind::Socks5),
        _ => None,
    };
    let kind = match (said, kind) {
        (_, Some(Kind::Direct | Kind::Setup)) => return Err(Error::KindMismatch),
        (Some(said), Some(picked)) if said != picked => return Err(Error::KindMismatch),
        (Some(kind), _) | (None, Some(kind)) => kind,
        (None, None) => Kind::Http,
    };
    let at = HostPort::parse(authority).ok_or_else(|| check_authority(authority).err().unwrap_or(Error::Port))?;
    Ok(Pasted { kind, address: at.to_string(), user, password })
}

/// An authority whose port may be left out.
fn check_authority(authority: &str) -> Result<(), Error> {
    if HostPort::parse(authority).is_some() || crate::route::host_name(authority).is_some() {
        return Ok(());
    }
    match authority.rsplit_once(':') {
        Some((host, _)) if crate::route::host_name(host).is_some() => Err(Error::Port),
        _ => Err(Error::Host),
    }
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;

    #[test]
    fn what_a_user_pastes() {
        for (input, kind, address) in [
            (" proxy.office.example:8080 ", Kind::Http, "proxy.office.example:8080"),
            ("http://proxy:3128/", Kind::Http, "proxy:3128"),
            ("HTTPS://proxy:443", Kind::Https, "proxy:443"),
            ("socks5://10.0.0.1:1080", Kind::Socks5, "10.0.0.1:1080"),
            ("socks://[fd00::1]:1080", Kind::Socks5, "[fd00::1]:1080"),
            ("http://wpad/proxy.pac", Kind::Setup, "http://wpad/proxy.pac"),
            ("https://wpad:8443/WPAD.DAT?x=1", Kind::Setup, "https://wpad:8443/WPAD.DAT?x=1"),
            ("pac+http://wpad/script", Kind::Setup, "http://wpad/script"),
            ("file:///etc/office.pac", Kind::Setup, "file:///etc/office.pac"),
        ] {
            let pasted = parse(input, None).unwrap();
            assert_eq!((pasted.kind, pasted.address.as_str()), (kind, address), "{input}");
            assert!(pasted.user.is_none() && pasted.password.is_none());
        }
        assert_eq!(parse("proxy:1080", Some(Kind::Socks5)).unwrap().kind, Kind::Socks5);
        for (input, error) in [
            ("", Error::Empty),
            ("ftp://proxy:21", Error::Scheme),
            ("pac+socks5://x:1", Error::Scheme),
            ("proxy.office.example", Error::Port),
            ("http://proxy", Error::Port),
            ("proxy:0", Error::Port),
            ("proxy:99999", Error::Port),
            (":8080", Error::Host),
            ("pro xy:8080", Error::Host),
            ("http://proxy:8080/login", Error::Path),
            ("file://host/x.pac", Error::Path),
            ("us%3Aer:pw@proxy:1", Error::SignIn),
            ("u%zz:pw@proxy:1", Error::SignIn),
        ] {
            assert_eq!(parse(input, None).unwrap_err(), error, "{input}");
        }
        assert_eq!(parse("http://proxy:1", Some(Kind::Socks5)).unwrap_err(), Error::KindMismatch);
        assert_eq!(parse("proxy:1", Some(Kind::Direct)).unwrap_err(), Error::KindMismatch);
    }

    #[test]
    fn a_sign_in_is_taken_out_and_never_shown() {
        let pasted = parse("http://an%40user:s3cr%3At@pass@proxy:8080", None).unwrap();
        assert_eq!(pasted.address, "proxy:8080");
        assert_eq!(pasted.user.as_deref(), Some("an@user"));
        assert_eq!(pasted.password.as_ref().unwrap().reveal(), "s3cr:t@pass");
        assert!(!format!("{pasted:?}").contains("s3cr"));
        for input in ["http://u:hunter2@wpad/proxy.pac", "pac+https://hunter2@wpad/script"] {
            assert_eq!(parse(input, None).unwrap_err(), Error::SetupSignIn, "{input}");
        }
        for input in [
            "http://u:hunter2@proxy/page",
            "u:hunter2@bad host:1",
            "gopher://u:hunter2@p:1",
            "http://u:hunter2@wpad/proxy.pac",
        ] {
            let error = parse(input, None).unwrap_err();
            assert!(!format!("{error} {error:?}").contains("hunter2"));
        }
    }
}
