//! Keyboard shortcut customization.
//!
//! The `[keybindings]` table of `config.toml` maps an action name to an array
//! of key strings (`move_down = ["j", "Down"]`); [`KeybindingResolver`] turns
//! that table into a lookup from (context, key press) to action.

use crossterm::event::{KeyCode, KeyModifiers};
use std::collections::{BTreeMap, HashMap};

/// Actions that can be bound to keyboard shortcuts.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum KeyAction {
    // Navigation
    MoveUp,
    MoveDown,
    MoveToTop,
    MoveToBottom,
    PageUp,
    PageDown,
    FocusNextPane,
    FocusPrevPane,
    FocusLeft,
    FocusRight,

    // Selection
    SelectItem,
    ToggleSelection,
    SelectAll,
    DeselectAll,

    // Actions
    AddDownload,
    DeleteDownload,
    ToggleDownload,
    RetryDownload,
    ResumeAll,
    PauseAll,
    OpenContextMenu,
    EditItem,

    // View
    ToggleDetails,
    CycleDetailsPosition,
    OpenSearch,
    OpenHelp,
    OpenSettings,
    SwitchFolder,

    // System
    Quit,
    Undo,

    // Cross-context
    Back,
    ConfirmYes,
    ConfirmNo,
    ReloadConfig,
}

impl KeyAction {
    /// Every action, in documentation order.
    pub const ALL: [KeyAction; 34] = [
        KeyAction::MoveUp,
        KeyAction::MoveDown,
        KeyAction::MoveToTop,
        KeyAction::MoveToBottom,
        KeyAction::PageUp,
        KeyAction::PageDown,
        KeyAction::FocusNextPane,
        KeyAction::FocusPrevPane,
        KeyAction::FocusLeft,
        KeyAction::FocusRight,
        KeyAction::SelectItem,
        KeyAction::ToggleSelection,
        KeyAction::SelectAll,
        KeyAction::DeselectAll,
        KeyAction::AddDownload,
        KeyAction::DeleteDownload,
        KeyAction::ToggleDownload,
        KeyAction::RetryDownload,
        KeyAction::ResumeAll,
        KeyAction::PauseAll,
        KeyAction::OpenContextMenu,
        KeyAction::EditItem,
        KeyAction::ToggleDetails,
        KeyAction::CycleDetailsPosition,
        KeyAction::OpenSearch,
        KeyAction::OpenHelp,
        KeyAction::OpenSettings,
        KeyAction::SwitchFolder,
        KeyAction::Quit,
        KeyAction::Undo,
        KeyAction::Back,
        KeyAction::ConfirmYes,
        KeyAction::ConfirmNo,
        KeyAction::ReloadConfig,
    ];

    /// The action's name in the `[keybindings]` table. Existing configurations
    /// match on it, so never rename or remove one.
    pub fn name(self) -> &'static str {
        match self {
            KeyAction::MoveUp => "move_up",
            KeyAction::MoveDown => "move_down",
            KeyAction::MoveToTop => "move_to_top",
            KeyAction::MoveToBottom => "move_to_bottom",
            KeyAction::PageUp => "page_up",
            KeyAction::PageDown => "page_down",
            KeyAction::FocusNextPane => "focus_next_pane",
            KeyAction::FocusPrevPane => "focus_prev_pane",
            KeyAction::FocusLeft => "focus_left",
            KeyAction::FocusRight => "focus_right",
            KeyAction::SelectItem => "select_item",
            KeyAction::ToggleSelection => "toggle_selection",
            KeyAction::SelectAll => "select_all",
            KeyAction::DeselectAll => "deselect_all",
            KeyAction::AddDownload => "add_download",
            KeyAction::DeleteDownload => "delete_download",
            KeyAction::ToggleDownload => "toggle_download",
            KeyAction::RetryDownload => "retry_download",
            KeyAction::ResumeAll => "resume_all",
            KeyAction::PauseAll => "pause_all",
            KeyAction::OpenContextMenu => "open_context_menu",
            KeyAction::EditItem => "edit_item",
            KeyAction::ToggleDetails => "toggle_details",
            KeyAction::CycleDetailsPosition => "cycle_details_position",
            KeyAction::OpenSearch => "open_search",
            KeyAction::OpenHelp => "open_help",
            KeyAction::OpenSettings => "open_settings",
            KeyAction::SwitchFolder => "switch_folder",
            KeyAction::Quit => "quit",
            KeyAction::Undo => "undo",
            KeyAction::Back => "back",
            KeyAction::ConfirmYes => "confirm_yes",
            KeyAction::ConfirmNo => "confirm_no",
            KeyAction::ReloadConfig => "reload_config",
        }
    }

    /// The action named `name` in the `[keybindings]` table (exact match).
    pub fn from_name(name: &str) -> Option<KeyAction> {
        KeyAction::ALL.into_iter().find(|a| a.name() == name)
    }

    /// Default key strings, as they are written in `config.toml`.
    pub fn default_keys(self) -> &'static [&'static str] {
        match self {
            KeyAction::MoveUp => &["k", "Up"],
            KeyAction::MoveDown => &["j", "Down"],
            KeyAction::MoveToTop => &["g", "Home"],
            KeyAction::MoveToBottom => &["G", "End"],
            KeyAction::PageUp => &["Ctrl+u"],
            KeyAction::PageDown => &["Ctrl+d"],
            KeyAction::FocusNextPane => &["Tab"],
            KeyAction::FocusPrevPane => &["BackTab"],
            KeyAction::FocusLeft => &["h", "Left"],
            KeyAction::FocusRight => &["l", "Right"],
            KeyAction::SelectItem => &["Enter"],
            KeyAction::ToggleSelection => &["Space"],
            KeyAction::SelectAll => &["V"],
            KeyAction::DeselectAll => &["Escape"],
            KeyAction::AddDownload => &["a"],
            KeyAction::DeleteDownload => &["d"],
            KeyAction::ToggleDownload => &["s"],
            KeyAction::RetryDownload => &["r"],
            KeyAction::ResumeAll => &["S"],
            KeyAction::PauseAll => &["P"],
            KeyAction::OpenContextMenu => &["m"],
            KeyAction::EditItem => &["e"],
            KeyAction::ToggleDetails => &["i"],
            KeyAction::CycleDetailsPosition => &["D"],
            KeyAction::OpenSearch => &["/"],
            KeyAction::OpenHelp => &["?"],
            KeyAction::OpenSettings => &["x"],
            KeyAction::SwitchFolder => &["F"],
            KeyAction::Quit => &["q", "Ctrl+c"],
            KeyAction::Undo => &["Ctrl+z"],
            KeyAction::Back => &["Escape", "q"],
            KeyAction::ConfirmYes => &["y"],
            KeyAction::ConfirmNo => &["n"],
            KeyAction::ReloadConfig => &["R"],
        }
    }

    /// Contexts in which this action is resolved by [`KeybindingResolver::resolve_in`].
    ///
    /// Exhaustive on purpose: adding a variant forces a decision about where it applies
    /// rather than silently falling into a wildcard arm.
    pub fn contexts(self) -> &'static [KeyContext] {
        use KeyContext::*;
        match self {
            KeyAction::MoveUp | KeyAction::MoveDown => &[Normal, Settings, Menu, Dialog, Help],
            KeyAction::MoveToTop
            | KeyAction::MoveToBottom
            | KeyAction::PageUp
            | KeyAction::PageDown => &[Normal, Settings, Dialog, Help],
            KeyAction::FocusNextPane
            | KeyAction::FocusPrevPane
            | KeyAction::FocusLeft
            | KeyAction::FocusRight => &[Normal, Settings],
            KeyAction::SelectItem => &[Normal, Settings, Menu, Dialog],
            KeyAction::ToggleSelection => &[Normal, Settings],
            KeyAction::AddDownload => &[Normal, Settings],
            KeyAction::DeleteDownload => &[Normal, Settings, Menu],
            KeyAction::ToggleDownload | KeyAction::RetryDownload | KeyAction::EditItem => {
                &[Normal, Menu]
            }
            KeyAction::OpenHelp => &[Normal, Help],
            KeyAction::OpenSettings => &[Normal, Settings],
            KeyAction::Back => &[Settings, Menu, Dialog, Help],
            KeyAction::ConfirmYes | KeyAction::ConfirmNo => &[Dialog],
            KeyAction::ReloadConfig => &[Settings],
            KeyAction::SelectAll
            | KeyAction::DeselectAll
            | KeyAction::ResumeAll
            | KeyAction::PauseAll
            | KeyAction::OpenContextMenu
            | KeyAction::ToggleDetails
            | KeyAction::CycleDetailsPosition
            | KeyAction::OpenSearch
            | KeyAction::SwitchFolder
            | KeyAction::Quit
            | KeyAction::Undo => &[Normal],
        }
    }
}

/// Screen or overlay a key press is resolved against. Each non-text-input mode picks the
/// context matching its role so one physical key can mean different things (or nothing) in
/// different places without the actions themselves being context-specific.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum KeyContext {
    /// Three-pane main screen.
    Normal,
    /// Settings tabs and the folder editor (non-text state).
    Settings,
    /// ContextMenu, FolderContextMenu.
    Menu,
    /// ChangeFolder, SwitchFolder, ConfirmDelete, DownloadPreview.
    Dialog,
    /// Help screen.
    Help,
}

impl KeyContext {
    pub const ALL: [KeyContext; 5] = [
        KeyContext::Normal,
        KeyContext::Settings,
        KeyContext::Menu,
        KeyContext::Dialog,
        KeyContext::Help,
    ];
}

/// Parsed key combination
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub struct KeyCombo {
    pub code: KeyCode,
    pub modifiers: KeyModifiers,
}

impl KeyCombo {
    pub fn new(code: KeyCode, modifiers: KeyModifiers) -> Self {
        Self { code, modifiers }
    }

    /// Parse a key string like "Ctrl+j", "Shift+Enter", "Space", "a".
    ///
    /// Modifiers (`Ctrl` or `Control`, `Alt`, `Shift`) come first, joined with
    /// `+`, and may be combined (`Ctrl+Alt+x`). Modifiers and named keys are
    /// case-insensitive; a single character keeps its case.
    pub fn parse(s: &str) -> Option<KeyCombo> {
        let s = s.trim();
        let mut modifiers = KeyModifiers::empty();
        let mut key_part = s;

        let parts: Vec<&str> = s.split('+').collect();
        if parts.len() > 1 {
            for part in &parts[..parts.len() - 1] {
                match part.to_lowercase().as_str() {
                    "ctrl" | "control" => modifiers |= KeyModifiers::CONTROL,
                    "alt" => modifiers |= KeyModifiers::ALT,
                    "shift" => modifiers |= KeyModifiers::SHIFT,
                    _ => return None,
                }
            }
            key_part = parts.last()?;
        }

        let code = parse_key_code(key_part)?;

        // Same canonical form as normalize_key_event, limited to Tab so that
        // other shifted keys (e.g. "Shift+A") keep their parsing.
        let (code, modifiers) = match code {
            KeyCode::Tab if modifiers.contains(KeyModifiers::SHIFT) => {
                (KeyCode::BackTab, modifiers - KeyModifiers::SHIFT)
            }
            KeyCode::BackTab => (code, modifiers - KeyModifiers::SHIFT),
            _ => (code, modifiers),
        };

        Some(KeyCombo::new(code, modifiers))
    }
}

/// Parse a key code string
fn parse_key_code(s: &str) -> Option<KeyCode> {
    let s = s.trim();

    let named = match s.to_lowercase().as_str() {
        "enter" | "return" => Some(KeyCode::Enter),
        "space" => Some(KeyCode::Char(' ')),
        "tab" => Some(KeyCode::Tab),
        "backtab" => Some(KeyCode::BackTab),
        "backspace" => Some(KeyCode::Backspace),
        "esc" | "escape" => Some(KeyCode::Esc),
        "up" => Some(KeyCode::Up),
        "down" => Some(KeyCode::Down),
        "left" => Some(KeyCode::Left),
        "right" => Some(KeyCode::Right),
        "home" => Some(KeyCode::Home),
        "end" => Some(KeyCode::End),
        "pageup" => Some(KeyCode::PageUp),
        "pagedown" => Some(KeyCode::PageDown),
        "delete" | "del" => Some(KeyCode::Delete),
        "insert" | "ins" => Some(KeyCode::Insert),
        "f1" => Some(KeyCode::F(1)),
        "f2" => Some(KeyCode::F(2)),
        "f3" => Some(KeyCode::F(3)),
        "f4" => Some(KeyCode::F(4)),
        "f5" => Some(KeyCode::F(5)),
        "f6" => Some(KeyCode::F(6)),
        "f7" => Some(KeyCode::F(7)),
        "f8" => Some(KeyCode::F(8)),
        "f9" => Some(KeyCode::F(9)),
        "f10" => Some(KeyCode::F(10)),
        "f11" => Some(KeyCode::F(11)),
        "f12" => Some(KeyCode::F(12)),
        _ => None,
    };
    if named.is_some() {
        return named;
    }

    let mut chars = s.chars();
    let first = chars.next()?;
    chars.next().is_none().then_some(KeyCode::Char(first))
}

/// Runtime keybinding resolver
#[derive(Debug, Clone)]
pub struct KeybindingResolver {
    /// Maps (context, key combination) to the action resolved in that context.
    action_map: HashMap<(KeyContext, KeyCombo), KeyAction>,
    /// Configured key strings per action, kept verbatim (not reverse-formatted from
    /// `KeyCombo`) for display in help text and status-bar hints.
    display: HashMap<KeyAction, Vec<String>>,
}

impl KeybindingResolver {
    /// Create a resolver from the `[keybindings]` table of the configuration.
    ///
    /// The table may be empty or partial: an action it omits keeps its default
    /// keys, so every action stays bound unless the user unbinds it. A listed
    /// action replaces all of its default keys (they are not merged), and an
    /// empty array unbinds it. A name that is not an action is logged and
    /// ignored, so a configuration written for another version still loads.
    ///
    /// When two actions claim the same key in the same context, the action whose
    /// name sorts first (compared as `MoveDown`-style names) keeps it and a
    /// warning is logged.
    pub fn from_config(overrides: &BTreeMap<String, Vec<String>>) -> Self {
        let (resolver, warnings) = Self::build(overrides);
        for warning in &warnings {
            tracing::warn!("{warning}");
        }
        resolver
    }

    /// Builds the resolver and returns the warnings instead of logging them, so
    /// tests can assert on them without a tracing subscriber.
    fn build(overrides: &BTreeMap<String, Vec<String>>) -> (Self, Vec<String>) {
        let mut warnings = Vec::new();
        let mut merged: HashMap<KeyAction, Vec<String>> = KeyAction::ALL
            .into_iter()
            .map(|a| {
                (
                    a,
                    a.default_keys().iter().map(|k| (*k).to_string()).collect(),
                )
            })
            .collect();
        for (name, keys) in overrides {
            match KeyAction::from_name(name) {
                Some(action) => {
                    merged.insert(action, keys.clone());
                }
                None => warnings.push(format!("Ignoring unknown keybinding action '{name}'")),
            }
        }

        // A stable order (by the Debug name, which is the `MoveDown`-style name) makes
        // the winner of a conflict the same on every run instead of depending on
        // HashMap iteration order.
        let mut ordered = KeyAction::ALL;
        ordered.sort_by_key(|a| format!("{a:?}"));

        let mut action_map: HashMap<(KeyContext, KeyCombo), KeyAction> = HashMap::new();
        let mut display: HashMap<KeyAction, Vec<String>> = HashMap::new();

        for action in ordered {
            let keys = merged.remove(&action).unwrap_or_default();
            for key_str in &keys {
                let Some(combo) = KeyCombo::parse(key_str) else {
                    warnings.push(format!(
                        "Ignoring invalid key '{key_str}' for keybinding action '{}'",
                        action.name()
                    ));
                    continue;
                };
                for &ctx in action.contexts() {
                    if let Some(existing) = action_map.get(&(ctx, combo.clone())) {
                        if *existing != action {
                            warnings.push(format!(
                                "Keybinding conflict in {ctx:?} context: '{key_str}' is bound to both {existing:?} and {action:?}; keeping {existing:?}"
                            ));
                        }
                        continue; // first (stable) binding wins
                    }
                    action_map.insert((ctx, combo.clone()), action);
                }
            }
            display.insert(action, keys);
        }

        (
            Self {
                action_map,
                display,
            },
            warnings,
        )
    }

    /// Resolve a key event to an action in the `Normal` context.
    pub fn resolve(&self, code: KeyCode, modifiers: KeyModifiers) -> Option<KeyAction> {
        self.resolve_in(KeyContext::Normal, code, modifiers)
    }

    /// Resolve a key event to an action within a specific context.
    ///
    /// In every context except `Normal`, a plain Esc that nothing is bound to
    /// acts as `Back`, so a configuration cannot lock the user inside a dialog,
    /// menu, settings screen, or help overlay.
    pub fn resolve_in(
        &self,
        ctx: KeyContext,
        code: KeyCode,
        modifiers: KeyModifiers,
    ) -> Option<KeyAction> {
        let (code, modifiers) = normalize_key_event(code, modifiers);

        let combo = KeyCombo::new(code, modifiers);
        let resolved = self.action_map.get(&(ctx, combo)).copied();
        if resolved.is_none()
            && ctx != KeyContext::Normal
            && code == KeyCode::Esc
            && modifiers.is_empty()
        {
            return Some(KeyAction::Back);
        }
        resolved
    }

    /// Configured key strings for an action, e.g. `["j", "Down"]`. Empty if unbound.
    pub fn keys_for(&self, action: KeyAction) -> &[String] {
        self.display.get(&action).map(Vec::as_slice).unwrap_or(&[])
    }

    /// Short, human-friendly form of the first configured key for `action`,
    /// for on-screen hints (status bar, menus, dialogs, help). `"-"` if the
    /// action is unbound, so a remap-to-nothing shows a placeholder rather
    /// than a stale literal.
    pub fn display_key(&self, action: KeyAction) -> String {
        self.keys_for(action)
            .first()
            .map(|k| format_key_for_display(k))
            .unwrap_or_else(|| "-".to_string())
    }
}

/// Short, human-friendly form of a configured key string, for on-screen
/// display only (help screen, status-bar and dialog hints). The resolver's
/// own key strings stay unabbreviated since they double as the parseable
/// config format; do not use this for parsing.
pub fn format_key_for_display(key: &str) -> String {
    match key {
        "Escape" => "Esc".to_string(),
        "BackTab" => "Shift+Tab".to_string(),
        other => other.to_string(),
    }
}

/// Strip SHIFT where the key code already encodes it. Terminals disagree on
/// whether SHIFT is reported for shifted characters ('?', '!', 'A'-'Z'), and
/// crossterm reports Shift+Tab as BackTab *with* SHIFT.
fn normalize_key_event(code: KeyCode, modifiers: KeyModifiers) -> (KeyCode, KeyModifiers) {
    match code {
        KeyCode::Char(c) if !c.is_ascii_lowercase() => (code, modifiers - KeyModifiers::SHIFT),
        KeyCode::BackTab => (code, modifiers - KeyModifiers::SHIFT),
        KeyCode::Tab if modifiers.contains(KeyModifiers::SHIFT) => {
            (KeyCode::BackTab, modifiers - KeyModifiers::SHIFT)
        }
        _ => (code, modifiers),
    }
}

impl Default for KeybindingResolver {
    fn default() -> Self {
        Self::from_config(&BTreeMap::new())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    use KeyAction::*;
    use KeyContext::*;

    /// Builds a resolver and returns the warnings it would log.
    fn build(config: &BTreeMap<String, Vec<String>>) -> (KeybindingResolver, String) {
        let (resolver, warnings) = KeybindingResolver::build(config);
        (
            resolver,
            warnings.join(
                "
",
            ),
        )
    }

    fn overrides(entries: &[(&str, &[&str])]) -> BTreeMap<String, Vec<String>> {
        entries
            .iter()
            .map(|(name, keys)| {
                (
                    (*name).to_string(),
                    keys.iter().map(|k| (*k).to_string()).collect(),
                )
            })
            .collect()
    }

    fn press(code: KeyCode) -> (KeyCode, KeyModifiers) {
        (code, KeyModifiers::empty())
    }

    fn resolve(
        r: &KeybindingResolver,
        ctx: KeyContext,
        (code, mods): (KeyCode, KeyModifiers),
    ) -> Option<KeyAction> {
        r.resolve_in(ctx, code, mods)
    }

    /// The default bindings table of the keybindings documentation: action,
    /// config name, default keys, contexts. Encoded here so the code and the
    /// documentation cannot drift apart unnoticed.
    #[allow(clippy::type_complexity)]
    const DOC_TABLE: &[(KeyAction, &str, &[&str], &[KeyContext])] = &[
        (
            MoveUp,
            "move_up",
            &["k", "Up"],
            &[Normal, Settings, Menu, Dialog, Help],
        ),
        (
            MoveDown,
            "move_down",
            &["j", "Down"],
            &[Normal, Settings, Menu, Dialog, Help],
        ),
        (
            MoveToTop,
            "move_to_top",
            &["g", "Home"],
            &[Normal, Settings, Dialog, Help],
        ),
        (
            MoveToBottom,
            "move_to_bottom",
            &["G", "End"],
            &[Normal, Settings, Dialog, Help],
        ),
        (
            PageUp,
            "page_up",
            &["Ctrl+u"],
            &[Normal, Settings, Dialog, Help],
        ),
        (
            PageDown,
            "page_down",
            &["Ctrl+d"],
            &[Normal, Settings, Dialog, Help],
        ),
        (
            FocusNextPane,
            "focus_next_pane",
            &["Tab"],
            &[Normal, Settings],
        ),
        (
            FocusPrevPane,
            "focus_prev_pane",
            &["BackTab"],
            &[Normal, Settings],
        ),
        (FocusLeft, "focus_left", &["h", "Left"], &[Normal, Settings]),
        (
            FocusRight,
            "focus_right",
            &["l", "Right"],
            &[Normal, Settings],
        ),
        (
            SelectItem,
            "select_item",
            &["Enter"],
            &[Normal, Settings, Menu, Dialog],
        ),
        (
            ToggleSelection,
            "toggle_selection",
            &["Space"],
            &[Normal, Settings],
        ),
        (SelectAll, "select_all", &["V"], &[Normal]),
        (DeselectAll, "deselect_all", &["Escape"], &[Normal]),
        (AddDownload, "add_download", &["a"], &[Normal, Settings]),
        (
            DeleteDownload,
            "delete_download",
            &["d"],
            &[Normal, Settings, Menu],
        ),
        (ToggleDownload, "toggle_download", &["s"], &[Normal, Menu]),
        (RetryDownload, "retry_download", &["r"], &[Normal, Menu]),
        (ResumeAll, "resume_all", &["S"], &[Normal]),
        (PauseAll, "pause_all", &["P"], &[Normal]),
        (OpenContextMenu, "open_context_menu", &["m"], &[Normal]),
        (EditItem, "edit_item", &["e"], &[Normal, Menu]),
        (ToggleDetails, "toggle_details", &["i"], &[Normal]),
        (
            CycleDetailsPosition,
            "cycle_details_position",
            &["D"],
            &[Normal],
        ),
        (OpenSearch, "open_search", &["/"], &[Normal]),
        (OpenHelp, "open_help", &["?"], &[Normal, Help]),
        (OpenSettings, "open_settings", &["x"], &[Normal, Settings]),
        (SwitchFolder, "switch_folder", &["F"], &[Normal]),
        (Quit, "quit", &["q", "Ctrl+c"], &[Normal]),
        (Undo, "undo", &["Ctrl+z"], &[Normal]),
        (
            Back,
            "back",
            &["Escape", "q"],
            &[Settings, Menu, Dialog, Help],
        ),
        (ConfirmYes, "confirm_yes", &["y"], &[Dialog]),
        (ConfirmNo, "confirm_no", &["n"], &[Dialog]),
        (ReloadConfig, "reload_config", &["R"], &[Settings]),
    ];

    #[test]
    fn default_table_equals_documentation() {
        assert_eq!(KeyAction::ALL.len(), DOC_TABLE.len());
        for (i, (action, name, keys, contexts)) in DOC_TABLE.iter().enumerate() {
            assert_eq!(KeyAction::ALL[i], *action, "order of row {i}");
            assert_eq!(action.name(), *name);
            assert_eq!(KeyAction::from_name(name), Some(*action));
            assert_eq!(action.default_keys(), *keys, "{name} keys");
            assert_eq!(action.contexts(), *contexts, "{name} contexts");
        }
        assert_eq!(KeyAction::from_name("MoveDown"), None);
    }

    #[test]
    fn default_resolver_follows_documentation() {
        let (resolver, log) = build(&BTreeMap::new());
        assert_eq!(log, "", "building the default resolver must not warn");

        for (action, name, keys, contexts) in DOC_TABLE {
            for key in *keys {
                let combo = KeyCombo::parse(key)
                    .unwrap_or_else(|| panic!("default key '{key}' of {name} failed to parse"));
                for ctx in KeyContext::ALL {
                    let got = resolve(&resolver, ctx, (combo.code, combo.modifiers));
                    if contexts.contains(&ctx) {
                        assert_eq!(got, Some(*action), "{name}: '{key}' in {ctx:?}");
                    } else {
                        // Esc falls back to Back outside Normal; nothing else may leak in.
                        assert!(
                            got != Some(*action) || (*key == "Escape" && ctx != Normal),
                            "{name} resolves '{key}' in {ctx:?}, not one of its contexts"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn no_conflicts_within_any_context_in_defaults() {
        for ctx in KeyContext::ALL {
            let mut seen: HashMap<KeyCombo, KeyAction> = HashMap::new();
            for (action, _, keys, contexts) in DOC_TABLE {
                if !contexts.contains(&ctx) {
                    continue;
                }
                for key in *keys {
                    let combo = KeyCombo::parse(key).unwrap();
                    if let Some(existing) = seen.insert(combo, *action) {
                        assert_eq!(
                            existing, *action,
                            "conflict in {ctx:?}: '{key}' bound to both {existing:?} and {action:?}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn unknown_action_names_are_ignored_with_a_warning() {
        // "refresh" is a removed action; a config that still lists it must load.
        let config = overrides(&[
            ("move_down", &["x"]),
            ("no_such_action", &["z"]),
            ("refresh", &["R"]),
        ]);
        let (resolver, log) = build(&config);

        assert!(log.contains("no_such_action"), "log: {log}");
        assert!(log.contains("refresh"), "log: {log}");
        assert_eq!(resolver.keys_for(MoveDown), &["x".to_string()]);
        assert_eq!(resolve(&resolver, Normal, press(KeyCode::Char('z'))), None);
        // Normal has no action on R any more.
        assert_eq!(
            resolve(&resolver, Normal, (KeyCode::Char('R'), KeyModifiers::SHIFT)),
            None
        );
        assert_eq!(
            resolve(&resolver, Settings, press(KeyCode::Char('R'))),
            Some(ReloadConfig)
        );
    }

    #[test]
    fn parse_key_names() {
        let plain = |code| Some(KeyCombo::new(code, KeyModifiers::empty()));
        let cases: &[(&str, Option<KeyCombo>)] = &[
            ("j", plain(KeyCode::Char('j'))),
            ("G", plain(KeyCode::Char('G'))),
            ("Enter", plain(KeyCode::Enter)),
            ("RETURN", plain(KeyCode::Enter)),
            ("Space", plain(KeyCode::Char(' '))),
            ("Tab", plain(KeyCode::Tab)),
            ("Escape", plain(KeyCode::Esc)),
            ("esc", plain(KeyCode::Esc)),
            ("Up", plain(KeyCode::Up)),
            ("Down", plain(KeyCode::Down)),
            ("Left", plain(KeyCode::Left)),
            ("Right", plain(KeyCode::Right)),
            ("Home", plain(KeyCode::Home)),
            ("End", plain(KeyCode::End)),
            ("PageUp", plain(KeyCode::PageUp)),
            ("pagedown", plain(KeyCode::PageDown)),
            ("Delete", plain(KeyCode::Delete)),
            ("DEL", plain(KeyCode::Delete)),
            ("Insert", plain(KeyCode::Insert)),
            ("ins", plain(KeyCode::Insert)),
            ("Backspace", plain(KeyCode::Backspace)),
            ("F1", plain(KeyCode::F(1))),
            ("f12", plain(KeyCode::F(12))),
            (
                "Ctrl+z",
                Some(KeyCombo::new(KeyCode::Char('z'), KeyModifiers::CONTROL)),
            ),
            (
                "ctrl+z",
                Some(KeyCombo::new(KeyCode::Char('z'), KeyModifiers::CONTROL)),
            ),
            (
                "Control+z",
                Some(KeyCombo::new(KeyCode::Char('z'), KeyModifiers::CONTROL)),
            ),
            (
                " CONTROL+z ",
                Some(KeyCombo::new(KeyCode::Char('z'), KeyModifiers::CONTROL)),
            ),
            (
                "Ctrl+Alt+x",
                Some(KeyCombo::new(
                    KeyCode::Char('x'),
                    KeyModifiers::CONTROL | KeyModifiers::ALT,
                )),
            ),
            (
                "Ctrl+Alt+Shift+x",
                Some(KeyCombo::new(
                    KeyCode::Char('x'),
                    KeyModifiers::CONTROL | KeyModifiers::ALT | KeyModifiers::SHIFT,
                )),
            ),
            // Shift stays on a letter: "Shift+A" is not "A".
            (
                "Shift+A",
                Some(KeyCombo::new(KeyCode::Char('A'), KeyModifiers::SHIFT)),
            ),
            // Shift+Tab is BackTab without Shift, in every spelling.
            ("Shift+Tab", plain(KeyCode::BackTab)),
            ("BackTab", plain(KeyCode::BackTab)),
            ("Shift+BackTab", plain(KeyCode::BackTab)),
            (
                "Ctrl+Shift+Tab",
                Some(KeyCombo::new(KeyCode::BackTab, KeyModifiers::CONTROL)),
            ),
            ("", None),
            ("  ", None),
            ("Hyper+x", None),
            ("Ctrl+", None),
            ("Ctrl+nokey", None),
            ("nokey", None),
            ("F13", None),
            ("ab", None),
        ];
        for (input, expected) in cases {
            assert_eq!(&KeyCombo::parse(input), expected, "parse({input:?})");
        }
    }

    #[test]
    fn shift_tab_resolves_focus_prev_pane() {
        let resolver = KeybindingResolver::default();
        for (code, mods) in [
            (KeyCode::BackTab, KeyModifiers::SHIFT),
            (KeyCode::BackTab, KeyModifiers::empty()),
            (KeyCode::Tab, KeyModifiers::SHIFT),
        ] {
            assert_eq!(
                resolver.resolve(code, mods),
                Some(FocusPrevPane),
                "{code:?} {mods:?}"
            );
        }
    }

    #[test]
    fn custom_shift_tab_binding_resolves() {
        let resolver =
            KeybindingResolver::from_config(&overrides(&[("focus_prev_pane", &["Shift+Tab"])]));
        assert_eq!(
            resolver.resolve(KeyCode::BackTab, KeyModifiers::SHIFT),
            Some(FocusPrevPane)
        );
    }

    #[test]
    fn default_navigation_and_normalization() {
        let resolver = KeybindingResolver::default();
        let cases = [
            (KeyCode::Char('j'), KeyModifiers::empty(), MoveDown),
            (KeyCode::Down, KeyModifiers::empty(), MoveDown),
            (KeyCode::Char('k'), KeyModifiers::empty(), MoveUp),
            (KeyCode::Char('a'), KeyModifiers::empty(), AddDownload),
            (KeyCode::Char('s'), KeyModifiers::empty(), ToggleDownload),
            (KeyCode::Char(' '), KeyModifiers::empty(), ToggleSelection),
            (KeyCode::Char('z'), KeyModifiers::CONTROL, Undo),
            // A terminal may or may not report Shift with a capital or a symbol.
            (KeyCode::Char('G'), KeyModifiers::empty(), MoveToBottom),
            (KeyCode::Char('G'), KeyModifiers::SHIFT, MoveToBottom),
            (KeyCode::Char('S'), KeyModifiers::SHIFT, ResumeAll),
            (KeyCode::Char('?'), KeyModifiers::SHIFT, OpenHelp),
        ];
        for (code, mods, want) in cases {
            assert_eq!(
                resolver.resolve(code, mods),
                Some(want),
                "{code:?} {mods:?}"
            );
        }
        // A lowercase letter keeps Shift, so Shift+g is not g.
        assert_eq!(
            resolver.resolve(KeyCode::Char('g'), KeyModifiers::SHIFT),
            None
        );
    }

    #[test]
    fn same_key_resolves_per_context() {
        let resolver = KeybindingResolver::default();
        let s = press(KeyCode::Char('s'));
        assert_eq!(resolve(&resolver, Normal, s), Some(ToggleDownload));
        assert_eq!(resolve(&resolver, Menu, s), Some(ToggleDownload));
        // Settings has no meaning for it; it must not leak in.
        assert_eq!(resolve(&resolver, Settings, s), None);
    }

    #[test]
    fn esc_is_deselect_in_normal_and_back_elsewhere() {
        let resolver = KeybindingResolver::default();
        let esc = press(KeyCode::Esc);
        assert_eq!(resolve(&resolver, Normal, esc), Some(DeselectAll));
        for ctx in [Settings, Menu, Dialog, Help] {
            assert_eq!(resolve(&resolver, ctx, esc), Some(Back), "{ctx:?}");
        }
    }

    #[test]
    fn esc_falls_back_to_back_when_nothing_is_bound_to_it() {
        let esc = press(KeyCode::Esc);

        // `back` without Esc: the config cannot lock the user in.
        let resolver = KeybindingResolver::from_config(&overrides(&[("back", &["q"])]));
        for ctx in [Settings, Menu, Dialog, Help] {
            assert_eq!(resolve(&resolver, ctx, esc), Some(Back), "{ctx:?}");
        }
        // The fallback does not touch Normal, where Esc is deselect_all.
        assert_eq!(resolve(&resolver, Normal, esc), Some(DeselectAll));

        // `back` unbound entirely.
        let resolver = KeybindingResolver::from_config(&overrides(&[("back", &[])]));
        assert_eq!(resolve(&resolver, Dialog, esc), Some(Back));
        assert_eq!(resolver.display_key(Back), "-");

        // deselect_all unbound: Normal has nothing on Esc and stays that way.
        let resolver = KeybindingResolver::from_config(&overrides(&[("deselect_all", &[])]));
        assert_eq!(resolve(&resolver, Normal, esc), None);

        // Another action that holds Esc in a context keeps it there (back is
        // unbound here, so move_up is the only claimant).
        let resolver =
            KeybindingResolver::from_config(&overrides(&[("back", &[]), ("move_up", &["Esc"])]));
        assert_eq!(resolve(&resolver, Dialog, esc), Some(MoveUp));
        assert_eq!(resolve(&resolver, Help, esc), Some(MoveUp));
        assert_eq!(resolve(&resolver, Settings, esc), Some(MoveUp));
        // A modified Esc is never a fallback.
        assert_eq!(
            resolve(&resolver, Dialog, (KeyCode::Esc, KeyModifiers::CONTROL)),
            None
        );
    }

    #[test]
    fn esc_fallback_applies_where_another_action_took_it_elsewhere() {
        // pause_all takes Esc only in Normal; Dialog still gets Back.
        let resolver = KeybindingResolver::from_config(&overrides(&[("pause_all", &["Esc"])]));
        let esc = press(KeyCode::Esc);
        assert_eq!(resolve(&resolver, Normal, esc), Some(DeselectAll));
        assert_eq!(resolve(&resolver, Dialog, esc), Some(Back));
    }

    #[test]
    fn partial_override_keeps_defaults_and_replaces_the_whole_action() {
        let resolver = KeybindingResolver::from_config(&overrides(&[("quit", &["q"])]));

        assert_eq!(
            resolve(&resolver, Normal, press(KeyCode::Char('j'))),
            Some(MoveDown)
        );
        assert_eq!(resolve(&resolver, Dialog, press(KeyCode::Esc)), Some(Back));
        // The override replaces the whole default, so Ctrl+c is gone, not merged.
        assert_eq!(resolver.keys_for(Quit), &["q".to_string()]);
        assert_eq!(
            resolve(
                &resolver,
                Normal,
                (KeyCode::Char('c'), KeyModifiers::CONTROL)
            ),
            None
        );
    }

    #[test]
    fn empty_array_unbinds_an_action() {
        let resolver = KeybindingResolver::from_config(&overrides(&[("quit", &[])]));
        assert_eq!(resolve(&resolver, Normal, press(KeyCode::Char('q'))), None);
        assert_eq!(
            resolve(
                &resolver,
                Normal,
                (KeyCode::Char('c'), KeyModifiers::CONTROL)
            ),
            None
        );
        assert!(resolver.keys_for(Quit).is_empty());
        assert_eq!(resolver.display_key(Quit), "-");
        // Other actions on the same key are unaffected: q still goes Back in Dialog.
        assert_eq!(
            resolve(&resolver, Dialog, press(KeyCode::Char('q'))),
            Some(Back)
        );
    }

    #[test]
    fn config_key_names_resolve() {
        let resolver = KeybindingResolver::from_config(&overrides(&[
            ("quit", &["RETURN", "Control+z", "Ctrl+Alt+x"]),
            ("undo", &[]),
            ("deselect_all", &["esc"]),
        ]));
        assert_eq!(
            resolve(&resolver, Normal, press(KeyCode::Esc)),
            Some(DeselectAll)
        );
        assert_eq!(
            resolve(&resolver, Normal, press(KeyCode::Enter)),
            Some(Quit)
        );
        assert_eq!(
            resolve(
                &resolver,
                Normal,
                (KeyCode::Char('z'), KeyModifiers::CONTROL)
            ),
            Some(Quit)
        );
        assert_eq!(
            resolve(
                &resolver,
                Normal,
                (
                    KeyCode::Char('x'),
                    KeyModifiers::CONTROL | KeyModifiers::ALT
                )
            ),
            Some(Quit)
        );
    }

    #[test]
    fn conflict_goes_to_the_first_action_by_name() {
        // quit steals P from pause_all; PauseAll sorts before Quit and keeps it.
        let config = overrides(&[("quit", &["P"])]);
        let (resolver, log) = build(&config);
        assert_eq!(
            resolve(&resolver, Normal, press(KeyCode::Char('P'))),
            Some(PauseAll)
        );
        assert!(log.contains("conflict"), "log: {log}");
        // The loser keeps its configured keys for display.
        assert_eq!(resolver.keys_for(Quit), &["P".to_string()]);

        // OpenContextMenu sorts before OpenHelp, so it keeps m whichever is overridden.
        let config = overrides(&[("open_help", &["m"])]);
        let (resolver, _) = build(&config);
        assert_eq!(
            resolve(&resolver, Normal, press(KeyCode::Char('m'))),
            Some(OpenContextMenu)
        );
    }

    #[test]
    fn repeated_key_on_one_action_is_not_a_conflict() {
        let config = overrides(&[("quit", &["q", "q"])]);
        let (_, log) = build(&config);
        assert_eq!(log, "");
    }

    #[test]
    fn unparseable_key_is_kept_for_display_and_resolves_nothing() {
        let config = overrides(&[("quit", &["Hyper+q", "Ctrl+c"])]);
        let (resolver, log) = build(&config);
        assert!(log.contains("Hyper+q"), "log: {log}");
        assert_eq!(
            resolver.keys_for(Quit),
            &["Hyper+q".to_string(), "Ctrl+c".to_string()]
        );
        assert_eq!(
            resolve(
                &resolver,
                Normal,
                (KeyCode::Char('c'), KeyModifiers::CONTROL)
            ),
            Some(Quit)
        );
    }

    #[test]
    fn format_key_for_display_shortens_known_names() {
        assert_eq!(format_key_for_display("Escape"), "Esc");
        assert_eq!(format_key_for_display("BackTab"), "Shift+Tab");
        assert_eq!(format_key_for_display("j"), "j");
        assert_eq!(format_key_for_display("Ctrl+u"), "Ctrl+u");
    }

    #[test]
    fn keys_for_and_display_key_report_configured_keys() {
        let resolver = KeybindingResolver::default();
        assert_eq!(
            resolver.keys_for(MoveDown),
            &["j".to_string(), "Down".to_string()]
        );
        assert_eq!(resolver.display_key(Back), "Esc");
        assert_eq!(resolver.display_key(MoveDown), "j");
    }
}
