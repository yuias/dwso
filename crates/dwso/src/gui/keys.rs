//! The keys of the window. One table maps a key to a command; the menus print
//! their key labels from it, and the list of shortcuts is built from it, so a
//! key cannot be bound in one place and shown differently in another. Pure: no
//! window is needed to look a key up.

use crate::gui::command::UiCommand;
use egui::{Event, Key, Modifiers};

/// A key and the modifiers that must be held, exactly, for a command.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Shortcut {
    pub key: Key,
    pub ctrl: bool,
    pub alt: bool,
    pub shift: bool,
    pub command: UiCommand,
}

const fn plain(key: Key, command: UiCommand) -> Shortcut {
    Shortcut {
        key,
        ctrl: false,
        alt: false,
        shift: false,
        command,
    }
}

const fn ctrl(key: Key, command: UiCommand) -> Shortcut {
    Shortcut {
        ctrl: true,
        ..plain(key, command)
    }
}

const fn alt(key: Key, command: UiCommand) -> Shortcut {
    Shortcut {
        alt: true,
        ..plain(key, command)
    }
}

/// Every key that runs a command. The list of shortcuts has its own order and
/// adds the movement keys (`dialogs::info`). Escape is Clear selection here; a
/// dialog or a menu takes it first.
pub const SHORTCUTS: [Shortcut; 14] = [
    ctrl(Key::N, UiCommand::AddDialog),
    ctrl(Key::V, UiCommand::Paste),
    ctrl(Key::Comma, UiCommand::OpenSettings),
    ctrl(Key::Q, UiCommand::Quit),
    ctrl(Key::Z, UiCommand::Undo),
    plain(Key::F2, UiCommand::Edit),
    ctrl(Key::C, UiCommand::CopyUrl),
    plain(Key::Delete, UiCommand::Delete),
    alt(Key::ArrowUp, UiCommand::MoveUp),
    alt(Key::ArrowDown, UiCommand::MoveDown),
    ctrl(Key::A, UiCommand::SelectAll),
    plain(Key::Escape, UiCommand::ClearSelection),
    plain(Key::Space, UiCommand::Toggle),
    plain(Key::F1, UiCommand::Shortcuts),
];

/// The key that opens the first menu, beside a tap on Alt.
pub const MENU_KEY: Key = Key::F10;

fn modifiers_match(shortcut: &Shortcut, modifiers: Modifiers) -> bool {
    // `command` is Ctrl on Windows; an event built by hand may set either.
    (modifiers.ctrl || modifiers.command) == shortcut.ctrl
        && modifiers.alt == shortcut.alt
        && modifiers.shift == shortcut.shift
}

/// The command that `key` with exactly these modifiers runs.
pub fn command_for(key: Key, modifiers: Modifiers) -> Option<UiCommand> {
    SHORTCUTS
        .iter()
        .find(|shortcut| shortcut.key == key && modifiers_match(shortcut, modifiers))
        .map(|shortcut| shortcut.command)
}

/// The shortcut of a command, if it has one.
pub fn shortcut_of(command: UiCommand) -> Option<&'static Shortcut> {
    SHORTCUTS
        .iter()
        .find(|shortcut| shortcut.command == command)
}

impl Shortcut {
    /// The label of the key as a menu prints it, such as `Ctrl+N`.
    pub fn label(&self) -> String {
        let key = match self.key {
            Key::Comma => ",",
            Key::Escape => "Esc",
            Key::ArrowUp => "Up",
            Key::ArrowDown => "Down",
            other => other.name(),
        };
        let mut label = String::new();
        for (held, name) in [
            (self.ctrl, "Ctrl+"),
            (self.alt, "Alt+"),
            (self.shift, "Shift+"),
        ] {
            if held {
                label.push_str(name);
            }
        }
        label + key
    }
}

/// A key that moves within the window and is no command.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Nav {
    Up,
    Down,
    Home,
    End,
    PageUp,
    PageDown,
    NextZone,
    PreviousZone,
}

/// The movement of a key, and whether Shift is held, which extends a range.
/// A key with Ctrl or Alt is none of these.
pub fn nav_for(key: Key, modifiers: Modifiers) -> Option<(Nav, bool)> {
    if modifiers.ctrl || modifiers.command || modifiers.alt {
        return None;
    }
    let nav = match key {
        Key::ArrowUp => Nav::Up,
        Key::ArrowDown => Nav::Down,
        Key::Home => Nav::Home,
        Key::End => Nav::End,
        Key::PageUp => Nav::PageUp,
        Key::PageDown => Nav::PageDown,
        Key::Tab if modifiers.shift => return Some((Nav::PreviousZone, false)),
        Key::Tab => Nav::NextZone,
        _ => return None,
    };
    Some((nav, modifiers.shift))
}

/// Notices a tap on Alt: the key goes down and comes up with nothing pressed
/// in between, as Windows opens the menu bar.
#[derive(Debug, Default)]
pub struct AltTap {
    down: bool,
    alone: bool,
}

impl AltTap {
    /// Reads the events of one frame in their order; true if a tap ended.
    pub fn feed(&mut self, events: &[Event]) -> bool {
        let mut tapped = false;
        for event in events {
            match event {
                Event::ModifiersChanged(modifiers) => {
                    if modifiers.alt && !self.down {
                        self.down = true;
                        self.alone = true;
                    } else if !modifiers.alt && self.down {
                        self.down = false;
                        tapped |= std::mem::take(&mut self.alone);
                    }
                }
                Event::Key { pressed: true, .. } | Event::PointerButton { pressed: true, .. } => {
                    self.alone = false;
                }
                _ => {}
            }
        }
        tapped
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;

    fn held(shortcut: &Shortcut) -> Modifiers {
        Modifiers {
            ctrl: shortcut.ctrl,
            command: shortcut.ctrl,
            alt: shortcut.alt,
            shift: shortcut.shift,
            ..Modifiers::NONE
        }
    }

    #[test]
    fn every_key_of_the_table_runs_its_command_and_none_is_bound_twice() {
        let mut seen = HashSet::new();
        let mut commands = HashSet::new();
        for shortcut in &SHORTCUTS {
            assert_eq!(
                command_for(shortcut.key, held(shortcut)),
                Some(shortcut.command),
                "{shortcut:?}"
            );
            assert!(
                seen.insert((shortcut.key, shortcut.ctrl, shortcut.alt, shortcut.shift)),
                "{shortcut:?} is bound twice"
            );
            assert!(
                commands.insert(shortcut.command),
                "{:?} has two keys",
                shortcut.command
            );
            // A movement key is no command and a command key is no movement.
            assert!(
                nav_for(shortcut.key, held(shortcut)).is_none(),
                "{shortcut:?}"
            );
            assert_eq!(shortcut_of(shortcut.command), Some(shortcut));
        }
        // The same key with other modifiers is another key.
        assert_eq!(command_for(Key::N, Modifiers::NONE), None);
        assert_eq!(command_for(Key::Delete, Modifiers::SHIFT), None);
        assert_eq!(MENU_KEY, Key::F10);
        assert!(command_for(MENU_KEY, Modifiers::NONE).is_none());
    }

    #[test]
    fn the_labels_are_the_ones_of_the_mock() {
        let label = |command| shortcut_of(command).map(Shortcut::label);
        assert_eq!(label(UiCommand::AddDialog).as_deref(), Some("Ctrl+N"));
        assert_eq!(label(UiCommand::OpenSettings).as_deref(), Some("Ctrl+,"));
        assert_eq!(label(UiCommand::MoveDown).as_deref(), Some("Alt+Down"));
        assert_eq!(label(UiCommand::ClearSelection).as_deref(), Some("Esc"));
        assert_eq!(label(UiCommand::Delete).as_deref(), Some("Delete"));
        assert_eq!(label(UiCommand::Toggle).as_deref(), Some("Space"));
        assert_eq!(label(UiCommand::StartFolder), None);
    }

    #[test]
    fn a_tap_on_alt_is_one_that_nothing_interrupts() {
        let alt = |on| {
            Event::ModifiersChanged(Modifiers {
                alt: on,
                ..Modifiers::NONE
            })
        };
        let key = Event::Key {
            key: Key::ArrowUp,
            physical_key: None,
            pressed: true,
            repeat: false,
            modifiers: Modifiers::ALT,
        };
        let mut tap = AltTap::default();
        assert!(!tap.feed(&[alt(true)]));
        assert!(tap.feed(&[alt(false)]));
        // Alt+Up is a command; its release is no tap.
        assert!(!tap.feed(&[alt(true), key.clone(), alt(false)]));
        // Both edges in one frame.
        assert!(tap.feed(&[alt(true), alt(false)]));
    }
}
