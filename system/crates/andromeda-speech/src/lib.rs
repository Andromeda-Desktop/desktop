//! `andromeda-speech`: reads text aloud and hears speech, offline. One binary is both the D-Bus service and, as
//! `andromeda-speech child`, the sandboxed process that runs a model for it.

pub mod child;
pub mod models;
pub mod proto;
pub mod service;
pub mod text;
