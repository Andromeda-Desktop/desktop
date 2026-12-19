pub use andromeda_ptyd_proto::{frame, proto, status};
pub mod chat;
pub mod engine;
pub mod holder;
mod launch;
pub mod marks;
pub mod share;
mod worker;
mod os;

/// ptyd's socket as clients find it (libdesk `socketPath`): $ANDROMEDA_PTYD_SOCKET, else
/// `<user runtime dir>/andromeda/ptyd-1.sock`.
pub fn socket_path() -> Option<std::path::PathBuf> {
    match std::env::var_os("ANDROMEDA_PTYD_SOCKET").filter(|p| !p.is_empty()) {
        Some(path) => Some(path.into()),
        None => os::user_runtime_dir().map(|dir| dir.join("andromeda/ptyd-1.sock")),
    }
}
