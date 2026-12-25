//! `andromeda-picture-text`: the text in a picture, read offline. One binary is both the D-Bus service and, as
//! `andromeda-picture-text child`, the sandboxed process that holds the models and sees the pixels.

pub mod child;
pub mod detect;
pub mod geom;
pub mod models;
pub mod order;
pub mod picture;
pub mod proto;
pub mod recognize;
pub mod rule;
pub mod script;
pub mod service;
