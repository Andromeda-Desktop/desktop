//! Whose a loopback TCP socket is, asked from the kernel by `sock_diag` for the exact pair of ports: one answer for
//! one socket, where `/proc/net/tcp` is a scan of every socket that can miss one as it runs.

use std::io;
use std::net::{Ipv4Addr, SocketAddr, SocketAddrV4};

use netlink_sys::{Socket, SocketAddr as Netlink, protocols::NETLINK_SOCK_DIAG};

const SOCK_DIAG_BY_FAMILY: u16 = 20;
const NLM_F_REQUEST: u16 = 1;
const NLMSG_ERROR: u16 = 2;
const AF_INET: u8 = 2;
const IPPROTO_TCP: u8 = 6;
const TCP_LISTEN: u8 = 10;
const ENOENT: i32 = 2;
/// `nlmsghdr`, then `inet_diag_req_v2` or `inet_diag_msg`.
const HEADER: usize = 16;
const REQUEST: usize = HEADER + 56;
const ANSWER: usize = HEADER + 72;

struct Found {
    uid: u32,
    /// 0: no process holds the socket.
    inode: u32,
}

fn request(local: SocketAddrV4, remote: SocketAddrV4) -> [u8; REQUEST] {
    let mut message = [0; REQUEST];
    let mut put = |at: usize, bytes: &[u8]| message[at..at + bytes.len()].copy_from_slice(bytes);
    put(0, &u32::try_from(REQUEST).unwrap_or_default().to_ne_bytes());
    put(4, &SOCK_DIAG_BY_FAMILY.to_ne_bytes());
    put(6, &NLM_F_REQUEST.to_ne_bytes());
    put(HEADER, &[AF_INET, IPPROTO_TCP]);
    put(HEADER + 4, &u32::MAX.to_ne_bytes());
    put(HEADER + 8, &local.port().to_be_bytes());
    put(HEADER + 10, &remote.port().to_be_bytes());
    put(HEADER + 12, &local.ip().octets());
    put(HEADER + 28, &remote.ip().octets());
    // No cookie: any socket with these addresses.
    put(HEADER + 48, &[0xff; 8]);
    message
}

/// The socket of the kernel's answer, when it is the one asked for: a listener on `local`, or the socket at `local`
/// connected to `remote`. Without an exact socket the kernel can answer with a listener on the same port.
fn answer(message: &[u8], local: u16, remote: u16, listening: bool) -> io::Result<Option<Found>> {
    let word = |at: usize| message.get(at..at + 4).and_then(|b| b.try_into().ok()).map(u32::from_ne_bytes);
    let kind = message.get(4..6).and_then(|b| b.try_into().ok()).map(u16::from_ne_bytes);
    let invalid = || io::Error::new(io::ErrorKind::InvalidData, "a short sock_diag answer");
    match kind {
        Some(NLMSG_ERROR) => {
            let code = word(HEADER).ok_or_else(invalid)?.cast_signed();
            if code == -ENOENT { Ok(None) } else { Err(io::Error::from_raw_os_error(-code)) }
        }
        Some(SOCK_DIAG_BY_FAMILY) if message.len() >= ANSWER => {
            let port = |at: usize| u16::from_be_bytes([message[HEADER + at], message[HEADER + at + 1]]);
            let exact = (message[HEADER + 1] == TCP_LISTEN) == listening && port(4) == local && port(6) == remote;
            let uid = word(HEADER + 64).ok_or_else(invalid)?;
            let inode = word(HEADER + 68).ok_or_else(invalid)?;
            Ok(exact.then_some(Found { uid, inode }))
        }
        _ => Err(invalid()),
    }
}

fn ask(local: SocketAddrV4, remote: SocketAddrV4, listening: bool) -> io::Result<Option<Found>> {
    let socket = Socket::new(NETLINK_SOCK_DIAG)?;
    // The kernel answers inside the send, so this never waits.
    socket.set_non_blocking(true)?;
    socket.send_to(&request(local, remote), &Netlink::new(0, 0), 0)?;
    let (message, from) = socket.recv_from_full()?;
    if from.port_number() != 0 {
        return Err(io::Error::new(io::ErrorKind::PermissionDenied, "not the kernel's answer"));
    }
    answer(&message, local.port(), remote.port(), listening)
}

/// The uid that owns the socket at `client`, connected to `server`; `None` when no process holds such a socket. A
/// closed one that the kernel still tracks (orphaned, `TIME_WAIT`) reads as root's.
pub fn owner(client: SocketAddr, server: SocketAddr) -> io::Result<Option<u32>> {
    let (SocketAddr::V4(client), SocketAddr::V4(server)) = (client, server) else {
        return Ok(None);
    };
    Ok(ask(client, server, false)?.filter(|found| found.inode != 0).map(|found| found.uid))
}

/// The uid of the socket at `server` that took the connection from `client`; `None` while the kernel names no owner.
/// One that is not accepted yet has no inode: it reads as the listener's uid on a current kernel, and else as root's,
/// which is not told apart from a closed one.
pub fn other_end(server: SocketAddr, client: SocketAddr) -> io::Result<Option<u32>> {
    let (SocketAddr::V4(server), SocketAddr::V4(client)) = (server, client) else {
        return Ok(None);
    };
    Ok(ask(server, client, false)?.filter(|found| found.inode != 0 || found.uid != 0).map(|found| found.uid))
}

/// The uid that listens at `address`; `None` when nothing does.
pub fn listener(address: SocketAddrV4) -> io::Result<Option<u32>> {
    Ok(ask(address, SocketAddrV4::new(Ipv4Addr::UNSPECIFIED, 0), true)?.map(|found| found.uid))
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::net::{Shutdown, TcpListener, TcpStream};
    use std::time::{Duration, Instant};

    use super::*;

    /// What `read` says once `own` no longer holds the socket. A child that another test starts has a copy of every
    /// socket until its exec, so a close is not at once.
    fn closed(own: u32, read: impl Fn() -> Option<u32>) -> Option<u32> {
        let started = Instant::now();
        loop {
            let owner = read();
            if owner != Some(own) || started.elapsed() > Duration::from_secs(10) {
                return owner;
            }
            std::thread::yield_now();
        }
    }

    #[test]
    fn the_kernel_names_the_owner_of_a_live_socket_only() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let server = listener.local_addr().unwrap();
        let own = nix::unistd::getuid().as_raw();
        // A client with an IPv6 socket reaches the IPv4 listener by the mapped address.
        for target in [server.to_string(), format!("[::ffff:127.0.0.1]:{}", server.port())] {
            let client = TcpStream::connect(target).unwrap();
            let (_accepted, peer) = listener.accept().unwrap();
            assert_eq!(owner(peer, server).unwrap(), Some(own));
            client.shutdown(Shutdown::Write).unwrap();
            assert_eq!(owner(peer, server).unwrap(), Some(own), "a half closed client still owns its socket");
            drop(client);
            let left = closed(own, || owner(peer, server).unwrap());
            assert_eq!(left, None, "a closed socket must not read as root's");
        }
    }

    #[test]
    fn the_kernel_names_who_listens_and_who_takes_a_connection() {
        let listening = TcpListener::bind("127.0.0.1:0").unwrap();
        let SocketAddr::V4(server) = listening.local_addr().unwrap() else { panic!("not IPv4") };
        let own = nix::unistd::getuid().as_raw();
        assert_eq!(listener(server).unwrap(), Some(own));
        let client = TcpStream::connect(server).unwrap();
        let from = client.local_addr().unwrap();
        let accepted = listening.accept().unwrap();
        assert_eq!(other_end(server.into(), from).unwrap(), Some(own));
        drop(listening);
        assert_eq!(closed(own, || listener(server).unwrap()), None, "a connection is no listener");
        drop((client, accepted));
    }
}
