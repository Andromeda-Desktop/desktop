//! The relay's listening socket. systemd's file descriptor store holds it too, so that the port stays bound between a
//! crash and the restart and clients wait in its queue.

use std::io;
use std::net::{Ipv4Addr, SocketAddr, TcpListener};
use std::os::fd::AsFd as _;

use andromeda_rt::logged::Logged as _;
use listenfd::ListenFd;
use sd_notify::NotifyState;

const NAME: &str = "listener";

fn relays(socket: &TcpListener) -> bool {
    matches!(socket.local_addr(), Ok(SocketAddr::V4(at)) if *at.ip() == Ipv4Addr::LOCALHOST)
        && matches!(rustix::net::sockopt::socket_acceptconn(socket), Ok(true))
}

/// The socket that listens on 127.0.0.1 among those systemd passed, if it passed one.
pub fn stored(mut passed: ListenFd) -> Option<TcpListener> {
    for index in 0..passed.len() {
        match passed.take_tcp_listener(index) {
            Ok(Some(socket)) if relays(&socket) => return Some(socket),
            Ok(Some(_)) => log::warn!("a socket that was passed does not listen on 127.0.0.1"),
            found => drop(found.logged("a socket that was passed")),
        }
    }
    None
}

/// Has systemd hold `socket`, in place of what it held. Without systemd nothing happens.
pub fn keep(socket: &TcpListener) -> io::Result<()> {
    sd_notify::notify(&[NotifyState::FdStoreRemove, NotifyState::FdName(NAME)])?;
    sd_notify::notify_with_fds(&[NotifyState::FdStore, NotifyState::FdName(NAME)], &[socket.as_fd()])
}
