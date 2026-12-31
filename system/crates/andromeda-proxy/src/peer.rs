//! Who owns the other end of a loopback TCP connection, asked from the kernel by `sock_diag` for the exact pair of
//! ports: one answer for one socket, where `/proc/net/tcp` is a scan of every socket that can miss one as it runs.

use std::io;
use std::net::SocketAddrV4;

use netlink_sys::{Socket, SocketAddr, protocols::NETLINK_SOCK_DIAG};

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

fn request(client: SocketAddrV4, relay: SocketAddrV4) -> [u8; REQUEST] {
    let mut message = [0; REQUEST];
    let mut put = |at: usize, bytes: &[u8]| message[at..at + bytes.len()].copy_from_slice(bytes);
    put(0, &u32::try_from(REQUEST).unwrap_or_default().to_ne_bytes());
    put(4, &SOCK_DIAG_BY_FAMILY.to_ne_bytes());
    put(6, &NLM_F_REQUEST.to_ne_bytes());
    put(HEADER, &[AF_INET, IPPROTO_TCP]);
    put(HEADER + 4, &u32::MAX.to_ne_bytes());
    put(HEADER + 8, &client.port().to_be_bytes());
    put(HEADER + 10, &relay.port().to_be_bytes());
    put(HEADER + 12, &client.ip().octets());
    put(HEADER + 28, &relay.ip().octets());
    // No cookie: any socket with these addresses.
    put(HEADER + 48, &[0xff; 8]);
    message
}

/// The owner named by the kernel's answer about `client`'s socket. A closed socket the kernel still tracks
/// (orphaned, `TIME_WAIT`) reads as root's, so only one a process holds (it has an inode) counts.
fn answer(message: &[u8], client: u16, relay: u16) -> io::Result<Option<u32>> {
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
            let state = message[HEADER + 1];
            let (uid, inode) = (word(HEADER + 64).ok_or_else(invalid)?, word(HEADER + 68).ok_or_else(invalid)?);
            // Without an exact socket the kernel can answer with a listener on the same port.
            let exact = state != TCP_LISTEN && port(4) == client && port(6) == relay;
            Ok((exact && inode != 0).then_some(uid))
        }
        _ => Err(invalid()),
    }
}

/// The uid that owns the socket at `client`, connected to `relay`; `None` when there is no such socket.
pub fn owner(client: std::net::SocketAddr, relay: std::net::SocketAddr) -> io::Result<Option<u32>> {
    let (std::net::SocketAddr::V4(client), std::net::SocketAddr::V4(relay)) = (client, relay) else {
        return Ok(None);
    };
    let socket = Socket::new(NETLINK_SOCK_DIAG)?;
    // The kernel answers inside the send, so this never waits.
    socket.set_non_blocking(true)?;
    socket.send_to(&request(client, relay), &SocketAddr::new(0, 0), 0)?;
    let (message, from) = socket.recv_from_full()?;
    if from.port_number() != 0 {
        return Err(io::Error::new(io::ErrorKind::PermissionDenied, "not the kernel's answer"));
    }
    answer(&message, client.port(), relay.port())
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use std::net::{Shutdown, TcpListener, TcpStream};

    use super::*;

    #[test]
    fn the_kernel_names_the_owner_of_a_live_socket_only() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let relay = listener.local_addr().unwrap();
        let own = rustix::process::getuid().as_raw();
        // A client with an IPv6 socket reaches the IPv4 listener by the mapped address.
        for target in [relay.to_string(), format!("[::ffff:127.0.0.1]:{}", relay.port())] {
            let client = TcpStream::connect(target).unwrap();
            let (_server, peer) = listener.accept().unwrap();
            assert_eq!(owner(peer, relay).unwrap(), Some(own));
            client.shutdown(Shutdown::Write).unwrap();
            assert_eq!(owner(peer, relay).unwrap(), Some(own), "a half closed client still owns its socket");
            drop(client);
            assert_eq!(owner(peer, relay).unwrap(), None, "a closed socket must not read as root's");
        }
    }
}
