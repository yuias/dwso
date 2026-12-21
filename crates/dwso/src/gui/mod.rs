//! The graphical front end. It only draws a [`crate::ui::snapshot::Snapshot`]
//! and sends [`crate::ui::intent::Intent`] values, so a frame never waits for
//! the engine: nothing that runs in the event loop awaits, locks or reads
//! files. The exceptions are `run`, which runs before and after the loop, and
//! `surface`, which waits for the graphics device.

pub mod drop_target;
pub mod font_files;
pub mod host;
pub mod icons;
pub mod notice;
pub mod run;
pub mod style;
pub mod surface;
pub mod view;
