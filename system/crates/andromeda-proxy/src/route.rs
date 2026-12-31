//! Which proxy is in use, which hosts go around it, and the routes a setup file answers. No I/O.

use std::fmt;
use std::net::IpAddr;

use crate::list::Entry;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HostPort {
    /// Without the brackets of an IPv6 address.
    pub host: String,
    pub port: u16,
}

impl HostPort {
    /// `host:port` or `[v6]:port`; the port is required.
    pub fn parse(text: &str) -> Option<Self> {
        let (host, port) = text.rsplit_once(':')?;
        if port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        let port = port.parse().ok().filter(|&port| port != 0)?;
        Some(Self { host: host_name(host)?, port })
    }
}

impl fmt::Display for HostPort {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.host.contains(':') {
            write!(f, "[{}]:{}", self.host, self.port)
        } else {
            write!(f, "{}:{}", self.host, self.port)
        }
    }
}

/// The host of an authority, checked: a name, an IPv4 address or a bracketed IPv6 address.
pub fn host_name(text: &str) -> Option<String> {
    if let Some(inner) = text.strip_prefix('[') {
        let inner = inner.strip_suffix(']')?;
        return inner.parse::<std::net::Ipv6Addr>().ok().map(|_| inner.to_owned());
    }
    let ok = !text.is_empty()
        && text.len() <= 253
        && text.chars().all(|c| c.is_alphanumeric() || matches!(c, '-' | '.' | '_'));
    ok.then(|| text.to_owned())
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Choice {
    Direct,
    Http(HostPort),
    /// An HTTP proxy reached over TLS.
    Https(HostPort),
    Socks5(HostPort),
}

impl Choice {
    /// The form `signs_in` and `asks` hold: how the proxy is reached and where. Host names do not differ by case.
    pub fn key(&self) -> Option<String> {
        let (scheme, at) = match self {
            Self::Direct => return None,
            Self::Http(at) => ("http", at),
            Self::Https(at) => ("https", at),
            Self::Socks5(at) => ("socks5", at),
        };
        let at = HostPort { host: at.host.to_lowercase(), port: at.port };
        Some(format!("{scheme}://{at}"))
    }

    pub fn from_key(key: &str) -> Option<Self> {
        let (scheme, at) = key.split_once("://")?;
        let at = HostPort::parse(at)?;
        match scheme {
            "http" => Some(Self::Http(at)),
            "https" => Some(Self::Https(at)),
            "socks5" => Some(Self::Socks5(at)),
            _ => None,
        }
    }
}

/// The entry in use on `networks` (connection UUIDs): the first switched on that names one of them, else the first
/// switched on for every network.
pub fn in_use(entries: &[Entry], networks: &[String]) -> Option<usize> {
    let on = || entries.iter().enumerate().filter(|(_, entry)| entry.on);
    on().find(|(_, entry)| entry.networks.iter().any(|network| networks.contains(network)))
        .or_else(|| on().find(|(_, entry)| entry.networks.is_empty()))
        .map(|(index, _)| index)
}

fn plain(host: &str) -> String {
    let host = host.strip_prefix('[').and_then(|h| h.strip_suffix(']')).unwrap_or(host);
    host.strip_suffix('.').unwrap_or(host).to_lowercase()
}

/// This computer: always direct.
pub fn is_loopback(host: &str) -> bool {
    let host = plain(host);
    match host.parse::<IpAddr>() {
        Ok(ip) => {
            let ip = ip.to_canonical();
            ip.is_loopback() || ip.is_unspecified()
        }
        Err(_) => host == "localhost" || host.ends_with(".localhost"),
    }
}

/// One "Go directly to" pattern.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Pattern {
    Host(String),
    /// `*.domain` or `.domain`: the names under it.
    Under(String),
    Network(IpAddr, u8),
}

impl Pattern {
    pub fn parse(text: &str) -> Option<Self> {
        let text = text.trim();
        if let Some((address, prefix)) = text.split_once('/') {
            let address: IpAddr = address.parse().ok()?;
            let prefix = prefix.parse().ok()?;
            let bits = if address.is_ipv4() { 32 } else { 128 };
            return (prefix <= bits).then_some(Self::Network(address, prefix));
        }
        if let Ok(address) = plain(text).parse::<IpAddr>() {
            return Some(Self::Network(address, if address.is_ipv4() { 32 } else { 128 }));
        }
        if let Some(domain) = text.strip_prefix("*.").or_else(|| text.strip_prefix('.')) {
            return host_name(domain).map(|domain| Self::Under(plain(&domain)));
        }
        host_name(text).map(|host| Self::Host(plain(&host)))
    }

    fn matches(&self, host: &str) -> bool {
        match self {
            Self::Host(name) => host == name,
            Self::Under(domain) => {
                host.strip_suffix(domain.as_str()).is_some_and(|rest| rest.len() > 1 && rest.ends_with('.'))
            }
            Self::Network(address, prefix) => {
                host.parse::<IpAddr>().is_ok_and(|ip| within(ip.to_canonical(), *address, *prefix))
            }
        }
    }
}

fn within(ip: IpAddr, network: IpAddr, prefix: u8) -> bool {
    let (ip, network, bits) = match (ip, network) {
        (IpAddr::V4(a), IpAddr::V4(b)) => (u128::from(a.to_bits()), u128::from(b.to_bits()), 32),
        (IpAddr::V6(a), IpAddr::V6(b)) => (a.to_bits(), b.to_bits(), 128),
        (IpAddr::V4(_), IpAddr::V6(_)) | (IpAddr::V6(_), IpAddr::V4(_)) => return false,
    };
    let rest = u32::from(bits - prefix);
    ip.checked_shr(rest).unwrap_or(0) == network.checked_shr(rest).unwrap_or(0)
}

/// Whether `host` goes around the proxy whose "Go directly to" list is `patterns`.
pub fn goes_direct(host: &str, patterns: &[String]) -> bool {
    let host = plain(host);
    patterns.iter().filter_map(|text| Pattern::parse(text)).any(|pattern| pattern.matches(&host))
}

/// The routes of a setup file's answer, in order; kinds the relay does not speak are skipped. An empty answer means
/// direct (the PAC format); `None` when the answer names nothing usable.
pub fn parse_answer(answer: &str) -> Option<Vec<Choice>> {
    let mut choices = Vec::new();
    let mut parts = 0;
    for part in answer.split(';').map(str::trim).filter(|part| !part.is_empty()) {
        parts += 1;
        let mut words = part.split_whitespace();
        let (Some(kind), target, None) = (words.next(), words.next(), words.next()) else { continue };
        let kind = kind.to_ascii_uppercase();
        let choice = match (kind.as_str(), target.map(HostPort::parse)) {
            ("DIRECT", None) => Choice::Direct,
            ("PROXY" | "HTTP", Some(Some(at))) => Choice::Http(at),
            ("HTTPS", Some(Some(at))) => Choice::Https(at),
            ("SOCKS" | "SOCKS5", Some(Some(at))) => Choice::Socks5(at),
            _ => continue,
        };
        choices.push(choice);
    }
    if parts == 0 {
        return Some(vec![Choice::Direct]);
    }
    (!choices.is_empty()).then_some(choices)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::list::Kind;

    fn entry(networks: &[&str], on: bool) -> Entry {
        Entry {
            id: String::new(),
            name: "p".into(),
            address: "proxy:80".into(),
            kind: Kind::Http,
            networks: networks.iter().map(|&n| n.to_owned()).collect(),
            direct: Vec::new(),
            user: String::new(),
            on,
            signs_in: Vec::new(),
        }
    }

    #[test]
    fn every_list_and_network_gives_one_proxy_and_the_named_one_wins() {
        let candidates: Vec<Entry> = [&[][..], &["a"], &["b"], &["a", "b"]]
            .into_iter()
            .flat_map(|networks| [entry(networks, true), entry(networks, false)])
            .collect();
        let mut lists = vec![Vec::new()];
        for _ in 0..3 {
            let longer: Vec<Vec<Entry>> = lists
                .iter()
                .flat_map(|list: &Vec<Entry>| {
                    candidates.iter().map(move |entry| list.iter().cloned().chain([entry.clone()]).collect())
                })
                .collect();
            lists.extend(longer);
        }
        for list in &lists {
            for networks in [&[][..], &["a"], &["b"], &["c"], &["c", "a"]] {
                let networks: Vec<String> = networks.iter().map(|&n| n.to_owned()).collect();
                let names = |e: &Entry| e.on && e.networks.iter().any(|n| networks.contains(n));
                let everywhere = |e: &Entry| e.on && e.networks.is_empty();
                let expected = list.iter().position(names).or_else(|| list.iter().position(everywhere));
                assert_eq!(in_use(list, &networks), expected, "{list:?} on {networks:?}");
            }
        }
    }

    #[test]
    fn patterns_pick_what_goes_around() {
        let patterns: Vec<String> =
            ["intranet", "*.office.example", ".lab.example", "10.0.0.0/8", "192.0.2.7", "fd00::/8", "host.example"]
                .map(str::to_owned)
                .to_vec();
        for host in [
            "intranet",
            "INTRANET.",
            "a.office.example",
            "a.b.lab.example",
            "10.200.1.1",
            "192.0.2.7",
            "[fd00::5]",
            "host.example",
            "::ffff:10.0.0.1",
        ] {
            assert!(goes_direct(host, &patterns), "{host}");
        }
        for host in [
            "printer",
            "office.example",
            "lab.example",
            "evil-office.example",
            "a.host.example",
            "11.0.0.1",
            "192.0.2.8",
            "fe80::1",
        ] {
            assert!(!goes_direct(host, &patterns), "{host}");
        }
        for host in ["localhost", "LocalHost.", "api.localhost", "127.0.0.1", "127.9.9.9", "[::1]", "0.0.0.0"] {
            assert!(is_loopback(host), "{host}");
        }
        assert!(!is_loopback("printer"));
        for bad in ["", "a b", "10.0.0.0/33", "host:80", "http://x", "*.", "x/8"] {
            assert_eq!(Pattern::parse(bad), None, "{bad}");
        }
    }

    #[test]
    fn answers_keep_their_order_and_skip_what_is_unknown() {
        let at = |host: &str, port| HostPort { host: host.into(), port };
        assert_eq!(
            parse_answer("PROXY a.example:8080; SOCKS4 b:1; SOCKS c:1080 ;HTTPS [fd00::1]:443; DIRECT;"),
            Some(vec![
                Choice::Http(at("a.example", 8080)),
                Choice::Socks5(at("c", 1080)),
                Choice::Https(at("fd00::1", 443)),
                Choice::Direct,
            ])
        );
        assert_eq!(parse_answer("  "), Some(vec![Choice::Direct]));
        assert_eq!(parse_answer("SOCKS4 b:1"), None);
        assert_eq!(parse_answer("PROXY nowhere"), None);
    }
}
