//! The graphical front end. It only draws a [`crate::ui::snapshot::Snapshot`]
//! and sends [`crate::ui::intent::Intent`] values, so a frame never waits for
//! the engine: nothing that runs in the event loop awaits, locks or reads
//! files. The exceptions are `run`, which runs before and after the loop,
//! `surface`, which waits for the graphics device, and `fonts` with
//! `font_files`, which read font files at the start, when a font setting
//! changes and when a character first needs a font that is not installed.
//! `font_files` also lists the installed families once, when the settings
//! open. `view_state` reads the state file before the window opens and writes
//! it when the loop ends.

pub mod clipboard;
pub mod close;
pub mod command;
pub mod dialogs;
pub mod drop_target;
pub mod font_files;
pub mod fonts;
pub mod host;
pub mod icons;
pub mod keys;
pub mod notice;
pub mod parts;
pub mod run;
pub mod selection;
pub mod settings;
pub mod style;
pub mod surface;
pub mod title_bar;
pub mod tray;
pub mod view;
pub mod view_state;
