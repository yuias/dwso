//! The graphical front end. It only draws a [`crate::ui::snapshot::Snapshot`]
//! and sends [`crate::ui::intent::Intent`] values, so a frame never waits for
//! the engine: nothing in this directory awaits, locks or reads files.

pub mod notice;
pub mod view;
