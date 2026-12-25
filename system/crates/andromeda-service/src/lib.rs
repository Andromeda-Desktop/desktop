//! What the D-Bus services that run their models in a sandboxed child share: who may call, the child's process and
//! the frames over its pipes, the models with their downloads, and how a child runs one.

pub mod caller;
pub mod child;
pub mod frame;
pub mod rten;
pub mod store;
