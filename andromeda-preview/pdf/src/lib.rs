//! Andromeda's PDF engine: it changes files, and poppler draws them (andromeda-preview/helper). Objects come from
//! libqpdf ([`qpdf`]), edits are revisions over them ([`doc`]), and the modules on top make marks, fill forms and
//! write copies.

pub mod akruti;
pub mod blanks;
pub mod cms;
pub mod color;
pub mod copy;
pub mod differ;
mod cut;
pub mod doc;
pub mod edit;
pub mod encoding;
pub mod faces;
pub mod fonts;
pub mod form;
pub mod making;
pub mod format;
pub mod finds;
pub mod flow;
pub mod hide;
pub mod indic;
pub mod legacy;
pub mod links;
pub mod letters;
mod mangal;
pub mod marks;
pub mod near;
pub mod office;
pub mod object;
pub mod outline;
pub mod pages;
pub mod parts;
pub mod photo;
pub mod pictures;
pub mod placed;
pub mod qpdf;
pub mod remarks;
pub mod scan;
pub mod scanned;
mod signs;
pub mod seal;
pub mod spell;
pub mod sized;
pub mod stamp;
mod tables;
mod tags;
pub mod text;

pub use doc::{Doc, Page, Snapshot};
pub use object::{Dict, Id, Obj};
pub use qpdf::Error;
