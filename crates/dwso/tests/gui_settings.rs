//! The settings dialog without a window: egui_kittest runs the frame function,
//! and the off-screen renderer draws it to pixels for a person to look at.
#![cfg(windows)]

mod gui_fixture;
// This file draws images only and does not count their colours.
#[allow(dead_code)]
mod offscreen;

use dwso::app::config::{Config, Gui};
use dwso::gui::close::CloseSource;
use dwso::gui::dialogs::Dialog;
use dwso::gui::settings::draft::Tab;
use dwso::gui::view::Output;
use dwso::ui::commands::CommandError;
use dwso::ui::intent::{Intent, UiEvent};
use dwso::ui::queue_view::QueueView;
use dwso::ui::settings_diff::{SettingsError, SettingsTarget, settings_commands};
use dwso::ui::settings_fields::ApplicationSettingsField;
use dwso::util::i18n::Translator;
use egui::{Key, Role};
use egui_kittest::Harness;
use egui_kittest::kittest::{NodeT, Queryable};
use gui_fixture::{
    PAGE, Screen, World, harness, mock, mock_config, mock_script_files, painted_icon_textures,
    painted_text,
};
use offscreen::OffscreenRenderer;
use std::path::Path;
use std::sync::Arc;

/// Fonts that the list of a font select offers in the tests, so that the lists
/// do not depend on what is installed.
fn fonts() -> Vec<String> {
    [
        "Arial",
        "Consolas",
        "Segoe UI",
        "Segoe UI Symbol",
        "Yu Gothic UI",
    ]
    .map(str::to_string)
    .to_vec()
}

/// A world whose settings are open on the mock's config. Downloads run, as in
/// the mock, so Reload config is disabled.
fn open_world(language: &str) -> World {
    let mut snapshot = mock();
    snapshot.active = true;
    snapshot.translator = Arc::new(Translator::new(language, None));
    let mut world = World::new(snapshot);
    world
        .state
        .open_settings(mock_config(), mock_script_files(), fonts());
    world
}

fn settings<'a>(harness: &'a Harness<'_, World>) -> &'a dwso::gui::settings::Settings {
    match &harness.state().state.dialog {
        Some(Dialog::Settings(settings)) => settings,
        other => panic!("the settings are not open: {other:?}"),
    }
}

fn click_tab(harness: &mut Harness<'_, World>, name: &str) {
    harness.get_by_role_and_label(Role::Tab, name).click();
    harness.run();
}

/// The names of the controls that a tab shows.
fn controls<S>(harness: &Harness<'_, S>) -> Vec<String> {
    [Role::TextInput, Role::CheckBox, Role::ComboBox]
        .into_iter()
        .flat_map(|role| harness.query_all_by_role(role))
        .filter_map(|node| node.accesskit_node().label().map(|label| label.to_string()))
        .collect()
}

/// Clicks the last button of this name: the window behind a dialog has buttons
/// of its own, with names that the dialog uses too.
fn click_last_button(harness: &mut Harness<'_, World>, name: &str) {
    harness
        .get_all_by_role_and_label(Role::Button, name)
        .last()
        .unwrap_or_else(|| panic!("no button `{name}`"))
        .click();
    harness.run();
}

fn type_into(harness: &mut Harness<'_, World>, name: &str, text: &str) {
    harness.get_by_role_and_label(Role::TextInput, name).click();
    harness.run();
    harness.key_press_modifiers(egui::Modifiers::COMMAND, Key::A);
    harness.run();
    if text.is_empty() {
        harness.key_press(Key::Backspace);
    } else {
        harness
            .get_by_role_and_label(Role::TextInput, name)
            .type_text(text);
    }
    harness.run();
}

fn press_ok(harness: &mut Harness<'_, World>) {
    harness.get_by_role_and_label(Role::Button, "OK").click();
    harness.run();
}

fn applications(world: &World) -> Vec<(&Config, &Config)> {
    world
        .out
        .iter()
        .filter_map(|output| match output {
            Output::Intent(Intent::ApplySettings {
                original, draft, ..
            }) => Some((&**original, &**draft)),
            _ => None,
        })
        .collect()
}

/// The numbers of the requests that OK sent, in order.
fn request_numbers(world: &World) -> Vec<u64> {
    world
        .out
        .iter()
        .filter_map(|output| match output {
            Output::Intent(Intent::ApplySettings { request, .. }) => Some(*request),
            _ => None,
        })
        .collect()
}

/// The answer of the core to the request that OK sent last.
fn answer(world: &World, result: Result<(), SettingsError>) -> UiEvent {
    let request = *request_numbers(world).last().expect("OK sent a request");
    UiEvent::SettingsApplied { request, result }
}

#[test]
fn every_application_field_and_every_gui_key_is_on_its_tab() {
    let t = Translator::new("en", None);
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    // Where the window puts each `[gui]` key. A new key stops this test until
    // it has a row.
    let gui_row = |key: &str| match key {
        "gui.on_close" => (Tab::General, "gui-on-close"),
        "gui.theme" => (Tab::Appearance, "gui-theme"),
        "gui.density" => (Tab::Appearance, "gui-density"),
        "gui.font_family" => (Tab::Appearance, "gui-font"),
        "gui.font_size" => (Tab::Appearance, "gui-font-size"),
        "gui.log_font_family" => (Tab::Appearance, "gui-log-font"),
        "gui.log_font_size" => (Tab::Appearance, "gui-log-font-size"),
        other => panic!("`{other}` has no row in the settings dialog"),
    };
    let mut wanted: Vec<(Tab, String)> = ApplicationSettingsField::all()
        .into_iter()
        // The Scripts tab has its own row for this.
        .filter(|field| *field != ApplicationSettingsField::ScriptsEnabled)
        .map(|field| (Tab::of_field(field), t.t(field.label_key())))
        .collect();
    wanted.extend(
        dwso::app::config_keys::CONFIG_KEYS
            .iter()
            .filter(|key| key.starts_with("gui."))
            .map(|key| {
                let (tab, id) = gui_row(key);
                (tab, t.t(id))
            }),
    );
    for tab in [Tab::General, Tab::Downloads, Tab::Appearance] {
        click_tab(&mut harness, &t.t(tab.label_id()));
        let shown = controls(&harness);
        for (_, label) in wanted.iter().filter(|(on, _)| *on == tab) {
            assert!(shown.contains(label), "{tab:?} has no `{label}`: {shown:?}");
        }
        // The mark and its legend come from `requires_restart()` alone: the
        // retry count has them, and the limits, which apply at once, do not.
        let stars = painted_text(&harness)
            .iter()
            .filter(|text| text.text == "*")
            .count();
        let legend = painted_text(&harness)
            .iter()
            .any(|text| text.text == "Restart required");
        let marked = ApplicationSettingsField::all()
            .into_iter()
            .filter(|field| Tab::of_field(*field) == tab && field.requires_restart())
            .count();
        assert_eq!(
            (stars, legend),
            (marked + usize::from(marked > 0), marked > 0),
            "{tab:?}"
        );
    }
}

#[test]
fn two_changes_and_ok_send_one_request_with_exactly_these_differences_and_wait_for_the_answer() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Max concurrent per folder", "2");
    press_ok(&mut harness);

    let world = harness.state();
    let [(original, draft)] = applications(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(*original, mock_config());
    let commands: Vec<String> = settings_commands(original, draft)
        .iter()
        .map(|command| format!("{command:?}"))
        .collect();
    assert_eq!(commands.len(), 2, "{commands:?}");
    assert!(
        commands
            .iter()
            .any(|c| c.contains("UpdateSkipDownloadPreview") && c.contains("false"))
    );
    assert!(
        commands
            .iter()
            .any(|c| c.contains("UpdateMaxConcurrentPerFolder") && c.contains("Some(2)"))
    );

    // The dialog stays until the answer comes, and a second OK sends nothing.
    assert!(settings(&harness).is_applying());
    press_ok(&mut harness);
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(applications(harness.state()).len(), 1);

    // An answer that never comes does not lock the dialog: after the wait OK
    // sends again, and says so.
    harness.run_steps(50);
    assert!(!settings(&harness).is_applying());
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text.contains("No answer yet")),
    );
    press_ok(&mut harness);
    assert_eq!(applications(harness.state()).len(), 2);

    // The answer closes the dialog, and the notice that follows it is the
    // window's, not the dialog's.
    let world = harness.state_mut();
    let event = answer(world, Ok(()));
    world.state.on_event(event, &mut Vec::new());
    assert!(world.state.dialog.is_none());
    world.state.on_event(
        UiEvent::Notice(dwso::ui::intent::Notice::RestartRequired(vec![
            ApplicationSettingsField::RetryCount,
        ])),
        &mut Vec::new(),
    );
    assert!(world.state.notice.is_some());
}

#[test]
fn a_refused_draft_marks_its_tab_and_shows_the_text_at_its_field() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Max active folders", "2");
    click_tab(&mut harness, "General");
    press_ok(&mut harness);
    let error = SettingsError {
        error: CommandError::ValidationFailed {
            error: "constraint".to_string(),
        },
        target: Some(SettingsTarget::App(
            ApplicationSettingsField::MaxActiveFolders,
        )),
    };
    let world = harness.state_mut();
    let event = answer(world, Err(error));
    world.state.on_event(event, &mut Vec::new());
    harness.run();

    // The tab that holds the field is shown, with the text under the field.
    assert_eq!(settings(&harness).tab(), Tab::Downloads);
    let texts = painted_text(&harness);
    let message = texts
        .iter()
        .find(|text| text.text.contains("constraint"))
        .expect("the message is drawn");
    let field = harness.get_by_role_and_label(Role::TextInput, "Max active folders");
    let (field, message) = (field.rect(), message.rect);
    assert!(message.top() >= field.bottom() && message.top() - field.bottom() < 8.0);
    // The refused field has the keyboard focus, and the node of a field that is
    // being edited is its text, inside the border: the left edge of the
    // column is that of a field that is not.
    let column = harness.get_by_role_and_label(Role::TextInput, "Retry count");
    assert_eq!(message.left().round(), column.rect().left().round());
    // The dialog is not locked by a refusal: the change can be fixed and sent.
    assert!(!settings(&harness).is_applying());
    // The tab has a mark, which is an icon of its own.
    let marks = painted_icon_textures(&harness);
    let tab = harness.get_by_role_and_label(Role::Tab, "Downloads").rect();
    assert!(
        marks
            .iter()
            .any(|(rect, _)| tab.contains_rect(*rect) && rect.width() >= 16.0 - 1.0)
    );
}

#[test]
fn a_refusal_that_no_row_shows_is_in_the_note_and_none_is_silent() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Max concurrent downloads", "1");
    press_ok(&mut harness);
    // The core names a folder's limit, which the folder editor shows; the
    // dialog shows the text where it can, and the target is no excuse for
    // saying nothing.
    for (target, text) in [
        (
            Some(SettingsTarget::Folder(
                "k3".to_string(),
                dwso::ui::settings_fields::SettingsField::FolderMaxConcurrent,
            )),
            "folder limit above the total",
        ),
        (Some(SettingsTarget::Gui), "gui refused"),
        (None, "save failed"),
        (
            Some(SettingsTarget::Folder(
                "gone".to_string(),
                dwso::ui::settings_fields::SettingsField::FolderName,
            )),
            "folder is gone",
        ),
    ] {
        let error = SettingsError {
            error: CommandError::ValidationFailed {
                error: text.to_string(),
            },
            target,
        };
        let world = harness.state_mut();
        let event = answer(world, Err(error));
        world.state.on_event(event, &mut Vec::new());
        // A refusal needs a request that it answers.
        harness.run();
        let painted = painted_text(&harness);
        assert!(
            painted.iter().any(|shown| shown.text.contains(text)),
            "`{text}` is not shown: nobody sent anything"
        );
        // Send again, so the next refusal has a request to answer.
        click_tab(&mut harness, "Downloads");
        type_into(&mut harness, "Max concurrent downloads", "1");
        press_ok(&mut harness);
    }
}

#[test]
fn text_that_is_no_number_sends_nothing_and_shows_the_message_at_its_field() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Retry count", "abc");
    press_ok(&mut harness);
    assert!(applications(harness.state()).is_empty());
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Invalid number: 'abc'. Enter a whole number.")
    );
    // The same for a font size, which must lie in its range, on its own tab.
    type_into(&mut harness, "Retry count", "4");
    click_tab(&mut harness, "Appearance");
    type_into(&mut harness, "Interface font size", "99");
    press_ok(&mut harness);
    assert!(applications(harness.state()).is_empty());
    assert_eq!(settings(&harness).tab(), Tab::Appearance);
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Enter a whole number from 8 to 32.")
    );
    // An empty box of an optional number is a value: not set.
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Max concurrent per folder", "");
    click_tab(&mut harness, "Appearance");
    type_into(&mut harness, "Interface font size", "14");
    press_ok(&mut harness);
    let [(_, draft)] = applications(harness.state())[..] else {
        panic!("one request is expected");
    };
    assert_eq!(draft.download.max_concurrent_per_folder, None);
    assert_eq!(draft.download.retry_count, 4);
    assert_eq!(draft.gui.font_size, 14);
}

#[test]
fn escape_drops_the_draft_and_reload_config_waits_for_a_clean_draft_and_idle_downloads() {
    let mut world = open_world("en");
    world.snapshot.active = false;
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let reload = |harness: &Harness<'_, World>| {
        harness
            .get_by_role_and_label(Role::Button, "Reload config")
            .accesskit_node()
            .is_disabled()
    };
    assert!(!reload(&harness));
    harness
        .get_by_role_and_label(Role::Button, "Reload config")
        .click();
    harness.run();
    assert!(
        harness
            .state()
            .out
            .iter()
            .any(|output| matches!(output, Output::Intent(Intent::ReloadConfig)))
    );
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
    assert!(reload(&harness));
    harness
        .get_by_role_and_label(Role::Button, "Reload config")
        .hover();
    harness.run_steps(8);
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Save or cancel the changes first.")
    );
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());
    assert!(applications(harness.state()).is_empty());

    // A reopened dialog starts from the config, and with downloads running
    // Reload config is off.
    let world = harness.state_mut();
    world.snapshot.active = true;
    world
        .state
        .open_settings(mock_config(), mock_script_files(), fonts());
    harness.run();
    assert!(reload(&harness));
}

/// A tab's worth of `config` with these differences: what a reload or a core
/// report brings in while the user has the dialog open.
fn changed_elsewhere(edit: impl FnOnce(&mut Config)) -> Config {
    let mut config = mock_config();
    edit(&mut config);
    config
}

#[test]
fn what_the_core_reports_never_replaces_what_the_user_changed() {
    use dwso::gui::settings::draft::{Draft, Number};
    let mut draft = Draft::new(mock_config());
    // The user changed retries and the language.
    draft.edit_number(Number::RetryCount, "5".to_string());
    draft.config_mut().general.language = "ja".to_string();

    // Elsewhere the retry count was changed too, and so were the user agent
    // and a folder; one folder was created and another deleted.
    let incoming = changed_elsewhere(|config| {
        config.download.retry_count = 7;
        config.download.user_agent = "agent".to_string();
        config.folders.get_mut("k1").expect("Movies").name = "Films".to_string();
        config.folders.remove("k2");
        config.folders.insert("k9".to_string(), Default::default());
    });
    draft.rebase(incoming);
    let config = &draft.config;
    // What was not touched follows the core, on both sides.
    assert_eq!(config.download.user_agent, "agent");
    assert_eq!(draft.original().download.user_agent, "agent");
    assert_eq!(config.folders["k1"].name, "Films");
    assert!(config.folders.contains_key("k9") && !config.folders.contains_key("k2"));
    // A field that both sides changed keeps the user's value, and stays a
    // difference that OK applies over the other one.
    assert_eq!(config.download.retry_count, 5);
    assert_eq!(draft.original().download.retry_count, 7);
    assert_eq!(draft.text(&Number::RetryCount), "5");
    assert_eq!(config.general.language, "ja");
    assert!(draft.is_changed());

    // A change that the user typed back to the original is no difference.
    draft.edit_number(Number::RetryCount, "7".to_string());
    draft.config_mut().general.language = "en".to_string();
    assert!(!draft.is_changed());
    // A text that is no number is a change, and keeps the dialog from closing.
    draft.edit_number(Number::MaxConcurrent, "x".to_string());
    assert!(draft.is_changed());
    assert!(draft.parse().is_err());
}

#[test]
fn the_dialog_opens_only_when_asked_and_keeps_its_changes_through_a_reload() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    // The answer of a reload that nobody asked for here opens nothing.
    let event = || UiEvent::Settings {
        config: Box::new(mock_config()),
        script_files: mock_script_files(),
    };
    harness.state_mut().state.on_event(event(), &mut Vec::new());
    assert!(harness.state().state.dialog.is_none());

    harness
        .get_by_role_and_label(Role::Button, "Settings")
        .click();
    harness.run();
    assert!(matches!(
        harness.state().out.iter().find_map(|o| match o {
            Output::Intent(i @ Intent::OpenSettings) => Some(i),
            _ => None,
        }),
        Some(Intent::OpenSettings)
    ));
    assert!(harness.state().state.dialog.is_none());
    harness.state_mut().state.on_event(event(), &mut Vec::new());
    harness.run();
    assert!(matches!(
        harness.state().state.dialog,
        Some(Dialog::Settings(_))
    ));

    // The user types; a snapshot, a notice and the answer of a reload come.
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Retry count", "9");
    let world = harness.state_mut();
    let snapshot = Arc::new(world.snapshot.clone());
    world
        .state
        .on_event(UiEvent::Snapshot(snapshot), &mut Vec::new());
    world.state.on_event(
        UiEvent::Notice(dwso::ui::intent::Notice::ConfigReloaded),
        &mut Vec::new(),
    );
    let newer = changed_elsewhere(|config| config.download.user_agent = "elsewhere".to_string());
    world.state.on_event(
        UiEvent::Settings {
            config: Box::new(newer),
            script_files: mock_script_files(),
        },
        &mut Vec::new(),
    );
    // The notice is in the dialog's note and not in the status bar.
    assert!(world.state.notice.is_none());
    harness.run();
    assert_eq!(settings(&harness).draft().config.download.retry_count, 9);
    assert_eq!(
        settings(&harness).draft().config.download.user_agent,
        "elsewhere"
    );
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text.contains("reloaded"))
    );
}

#[test]
fn no_label_or_button_is_cut_in_japanese_and_the_footer_stays_when_the_panel_scrolls() {
    use dwso::ui::settings_fields::ApplicationSettingsField as F;
    let t = Translator::new("ja", None);
    let small = Screen {
        width: 720.0,
        height: 480.0,
        ..PAGE
    };
    let big_text = Gui {
        font_size: 32,
        ..Gui::default()
    };
    for (screen, gui) in [
        (PAGE, Gui::default()),
        (small, Gui::default()),
        (small, big_text),
    ] {
        let mut harness = harness(open_world("ja").with_gui(gui), screen, None);
        harness.run();
        let window =
            egui::Rect::from_min_size(egui::Pos2::ZERO, egui::vec2(screen.width, screen.height));
        for (tab, labels) in [
            (
                Tab::General,
                vec![
                    t.t(F::Language.label_key()),
                    t.t(F::SkipDownloadPreview.label_key()),
                    t.t("gui-on-close"),
                ],
            ),
            (
                Tab::Downloads,
                [
                    F::DefaultDirectory,
                    F::MaxConcurrent,
                    F::MaxConcurrentPerFolder,
                    F::MaxActiveFolders,
                    F::RetryCount,
                    F::UserAgent,
                    F::ReferrerPolicy,
                ]
                .map(|field| t.t(field.label_key()))
                .to_vec(),
            ),
            (
                Tab::Appearance,
                [
                    "gui-theme",
                    "gui-density",
                    "gui-font",
                    "gui-font-size",
                    "gui-log-font",
                    "gui-log-font-size",
                ]
                .map(|id| t.t(id))
                .to_vec(),
            ),
        ] {
            click_tab(&mut harness, &t.t(tab.label_id()));
            let texts = painted_text(&harness);
            let tabs: Vec<_> = Tab::ALL.iter().map(|tab| t.t(tab.label_id())).collect();
            let footer = [
                t.t("gui-reload-config"),
                t.t("dialog-choice-cancel"),
                t.t("gui-ok"),
            ];
            // Every label, tab and button is drawn whole, and a label ends
            // before the controls that follow it.
            for text in texts.iter().filter(|text| {
                labels.contains(&text.text)
                    || footer.contains(&text.text)
                    || tabs.contains(&text.text)
            }) {
                assert!(!text.elided, "{:?} is cut", text.text);
                // A label below the panel is painted and clipped; it is reached by
                // scrolling, so only its width is held to the window.
                assert!(
                    text.rect.max.x <= window.max.x,
                    "{:?} is wider than the window",
                    text.text
                );
                if footer.contains(&text.text) || tabs.contains(&text.text) {
                    assert!(
                        window.contains_rect(text.rect),
                        "{:?} is out of the window",
                        text.text
                    );
                }
            }
            let first_control = [Role::TextInput, Role::ComboBox, Role::CheckBox]
                .into_iter()
                .flat_map(|role| harness.query_all_by_role(role))
                .map(|node| node.rect().left())
                .fold(f32::MAX, f32::min);
            for label in &labels {
                // The labels of a tab are drawn in the column before its controls.
                // A label that is scrolled out of the panel is not painted.
                if let Some(text) = texts.iter().find(|text| &text.text == label) {
                    assert!(
                        text.rect.max.x <= first_control,
                        "{label} reaches its control"
                    );
                }
            }
        }
        // The footer is in the window with the panel as high as the room allows.
        let ok = harness.get_by_role_and_label(Role::Button, "OK").rect();
        assert!(window.contains_rect(ok), "{ok:?} is not in the window");
        if screen.height < 500.0 && gui_is_big(&harness) {
            click_tab(&mut harness, &t.t(Tab::Downloads.label_id()));
            let referrer = t.t(F::ReferrerPolicy.label_key());
            let last = harness.get_by_role_and_label(Role::ComboBox, &referrer);
            // The last row is below the panel until it is scrolled to.
            assert!(last.rect().top() > ok.top());
            last.scroll_to_me();
            harness.run();
            let referrer = t.t(F::ReferrerPolicy.label_key());
            let last = harness.get_by_role_and_label(Role::ComboBox, &referrer);
            assert!(last.rect().bottom() <= ok.top());
            assert!(window.contains_rect(harness.get_by_role_and_label(Role::Button, "OK").rect()));
        }
    }
}

#[test]
fn the_controls_keep_clear_of_the_bar_of_a_panel_that_scrolls() {
    // The right edge of the widest text field, from the right edge of the footer
    // that ends at the edge of the dialog's content.
    let from_edge = |screen: Screen, tab: &str| {
        // Larger text, so that the panel is too low for its rows in the small window.
        let gui = Gui {
            font_size: 20,
            ..Gui::default()
        };
        let mut harness = harness(open_world("en").with_gui(gui), screen, None);
        harness.run();
        click_tab(&mut harness, tab);
        let ok = harness.get_by_role_and_label(Role::Button, "OK").rect();
        let field = harness
            .query_all_by_role(Role::TextInput)
            .map(|node| node.rect().right())
            .fold(f32::MIN, f32::max);
        ok.right() - field
    };
    let small = Screen {
        width: 720.0,
        height: 480.0,
        ..PAGE
    };
    // Where the panel fits, the controls reach the edge; where it scrolls, the bar
    // takes its lane and the controls stay 6 points from it.
    let fits = from_edge(PAGE, "Downloads");
    assert!(fits.abs() <= 1.0, "{fits}");
    let scrolls = from_edge(small, "Downloads");
    let bar = dwso::gui::style::tokens::SCROLLBAR_WIDTH + dwso::gui::style::tokens::SPACE_3;
    assert!((scrolls - bar).abs() <= 1.0, "{scrolls}");
}

fn gui_is_big(harness: &Harness<'_, World>) -> bool {
    harness.state().snapshot.gui.font_size > 20
}

#[test]
fn a_font_list_is_searched_by_its_first_letters_and_escape_closes_only_the_list() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    click_tab(&mut harness, "Appearance");
    harness
        .get_by_role_and_label(Role::ComboBox, "Interface font")
        .click();
    harness.run();
    // The list is above the dialog and takes the click on an entry.
    harness.get_by_role_and_label(Role::ListBoxOption, "Segoe UI");
    harness.get_by_role_and_label(Role::ListBoxOption, "Windows default");
    harness.key_press(Key::S);
    harness.run();
    // Letters arrive as text.
    harness
        .input_mut()
        .events
        .push(egui::Event::Text("seg".to_string()));
    harness.run();
    harness.key_press(Key::Escape);
    harness.run();
    assert!(matches!(
        harness.state().state.dialog,
        Some(Dialog::Settings(_))
    ));
    assert!(
        harness
            .query_by_role_and_label(Role::ListBoxOption, "Segoe UI")
            .is_none()
    );
    assert_eq!(settings(&harness).draft().config.gui.font_family, "");

    // Open again, type, and Enter chooses what the letters found.
    harness
        .get_by_role_and_label(Role::ComboBox, "Interface font")
        .click();
    harness.run();
    harness
        .input_mut()
        .events
        .push(egui::Event::Text("segoe UI s".to_string()));
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(
        settings(&harness).draft().config.gui.font_family,
        "Segoe UI Symbol"
    );
    assert!(applications(harness.state()).is_empty());

    // The pointer is the usual way: the list is above the dialog, so a click on
    // an entry reaches it, and a click beside the list only closes it.
    harness
        .get_by_role_and_label(Role::ComboBox, "Interface font")
        .click();
    harness.run();
    harness
        .get_by_role_and_label(Role::ListBoxOption, "Yu Gothic UI")
        .click();
    harness.run();
    assert_eq!(
        settings(&harness).draft().config.gui.font_family,
        "Yu Gothic UI"
    );
    assert!(
        harness
            .query_by_role_and_label(Role::ListBoxOption, "Arial")
            .is_none()
    );
    harness
        .get_by_role_and_label(Role::ComboBox, "Log font")
        .click();
    harness.run();
    harness.get_by_role_and_label(Role::Tab, "General").click();
    harness.run();
    assert_eq!(settings(&harness).tab(), Tab::Appearance);
    assert!(
        harness
            .query_by_role_and_label(Role::ListBoxOption, "Arial")
            .is_none()
    );
    assert_eq!(settings(&harness).draft().config.gui.log_font_family, "");
}

fn open_folders(language: &str) -> Harness<'static, World> {
    let mut harness = harness(open_world(language), PAGE, None);
    harness.run();
    click_tab(
        &mut harness,
        if language == "ja" {
            "フォルダ"
        } else {
            "Folders"
        },
    );
    harness
}

fn choose_folder(harness: &mut Harness<'_, World>, name: &str) {
    harness
        .get_by_role_and_label(Role::ListBoxOption, name)
        .click();
    harness.run();
}

fn draft_folder<'a>(harness: &'a Harness<'_, World>, id: &str) -> &'a dwso::app::config::Folder {
    &settings(harness).draft().config.folders[id]
}

/// The core's answer to a new folder: the config with one more folder.
fn folder_created(id: &str) -> UiEvent {
    let mut config = mock_config();
    config.folders.insert(
        id.to_string(),
        dwso::app::config::Folder {
            name: "New Folder".to_string(),
            save_path: "downloads\\New Folder".into(),
            auto_start_downloads: true,
            prevent_duplicate_url: true,
            ..Default::default()
        },
    );
    UiEvent::FolderCreated {
        id: id.to_string(),
        config: Box::new(config),
        script_files: mock_script_files(),
    }
}

fn every_text<S>(harness: &Harness<'_, S>) -> Vec<String> {
    let mut all: Vec<String> = painted_text(harness)
        .into_iter()
        .flat_map(|text| [text.text, text.shown])
        .collect();
    for node in harness.root().children_recursive() {
        let node = node.accesskit_node();
        all.extend(node.label());
        all.extend(node.value());
    }
    all
}

#[test]
fn the_editor_has_every_field_of_a_folder_and_a_value_is_inherited_until_it_is_changed() {
    use dwso::ui::settings_fields::SettingsField;
    let t = Translator::new("en", None);
    let mut harness = open_folders("en");
    choose_folder(&mut harness, "default");
    let drawn = painted_text(&harness);
    for field in SettingsField::all() {
        let label = t.t(field.label_key());
        assert!(
            drawn.iter().any(|text| text.text == label),
            "the editor has no `{label}`"
        );
    }
    // Its own choice of script files makes it an enabled one, with the list.
    for file in mock_script_files() {
        harness.get_by_role_and_label(Role::CheckBox, &file);
    }
    // The default folder's name and its Delete are locked.
    assert!(
        harness
            .get_by_role_and_label(Role::TextInput, "Name")
            .accesskit_node()
            .is_disabled()
    );

    // Movies sets nothing of its own: it shows the application's limit, and
    // typing a number makes it the folder's own; Inherit goes back.
    choose_folder(&mut harness, "Movies");
    assert_eq!(draft_folder(&harness, "k1").max_concurrent, None);
    let limit = harness.get_by_role_and_label(Role::TextInput, "Max concurrent");
    assert_eq!(limit.value().as_deref(), Some("3"));
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Inherit")
            .is_none()
    );
    type_into(&mut harness, "Max concurrent", "2");
    assert_eq!(draft_folder(&harness, "k1").max_concurrent, Some(2));
    harness
        .get_by_role_and_label(Role::Button, "Inherit")
        .click();
    harness.run();
    assert_eq!(draft_folder(&harness, "k1").max_concurrent, None);
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Inherit")
            .is_none()
    );
    assert!(!settings(&harness).draft().is_changed());
}

fn choose_scripts(harness: &mut Harness<'_, World>, entry: &str) {
    harness
        .get_by_role_and_label(Role::ComboBox, "Scripts")
        .click();
    harness.run();
    harness
        .get_by_role_and_label(Role::ListBoxOption, entry)
        .click();
    harness.run();
}

#[test]
fn a_folder_shows_the_script_files_only_while_it_has_scripts_enabled() {
    let shown = |harness: &Harness<'_, World>| {
        harness
            .query_by_role_and_label(Role::CheckBox, "rename-by-date.js")
            .is_some()
    };
    let scripts = |harness: &Harness<'_, World>| {
        let folder = draft_folder(harness, "k1");
        let files: Vec<_> = folder.script_files.clone().into_iter().flatten().collect();
        (folder.scripts_enabled, files)
    };
    let toggle = |harness: &mut Harness<'_, World>, file: &str| {
        harness.get_by_role_and_label(Role::CheckBox, file).click();
        harness.run();
    };
    let mut harness = open_folders("en");
    choose_folder(&mut harness, "Movies");
    assert!(!shown(&harness), "Movies inherits");
    choose_scripts(&mut harness, "Disabled");
    assert_eq!(scripts(&harness), (Some(false), vec![]));
    assert!(!shown(&harness));
    choose_scripts(&mut harness, "Enabled");
    assert_eq!(scripts(&harness), (Some(true), vec![]));
    assert!(shown(&harness));

    // Only a difference from the application is the folder's own.
    toggle(&mut harness, "rename-by-date.js");
    toggle(&mut harness, "add-referer.js");
    toggle(&mut harness, "add-referer.js");
    assert_eq!(
        scripts(&harness),
        (Some(true), vec![("rename-by-date.js".to_string(), true)])
    );
    // Inherited leaves nothing behind that the hidden list would still hold.
    choose_scripts(&mut harness, "Inherited");
    assert_eq!(scripts(&harness), (None, vec![]));
    assert!(!shown(&harness));
    assert!(!settings(&harness).draft().is_changed());

    // The default folder names a file and not the switch. The list stays when
    // the last file of its own goes.
    choose_folder(&mut harness, "default");
    assert_eq!(draft_folder(&harness, "k3").scripts_enabled, None);
    toggle(&mut harness, "notify-done.js");
    assert_eq!(draft_folder(&harness, "k3").script_files, None);
    assert!(shown(&harness));
}

#[test]
fn many_script_files_scroll_in_a_list_of_three_rows() {
    let files: Vec<String> = (0..20).map(|n| format!("script-{n:02}.js")).collect();
    let mut world = open_world("en");
    world
        .state
        .open_settings(mock_config(), files.clone(), fonts());
    let mut harness = harness_of(world);
    click_tab(&mut harness, "Folders");
    choose_folder(&mut harness, "default");
    let first = harness
        .get_by_role_and_label(Role::CheckBox, &files[0])
        .rect();
    let limit = harness
        .get_by_role_and_label(Role::TextInput, "Max concurrent")
        .rect();
    assert!(
        limit.top() - first.top() < 4.5 * first.height(),
        "the next field is pushed away: {first:?} {limit:?}"
    );
}

#[test]
fn new_keeps_a_changed_name_and_a_new_folder_is_selected_with_its_name_ready_to_type() {
    let mut harness = open_folders("en");
    choose_folder(&mut harness, "Movies");
    type_into(&mut harness, "Name", "Films");
    harness.get_by_role_and_label(Role::Button, "New").click();
    harness.run();
    assert!(
        harness
            .state()
            .out
            .iter()
            .any(|output| matches!(output, Output::Intent(Intent::CreateFolder)))
    );
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    harness.run();
    let draft = settings(&harness).draft();
    // The name that was typed is kept; the new folder is on both sides.
    assert_eq!(draft.config.folders["k1"].name, "Films");
    assert_eq!(draft.original().folders["k1"].name, "Movies");
    assert!(draft.config.folders.contains_key("k4") && draft.original().folders.contains_key("k4"));
    // It is shown, with its name focused and selected, so typing replaces it.
    let name = harness.get_by_role_and_label(Role::TextInput, "Name");
    assert_eq!(name.value().as_deref(), Some("New Folder"));
    assert!(name.is_focused());
    harness.key_press(Key::A);
    harness
        .get_by_role_and_label(Role::TextInput, "Name")
        .type_text("Music 2");
    harness.run();
    assert_eq!(draft_folder(&harness, "k4").name, "Music 2");
    // Only the folder that was typed in is a difference, besides the rename.
    let [(original, draft)] = [(
        settings(&harness).draft().original().clone(),
        settings(&harness).draft().config.clone(),
    )];
    let commands = dwso::ui::settings_diff::settings_commands(&original, &draft);
    assert_eq!(commands.len(), 2, "{commands:?}");

    // From the toolbar the dialog is closed: it opens on the new folder, and
    // only when the window asked for it. Another dialog is not replaced.
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness_of(world);
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    assert!(harness.state().state.dialog.is_none());
    harness
        .get_by_role_and_label(Role::Button, "New folder")
        .click();
    harness.run();
    assert!(
        harness
            .state()
            .out
            .iter()
            .any(|output| matches!(output, Output::Intent(Intent::CreateFolder)))
    );
    harness
        .get_by_role_and_label(Role::Button, "Add download")
        .click();
    harness.run();
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    assert!(matches!(harness.state().state.dialog, Some(Dialog::Add(_))));
    harness.key_press(Key::Escape);
    harness.run();
    harness
        .get_by_role_and_label(Role::Button, "New folder")
        .click();
    harness.run();
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    harness.run();
    assert_eq!(settings(&harness).tab(), Tab::Folders);
    let name = harness.get_by_role_and_label(Role::TextInput, "Name");
    assert_eq!(name.value().as_deref(), Some("New Folder"));
    assert!(name.is_focused());
}

fn harness_of(world: World) -> Harness<'static, World> {
    let mut harness = harness(world, PAGE, None);
    harness.run();
    harness
}

#[test]
fn a_delete_asks_first_cancel_is_the_default_and_a_deleted_folder_leaves_no_command() {
    let mut harness = open_folders("en");
    // The default folder cannot be deleted.
    choose_folder(&mut harness, "default");
    assert!(
        harness
            .get_all_by_role_and_label(Role::Button, "Delete")
            .last()
            .expect("Delete")
            .accesskit_node()
            .is_disabled()
    );
    choose_folder(&mut harness, "Music");
    type_into(&mut harness, "Name", "Tunes");
    let deletes = |harness: &Harness<'_, World>| {
        harness
            .state()
            .out
            .iter()
            .filter(|output| matches!(output, Output::Intent(Intent::DeleteFolder(_))))
            .count()
    };

    // Delete asks. Enter is Cancel's: nothing is sent and the dialog stays.
    click_last_button(&mut harness, "Delete");
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Delete folder 'Music'?"),
        "the question names the folder as it is in the config"
    );
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(deletes(&harness), 0);
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Delete folder")
            .is_none()
    );
    // Escape on the question closes the question, not the settings.
    click_last_button(&mut harness, "Delete");
    harness.key_press(Key::Escape);
    harness.run();
    assert!(matches!(
        harness.state().state.dialog,
        Some(Dialog::Settings(_))
    ));
    assert_eq!(deletes(&harness), 0);

    // The button of the question sends the request, and the folder stays until
    // the core says it is gone.
    click_last_button(&mut harness, "Delete");
    click_last_button(&mut harness, "Delete folder");
    assert_eq!(deletes(&harness), 1);
    assert!(matches!(
        harness.state().out.last(),
        Some(Output::Intent(Intent::DeleteFolder(id))) if id == "k2"
    ));
    assert!(draft_folder(&harness, "k2").name == "Tunes");
    harness
        .state_mut()
        .state
        .on_event(UiEvent::FolderDeleted("k2".to_string()), &mut Vec::new());
    harness.run();
    assert!(!settings(&harness).draft().config.folders.contains_key("k2"));
    assert!(
        !settings(&harness)
            .draft()
            .original()
            .folders
            .contains_key("k2")
    );
    assert!(!settings(&harness).draft().is_changed());

    // OK sends no command for the folder that is gone.
    click_tab(&mut harness, "General");
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
    press_ok(&mut harness);
    let [(original, draft)] = applications(harness.state())[..] else {
        panic!("one request is expected");
    };
    let commands = dwso::ui::settings_diff::settings_commands(original, draft);
    assert_eq!(commands.len(), 1, "{commands:?}");
    assert!(draft.folders.keys().all(|id| id != "k2"));
}

#[test]
fn the_scripts_tab_switches_files_and_reloads_the_list_with_the_config() {
    let mut harness = harness_of(open_world("en"));
    click_tab(&mut harness, "Scripts");
    // The switch is the one setting that needs a restart on this tab.
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Scripts (3 files)")
    );
    harness
        .get_by_role_and_label(Role::CheckBox, "rename-by-date.js")
        .click();
    harness.run();
    let draft = settings(&harness).draft();
    assert!(draft.config.scripts.files["rename-by-date.js"]);
    harness
        .get_by_role_and_label(Role::CheckBox, "rename-by-date.js")
        .click();
    harness.run();
    // Off again: the same as the config had.
    assert!(!settings(&harness).draft().is_changed());
    harness
        .get_by_role_and_label(Role::CheckBox, "Scripts enabled")
        .click();
    harness.run();
    assert!(settings(&harness).draft().is_changed());
    assert!(!settings(&harness).draft().config.scripts.enabled);

    // Reload scripts asks the core for the files again, with the config, so that
    // a file that was added shows up.
    harness
        .get_by_role_and_label(Role::Button, "Reload scripts")
        .click();
    harness.run();
    let asked: Vec<_> = harness
        .state()
        .out
        .iter()
        .filter_map(|output| match output {
            Output::Intent(intent @ (Intent::ReloadScripts | Intent::OpenSettings)) => Some(intent),
            _ => None,
        })
        .collect();
    assert!(matches!(
        asked[..],
        [Intent::ReloadScripts, Intent::OpenSettings]
    ));
    let mut files = mock_script_files();
    files.push("new-script.js".to_string());
    harness.state_mut().state.on_event(
        UiEvent::Settings {
            config: Box::new(mock_config()),
            script_files: files,
        },
        &mut Vec::new(),
    );
    harness.run();
    harness.get_by_role_and_label(Role::CheckBox, "new-script.js");
    // The switch that was changed stays.
    assert!(!settings(&harness).draft().config.scripts.enabled);
}

#[test]
fn a_refusal_of_a_folder_shows_its_text_at_the_field_of_that_folder() {
    use dwso::ui::settings_fields::SettingsField;
    let mut harness = open_folders("en");
    // The list shows Movies; the refusal is of the limit of the default folder.
    let error = SettingsError {
        error: CommandError::ValidationFailed {
            error: "limit above the total".to_string(),
        },
        target: Some(SettingsTarget::Folder(
            "k3".to_string(),
            SettingsField::FolderMaxConcurrent,
        )),
    };
    click_tab(&mut harness, "General");
    type_into_skip_preview(&mut harness);
    press_ok(&mut harness);
    let world = harness.state_mut();
    let event = answer(world, Err(error));
    world.state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(settings(&harness).tab(), Tab::Folders);
    let message = painted_text(&harness)
        .into_iter()
        .find(|text| text.text.contains("limit above the total"))
        .expect("the text is drawn");
    // It is under the limit of the default folder, which the editor now shows.
    let limit = harness
        .get_by_role_and_label(Role::TextInput, "Max concurrent")
        .rect();
    assert_eq!(limit.height().round(), 29.0);
    assert!(message.rect.top() >= limit.bottom());
    assert_eq!(draft_folder(&harness, "k3").name, "default");
}

fn type_into_skip_preview(harness: &mut Harness<'_, World>) {
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
}

#[test]
fn header_values_of_a_folder_are_masked_in_text_tooltip_and_name() {
    let long_name = format!("X-Auth-Token-{}", "n".repeat(120));
    let mut config = mock_config();
    let headers = &mut config
        .folders
        .get_mut("k3")
        .expect("default")
        .default_headers;
    headers.insert(
        "Authorization".to_string(),
        "Bearer 5c1e0d9a77b3".to_string(),
    );
    headers.insert(long_name.clone(), "kkkkkkkkkkkk".to_string());
    let mut world = open_world("en");
    world
        .state
        .open_settings(config, mock_script_files(), fonts());
    let mut harness = harness_of(world);
    click_tab(&mut harness, "Folders");
    choose_folder(&mut harness, "default");

    let lines: Vec<_> = painted_text(&harness)
        .into_iter()
        .filter(|text| text.text == "<redacted>")
        .collect();
    assert_eq!(lines.len(), 3, "Authorization, Cookie and the long name");
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "en-US"),
        "a header that is no secret is shown"
    );
    let secrets = [gui_fixture::COOKIE_SECRET, "5c1e0d9a77b3", "kkkkkkkkkkkk"];
    // The pointer on each line gives its tooltip a chance.
    let rows: Vec<egui::Rect> = painted_text(&harness)
        .iter()
        .filter(|text| text.text == "<redacted>" || text.text.starts_with("X-Auth-Token"))
        .map(|text| text.rect)
        .collect();
    for rect in rows {
        harness.hover_at(rect.center());
        harness.run_steps(40);
        let all = every_text(&harness);
        for secret in secrets {
            assert!(
                all.iter().all(|text| !text.contains(secret)),
                "{secret} is drawn"
            );
        }
    }
}

// ---------------------------------------------------------------------------
// What a request of OK does in each state of the dialog.
// ---------------------------------------------------------------------------

fn refusal(text: &str, target: Option<SettingsTarget>) -> SettingsError {
    SettingsError {
        error: CommandError::ValidationFailed {
            error: text.to_string(),
        },
        target,
    }
}

fn reply(request: u64, result: Result<(), SettingsError>) -> UiEvent {
    UiEvent::SettingsApplied { request, result }
}

/// The dialog with 5 typed into Retry count, which the config has as 3, and
/// OK pressed as the state says.
fn in_state(state: &str) -> Harness<'static, World> {
    let mut harness = harness_of(open_world("en"));
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Retry count", "5");
    match state {
        "none" => {}
        "waiting" => press_ok(&mut harness),
        "unlocked" => {
            press_ok(&mut harness);
            harness.run_steps(50);
        }
        "refused" => {
            press_ok(&mut harness);
            let event = reply(1, Err(refusal("refused", None)));
            harness.state_mut().state.on_event(event, &mut Vec::new());
            harness.run();
        }
        other => panic!("no state {other}"),
    }
    harness
}

/// What the window shows of the dialog and the status bar, in one line.
fn picture(harness: &Harness<'_, World>) -> String {
    let world = harness.state();
    let notice = match &world.state.notice {
        None => "none",
        Some(notice) if notice.is_error() => "error",
        Some(_) => "info",
    };
    let sent = request_numbers(world).len();
    // The text of the refusal that the test sent last, wherever it is shown.
    let text = if painted_text(harness)
        .iter()
        .any(|text| text.text.contains("refused now") || text.text.contains(": foreign"))
    {
        " text=shown"
    } else {
        ""
    };
    match &world.state.dialog {
        Some(Dialog::Settings(settings)) => {
            let draft = settings.draft();
            format!(
                "open applying={} retry={} original={} folders={}/{} sent={sent} notice={notice}{text}",
                settings.is_applying(),
                draft.config.download.retry_count,
                draft.original().download.retry_count,
                draft.config.folders.len(),
                draft.original().folders.len(),
            )
        }
        _ => format!("closed sent={sent} notice={notice}{text}"),
    }
}

#[test]
fn every_event_is_taken_in_every_state_of_a_request() {
    let hide = |harness: &mut Harness<'_, World>| {
        let world = harness.state_mut();
        world.snapshot.gui.on_close = "tray".to_string();
        world
            .state
            .request_close(CloseSource::WindowButton, &world.snapshot, true);
        harness.run();
    };
    // One row for each event: what it gives in the states none (nothing was
    // sent), waiting, unlocked (the wait is over, the dialog is open and the
    // answer still counts) and refused (answered with a refusal).
    let rows: [(&str, [&str; 4]); 13] = [
        (
            "ok answer",
            [
                "open applying=false retry=5 original=3 folders=3/3 sent=0 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none",
            ],
        ),
        (
            "refusal",
            [
                "open applying=false retry=5 original=3 folders=3/3 sent=0 notice=none text=shown",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
            ],
        ),
        (
            "settings after a reload",
            [
                "open applying=false retry=5 original=3 folders=3/3 sent=0 notice=none",
                "open applying=true retry=5 original=3 folders=3/3 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none",
            ],
        ),
        (
            "folder created",
            [
                "open applying=false retry=5 original=3 folders=4/4 sent=0 notice=none",
                "open applying=true retry=5 original=3 folders=4/4 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=4/4 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=4/4 sent=1 notice=none",
            ],
        ),
        (
            "folder deleted",
            [
                "open applying=false retry=5 original=3 folders=2/2 sent=0 notice=none",
                "open applying=true retry=5 original=3 folders=2/2 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=2/2 sent=1 notice=none",
                "open applying=false retry=5 original=3 folders=2/2 sent=1 notice=none",
            ],
        ),
        (
            "cancel",
            [
                "closed sent=0 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
            ],
        ),
        (
            "cancel, then refusal",
            [
                "closed sent=0 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
            ],
        ),
        (
            "cancel, then ok answer",
            [
                "closed sent=0 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
            ],
        ),
        (
            "second ok",
            [
                "open applying=true retry=5 original=3 folders=3/3 sent=1 notice=none",
                "open applying=true retry=5 original=3 folders=3/3 sent=1 notice=none",
                "open applying=true retry=5 original=3 folders=3/3 sent=2 notice=none",
                "open applying=true retry=5 original=3 folders=3/3 sent=2 notice=none",
            ],
        ),
        (
            "window closed",
            [
                "closed sent=0 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
            ],
        ),
        (
            "window closed, then refusal",
            [
                "closed sent=0 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
                "closed sent=1 notice=error text=shown",
            ],
        ),
        (
            "window closed, then ok answer",
            [
                "closed sent=0 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
                "closed sent=1 notice=none",
            ],
        ),
        (
            "answer of another dialog's request",
            [
                "open applying=false retry=5 original=3 folders=3/3 sent=0 notice=none text=shown",
                "open applying=true retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
                "open applying=false retry=5 original=3 folders=3/3 sent=1 notice=none text=shown",
            ],
        ),
    ];
    let mut wrong = Vec::new();
    for (event, wanted) in rows {
        for (state, wanted) in ["none", "waiting", "unlocked", "refused"]
            .iter()
            .zip(wanted)
        {
            let mut harness = in_state(state);
            // The number of the request that was sent, or the one that the next
            // would get.
            let request = request_numbers(harness.state())
                .last()
                .copied()
                .unwrap_or(1);
            let refused = || reply(request, Err(refusal("refused now", None)));
            let ok = || reply(request, Ok(()));
            match event {
                "ok answer" => harness.state_mut().state.on_event(ok(), &mut Vec::new()),
                "refusal" => harness
                    .state_mut()
                    .state
                    .on_event(refused(), &mut Vec::new()),
                "settings after a reload" => {
                    let config = changed_elsewhere(|c| c.download.user_agent = "elsewhere".into());
                    let event = UiEvent::Settings {
                        config: Box::new(config),
                        script_files: mock_script_files(),
                    };
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                "folder created" => {
                    let event = folder_created("k4");
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                "folder deleted" => {
                    let event = UiEvent::FolderDeleted("k2".to_string());
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                "cancel" => click_last_button(&mut harness, "Cancel"),
                "cancel, then refusal" | "cancel, then ok answer" => {
                    click_last_button(&mut harness, "Cancel");
                    let event = if event.ends_with("refusal") {
                        refused()
                    } else {
                        ok()
                    };
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                "second ok" => press_ok(&mut harness),
                "window closed" => hide(&mut harness),
                "window closed, then refusal" | "window closed, then ok answer" => {
                    hide(&mut harness);
                    let event = if event.ends_with("refusal") {
                        refused()
                    } else {
                        ok()
                    };
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                "answer of another dialog's request" => {
                    // A number that no OK of this dialog sent.
                    let event = reply(request + 100, Err(refusal("foreign", None)));
                    harness.state_mut().state.on_event(event, &mut Vec::new());
                }
                other => panic!("no event {other}"),
            }
            harness.run();
            let shown = picture(&harness);
            if shown != *wanted {
                wrong.push(format!(
                    "{event} / {state}:\n  got    {shown}\n  wanted {wanted}"
                ));
            }
        }
    }
    assert!(wrong.is_empty(), "{}", wrong.join("\n"));
}

#[test]
fn the_answer_to_the_first_ok_does_not_end_the_dialog_of_the_second_and_its_refusal_is_shown() {
    let mut harness = in_state("unlocked");
    // "Press OK again": nothing changed, and it sends the request once more.
    press_ok(&mut harness);
    assert_eq!(request_numbers(harness.state()), [1, 2]);

    // The first answer comes late and is good: the second is still out.
    let event = reply(1, Ok(()));
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert!(matches!(
        harness.state().state.dialog,
        Some(Dialog::Settings(_))
    ));
    assert!(settings(&harness).is_applying());

    // The refusal of the second one is at its field, and not lost.
    let event = reply(
        2,
        Err(refusal(
            "limits do not fit",
            Some(SettingsTarget::App(ApplicationSettingsField::RetryCount)),
        )),
    );
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert!(!settings(&harness).is_applying());
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text.contains("limits do not fit"))
    );
}

#[test]
fn a_refusal_after_cancel_is_in_the_status_bar() {
    let mut harness = in_state("waiting");
    click_last_button(&mut harness, "Cancel");
    assert!(harness.state().state.dialog.is_none());
    let event = reply(1, Err(refusal("the limits do not fit", None)));
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text.contains("the limits do not fit")),
        "the refusal is not shown anywhere"
    );
}

#[test]
fn a_value_put_back_after_the_unlock_is_still_a_difference_when_the_answer_comes() {
    // Sent as 5; put back to the 3 that the config had; then the answer.
    let mut harness = in_state("unlocked");
    type_into(&mut harness, "Retry count", "3");
    let event = reply(1, Ok(()));
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert!(
        matches!(harness.state().state.dialog, Some(Dialog::Settings(_))),
        "what the user put back was taken for unchanged and the dialog closed"
    );
    let draft = settings(&harness).draft();
    assert_eq!(draft.config.download.retry_count, 3);
    assert_eq!(draft.original().download.retry_count, 5);
    assert!(draft.is_changed());
    // OK sends the difference from what the core has now.
    press_ok(&mut harness);
    let [_, (original, draft)] = applications(harness.state())[..] else {
        panic!("a second request is expected");
    };
    let commands = settings_commands(original, draft);
    assert!(
        matches!(
            commands[..],
            [dwso::ui::commands::Command::UpdateRetryCount { value: 3 }]
        ),
        "{commands:?}"
    );

    // OK before the answer: the value is back at the config's, but the core
    // may have set 5 already, so the request must put 3 back.
    let mut harness = in_state("unlocked");
    type_into(&mut harness, "Retry count", "3");
    press_ok(&mut harness);
    assert!(
        matches!(harness.state().state.dialog, Some(Dialog::Settings(_))),
        "OK closed the dialog while the request for 5 was out"
    );
    let [_, (original, draft)] = applications(harness.state())[..] else {
        panic!("a second request is expected");
    };
    let commands = settings_commands(original, draft);
    assert!(
        matches!(
            commands[..],
            [dwso::ui::commands::Command::UpdateRetryCount { value: 3 }]
        ),
        "{commands:?}"
    );
}

#[test]
fn an_ok_answer_after_a_reload_a_new_folder_and_a_deleted_one_leaves_no_false_difference() {
    let mut harness = in_state("waiting");
    // Behind the request in the core's queue: a new folder, a deleted one, and
    // a config that has the request's value and a change from elsewhere.
    let events = [
        folder_created("k4"),
        UiEvent::FolderDeleted("k2".to_string()),
        UiEvent::Settings {
            config: Box::new(changed_elsewhere(|config| {
                config.download.retry_count = 5;
                config.download.user_agent = "elsewhere".to_string();
                config.folders.insert(
                    "k4".to_string(),
                    dwso::app::config::Folder {
                        name: "New Folder".to_string(),
                        ..Default::default()
                    },
                );
                config.folders.remove("k2");
            })),
            script_files: mock_script_files(),
        },
    ];
    for event in events {
        harness.state_mut().state.on_event(event, &mut Vec::new());
    }
    harness.run();
    // The dialog took in what the core said, and kept the user's 5.
    assert_eq!(settings(&harness).draft().config.download.retry_count, 5);
    harness
        .state_mut()
        .state
        .on_event(reply(1, Ok(())), &mut Vec::new());
    harness.run();
    assert!(
        harness.state().state.dialog.is_none(),
        "the answer left a difference that nobody made: {}",
        picture(&harness)
    );
}

// ---------------------------------------------------------------------------
// Enter in a dialog.
// ---------------------------------------------------------------------------

/// The dialog with its check box changed, so that OK would send a request, and
/// nothing has the keyboard focus.
fn changed_without_focus() -> Harness<'static, World> {
    let mut harness = harness_of(open_world("en"));
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
    let ctx = harness.ctx.clone();
    ctx.memory_mut(|memory| {
        if let Some(id) = memory.focused() {
            memory.surrender_focus(id);
        }
    });
    harness.run();
    harness
}

fn focus_and_enter(harness: &mut Harness<'_, World>, role: Role, name: &str) {
    harness.get_by_role_and_label(role, name).focus();
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
}

#[test]
fn enter_belongs_to_the_focused_button_tab_check_box_or_select_and_runs_the_default_elsewhere() {
    // A tab takes its Enter and shows its panel.
    let mut harness = changed_without_focus();
    focus_and_enter(&mut harness, Role::Tab, "Downloads");
    assert_eq!(settings(&harness).tab(), Tab::Downloads);
    assert!(applications(harness.state()).is_empty());

    // A check box toggles.
    let mut harness = changed_without_focus();
    assert!(settings(&harness).draft().is_changed());
    focus_and_enter(&mut harness, Role::CheckBox, "Skip download preview");
    assert!(!settings(&harness).draft().is_changed());
    assert!(applications(harness.state()).is_empty());

    // A select opens its list.
    let mut harness = changed_without_focus();
    focus_and_enter(&mut harness, Role::ComboBox, "Language");
    assert!(
        harness
            .query_by_role_and_label(Role::ListBoxOption, "日本語")
            .is_some(),
        "the list of the select is not open"
    );
    assert!(applications(harness.state()).is_empty());

    // Cancel cancels, and OK is not run in its place.
    let mut harness = changed_without_focus();
    focus_and_enter(&mut harness, Role::Button, "Cancel");
    assert!(harness.state().state.dialog.is_none());
    assert!(applications(harness.state()).is_empty());

    // A button of the form takes it: New asks for a folder, and sends no OK.
    let mut harness = changed_without_focus();
    click_tab(&mut harness, "Folders");
    focus_and_enter(&mut harness, Role::Button, "New");
    assert!(
        harness
            .state()
            .out
            .iter()
            .any(|output| matches!(output, Output::Intent(Intent::CreateFolder)))
    );
    assert!(applications(harness.state()).is_empty());

    // In a text field, and with no focus, Enter is the default: OK.
    let mut harness = changed_without_focus();
    click_tab(&mut harness, "Downloads");
    harness
        .get_by_role_and_label(Role::TextInput, "User agent")
        .click();
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(applications(harness.state()).len(), 1, "text field");
    let mut harness = changed_without_focus();
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(applications(harness.state()).len(), 1, "no focus");

    // Text that an input method commits with Enter is the input method's.
    let mut harness = changed_without_focus();
    click_tab(&mut harness, "Downloads");
    harness
        .get_by_role_and_label(Role::TextInput, "User agent")
        .click();
    harness.run();
    harness.event(egui::Event::Ime(egui::ImeEvent::Preedit {
        text: "あ".to_string(),
        active_range_chars: None,
    }));
    harness.run();
    harness.event(egui::Event::Ime(egui::ImeEvent::Commit("あ".to_string())));
    harness.key_press(Key::Enter);
    harness.run();
    assert!(applications(harness.state()).is_empty(), "IME commit");
}

#[test]
fn the_questions_keep_their_default_and_a_focused_button_answers_for_itself() {
    // The question of a delete: Cancel is the default.
    let mut harness = open_folders("en");
    choose_folder(&mut harness, "Music");
    click_last_button(&mut harness, "Delete");
    harness.key_press(Key::Enter);
    harness.run();
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Delete folder")
            .is_none(),
        "Enter on the question did not cancel it"
    );
    assert!(
        !harness
            .state()
            .out
            .iter()
            .any(|output| matches!(output, Output::Intent(Intent::DeleteFolder(_))))
    );

    // Enter on the Delete button of the folder asks, and only asks: the
    // same key must not answer the question that it opens. The next one does.
    harness
        .get_all_by_role_and_label(Role::Button, "Delete")
        .last()
        .expect("Delete")
        .focus();
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Delete folder")
            .is_some(),
        "the question is not open"
    );
    harness.key_press(Key::Enter);
    harness.run();
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Delete folder")
            .is_none(),
        "the second Enter did not cancel"
    );

    // The focused Delete folder button of the question deletes.
    click_last_button(&mut harness, "Delete");
    harness
        .get_by_role_and_label(Role::Button, "Delete folder")
        .focus();
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    assert!(matches!(
        harness.state().out.last(),
        Some(Output::Intent(Intent::DeleteFolder(id))) if id == "k2"
    ));
}

#[test]
fn enter_in_the_add_dialog_runs_add_only_from_a_field_and_a_focused_cancel_cancels() {
    let mut harness = harness_of(World::new(mock()));
    let open = |harness: &mut Harness<'_, World>| {
        harness
            .get_by_role_and_label(Role::Button, "Add download")
            .click();
        harness.run();
        harness
            .get_by_role_and_label(Role::TextInput, "URL")
            .type_text("https://example.com/a.bin");
        harness.run();
    };
    let sends = |harness: &Harness<'_, World>| {
        harness
            .state()
            .out
            .iter()
            .filter(|output| {
                matches!(
                    output,
                    Output::Intent(Intent::Add { .. } | Intent::Preview { .. })
                )
            })
            .count()
    };
    open(&mut harness);
    focus_and_enter(&mut harness, Role::Button, "Cancel");
    assert!(harness.state().state.dialog.is_none());
    assert_eq!(sends(&harness), 0, "Enter on Cancel added the download");

    open(&mut harness);
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(sends(&harness), 1, "Enter in the field is the default");
}

// ---------------------------------------------------------------------------
// Where a refusal puts the user.
// ---------------------------------------------------------------------------

#[test]
fn a_wrong_number_in_a_folder_that_is_not_shown_selects_that_folder_and_focuses_the_box() {
    let mut harness = open_folders("en");
    choose_folder(&mut harness, "Music");
    type_into(&mut harness, "Max concurrent", "abc");
    choose_folder(&mut harness, "Movies");
    assert_eq!(
        harness
            .get_by_role_and_label(Role::TextInput, "Name")
            .value()
            .as_deref(),
        Some("Movies")
    );
    // The focus is in another box than the one that is wrong, or in none.
    press_ok(&mut harness);
    assert!(applications(harness.state()).is_empty());
    harness.run();
    let name = harness.get_by_role_and_label(Role::TextInput, "Name");
    assert_eq!(
        name.value().as_deref(),
        Some("Music"),
        "the editor does not show the folder with the wrong number"
    );
    let limit = harness.get_by_role_and_label(Role::TextInput, "Max concurrent");
    assert_eq!(limit.value().as_deref(), Some("abc"));
    assert!(
        limit.is_focused(),
        "the box with the wrong number has no focus"
    );
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Invalid number: 'abc'. Enter a whole number."),
        "the message is not shown at the box"
    );
}

#[test]
fn the_field_of_a_refusal_has_the_keyboard_focus() {
    use dwso::ui::settings_fields::SettingsField;
    // (the tab to start from, the target of the refusal, the role and the name
    // of the control that gets the focus)
    let cases = [
        (
            "Downloads",
            SettingsTarget::App(ApplicationSettingsField::MaxActiveFolders),
            Role::TextInput,
            "Max active folders",
        ),
        (
            "Downloads",
            SettingsTarget::App(ApplicationSettingsField::UserAgent),
            Role::TextInput,
            "User agent",
        ),
        (
            "General",
            SettingsTarget::App(ApplicationSettingsField::Language),
            Role::ComboBox,
            "Language",
        ),
        (
            "General",
            SettingsTarget::App(ApplicationSettingsField::SkipDownloadPreview),
            Role::CheckBox,
            "Skip download preview",
        ),
        (
            "Folders",
            SettingsTarget::Folder("k2".to_string(), SettingsField::FolderName),
            Role::TextInput,
            "Name",
        ),
        (
            "Folders",
            SettingsTarget::Folder("k2".to_string(), SettingsField::FolderMaxConcurrent),
            Role::TextInput,
            "Max concurrent",
        ),
        (
            "Folders",
            SettingsTarget::Folder("k2".to_string(), SettingsField::FolderAutoStart),
            Role::CheckBox,
            "Auto-start downloads",
        ),
    ];
    for (tab, target, role, name) in cases {
        let mut harness = harness_of(open_world("en"));
        click_tab(&mut harness, "Downloads");
        type_into(&mut harness, "Retry count", "7");
        click_tab(&mut harness, tab);
        press_ok(&mut harness);
        let event = answer(
            harness.state(),
            Err(refusal("not accepted", Some(target.clone()))),
        );
        harness.state_mut().state.on_event(event, &mut Vec::new());
        harness.run();
        harness.run();
        let nodes = harness.get_all_by_role_and_label(role, name);
        assert!(
            nodes.last().is_some_and(|node| node.is_focused()),
            "{target:?}: `{name}` has no focus"
        );
    }
}

#[test]
fn a_dialog_that_was_closed_is_not_brought_back_by_an_answer_that_nobody_waits_for() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness_of(world);
    // New folder, and Settings before the core has answered either.
    harness
        .get_by_role_and_label(Role::Button, "New folder")
        .click();
    harness.run();
    harness
        .get_by_role_and_label(Role::Button, "Settings")
        .click();
    harness.run();
    assert!(harness.state().state.dialog.is_none());

    // The new folder opens the dialog; the answer to Settings finds it open.
    let settings_answer = || UiEvent::Settings {
        config: Box::new(mock_config()),
        script_files: mock_script_files(),
    };
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    harness
        .state_mut()
        .state
        .on_event(settings_answer(), &mut Vec::new());
    harness.run();
    assert!(matches!(
        harness.state().state.dialog,
        Some(Dialog::Settings(_))
    ));
    click_last_button(&mut harness, "Cancel");
    assert!(harness.state().state.dialog.is_none());

    // What comes after that, a reload's answer for instance, opens nothing.
    harness
        .state_mut()
        .state
        .on_event(settings_answer(), &mut Vec::new());
    harness.run();
    assert!(
        harness.state().state.dialog.is_none(),
        "the answer of a request that was made long ago brought the dialog back"
    );
}

// ---------------------------------------------------------------------------
// The list of folders.
// ---------------------------------------------------------------------------

/// The config of the mock with 40 more folders, so that the list of folders
/// scrolls. They sort before the mock's, as "Folder 01" and so on.
fn config_with_many_folders() -> Config {
    let mut config = mock_config();
    for n in 1..=40 {
        config.folders.insert(
            format!("f{n:02}"),
            dwso::app::config::Folder {
                name: format!("Folder {n:02}"),
                ..Default::default()
            },
        );
    }
    config
}

fn many_folders() -> Harness<'static, World> {
    let mut world = open_world("en");
    world
        .state
        .open_settings(config_with_many_folders(), mock_script_files(), fonts());
    let mut harness = harness_of(world);
    click_tab(&mut harness, "Folders");
    harness
}

/// Whether the row of the list that has this name is between the tabs and the
/// buttons under the list.
fn row_in_view(harness: &Harness<'_, World>, name: &str) -> bool {
    let row = harness
        .get_by_role_and_label(Role::ListBoxOption, name)
        .rect();
    let top = harness.get_by_role_and_label(Role::Tab, "Folders").rect();
    let bottom = harness.get_by_role_and_label(Role::Button, "New").rect();
    row.top() >= top.bottom() && row.bottom() <= bottom.top()
}

#[test]
fn the_list_of_folders_scrolls_to_the_selected_folder_and_has_the_arrow_keys() {
    let mut harness = many_folders();
    assert!(row_in_view(&harness, "Folder 01"));
    assert!(
        !row_in_view(&harness, "default"),
        "the list does not scroll"
    );

    // A new folder is selected, and far down.
    let mut config = config_with_many_folders();
    config.folders.insert(
        "k4".to_string(),
        dwso::app::config::Folder {
            name: "New Folder".to_string(),
            ..Default::default()
        },
    );
    let event = UiEvent::FolderCreated {
        id: "k4".to_string(),
        config: Box::new(config),
        script_files: mock_script_files(),
    };
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert!(
        row_in_view(&harness, "New Folder"),
        "the selected folder is not in view"
    );

    // Tab reaches the list.
    harness.get_by_role_and_label(Role::Tab, "Folders").focus();
    harness.run();
    let mut presses = 0;
    while harness
        .query_by_role_and_label(Role::ListBox, "Folders")
        .is_none_or(|list| !list.is_focused())
    {
        presses += 1;
        assert!(presses < 30, "Tab does not reach the list of folders");
        harness.key_press(Key::Tab);
        harness.run();
    }
    let name = |harness: &Harness<'_, World>| {
        harness
            .get_by_role_and_label(Role::TextInput, "Name")
            .value()
            .unwrap_or_default()
    };
    assert_eq!(name(&harness), "New Folder");

    // Down and Up change the folder, and the list follows it.
    harness.key_press(Key::ArrowDown);
    harness.run();
    assert_eq!(name(&harness), "default");
    assert!(row_in_view(&harness, "default"));
    harness.key_press(Key::ArrowDown);
    harness.run();
    assert_eq!(name(&harness), "default", "the last folder has no next one");
    for expected in ["New Folder", "Music", "Movies", "Folder 40"] {
        harness.key_press(Key::ArrowUp);
        harness.run();
        assert_eq!(name(&harness), expected);
        assert!(row_in_view(&harness, expected));
    }
    // The arrow keys did not change the draft.
    assert!(!settings(&harness).draft().is_changed());

    // In a text field they are the field's: the folder stays.
    harness
        .get_by_role_and_label(Role::TextInput, "Save path")
        .click();
    harness.run();
    harness.key_press(Key::ArrowDown);
    harness.key_press(Key::ArrowUp);
    harness.run();
    assert_eq!(name(&harness), "Folder 40");

    // A refusal of a folder far down shows it.
    let error = refusal(
        "not accepted",
        Some(SettingsTarget::Folder(
            "f02".to_string(),
            dwso::ui::settings_fields::SettingsField::FolderSavePath,
        )),
    );
    click_tab(&mut harness, "General");
    type_into_skip_preview(&mut harness);
    press_ok(&mut harness);
    let event = answer(harness.state(), Err(error));
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(name(&harness), "Folder 02");
    assert!(row_in_view(&harness, "Folder 02"));
}

#[test]
fn the_policy_and_the_text_of_the_referrer_follow_the_core_unless_the_draft_changed_them() {
    use dwso::app::referrer::{Referrer, ReferrerPolicy};
    use dwso::gui::settings::draft::Draft;
    let referrer = |policy, custom: &str| Referrer {
        policy,
        custom: custom.to_string(),
    };
    let mut opened = mock_config();
    opened.download.referrer = referrer(ReferrerPolicy::Custom, "https://a.example/");

    // The draft changed the text. Elsewhere the policy changed.
    let mut draft = Draft::new(opened.clone());
    draft.config_mut().download.referrer.custom = "https://b.example/".to_string();
    let mut incoming = opened.clone();
    incoming.download.referrer.policy = ReferrerPolicy::SameAsUrl;
    draft.rebase(incoming.clone());
    assert_eq!(
        draft.config.download.referrer,
        referrer(ReferrerPolicy::SameAsUrl, "https://b.example/"),
        "the draft wrote the old policy back"
    );
    assert_eq!(
        draft.original().download.referrer,
        incoming.download.referrer
    );

    // The draft changed the policy. Elsewhere the text changed.
    let mut draft = Draft::new(opened.clone());
    draft.config_mut().download.referrer.policy = ReferrerPolicy::UrlOrigin;
    let mut incoming = opened.clone();
    incoming.download.referrer.custom = "https://c.example/".to_string();
    draft.rebase(incoming);
    assert_eq!(
        draft.config.download.referrer,
        referrer(ReferrerPolicy::UrlOrigin, "https://c.example/")
    );
}

#[test]
fn a_long_script_name_is_cut_in_its_label_and_does_not_widen_the_column() {
    let long = format!("{}.js", "x".repeat(200));
    let with_long = |tab: &str| {
        let mut files = mock_script_files();
        files.push(long.clone());
        let mut world = open_world("en");
        world.state.open_settings(mock_config(), files, fonts());
        let mut harness = harness_of(world);
        click_tab(&mut harness, tab);
        if tab == "Folders" {
            choose_folder(&mut harness, "default");
        }
        harness
    };
    let card_right = |harness: &Harness<'_, World>| {
        harness
            .get_by_role_and_label(Role::Button, "OK")
            .rect()
            .right()
    };

    // The folder editor: the name is cut inside the list, which is as wide as
    // the fields of the other rows.
    let harness = with_long("Folders");
    let name = harness
        .get_by_role_and_label(Role::TextInput, "Name")
        .rect();
    // The controls keep the room that the longest of them needs.
    assert!(
        card_right(&harness) - name.left() > 240.0,
        "the label column left {} points to the controls",
        card_right(&harness) - name.left()
    );
    let label = painted_text(&harness)
        .into_iter()
        .find(|text| text.text == long)
        .expect("the label is drawn");
    assert!(label.elided, "the name is not cut");
    assert!(label.rect.left() > name.left());
    assert!(label.rect.right() <= name.right(), "{label:?} {name:?}");

    // The Scripts tab: the name stops before its check box, and the whole
    // name is the tooltip.
    let mut harness = with_long("Scripts");
    let check = harness.get_by_role_and_label(Role::CheckBox, &long).rect();
    let label = painted_text(&harness)
        .into_iter()
        .find(|text| text.text == long)
        .expect("the label is drawn");
    assert!(label.elided);
    assert!(label.rect.right() <= check.left(), "{label:?} {check:?}");
    harness.hover_at(label.rect.center());
    harness.run_steps(40);
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == long && !text.elided),
        "the full name is not shown as a tooltip"
    );
}

// ---------------------------------------------------------------------------
// Review of the first fixes.
// ---------------------------------------------------------------------------

#[test]
fn a_refusal_after_the_unlock_does_not_move_a_user_who_has_edited_since() {
    let mut harness = in_state("unlocked");
    // The user went on: another tab, another field.
    click_tab(&mut harness, "General");
    harness
        .get_by_role_and_label(Role::CheckBox, "Skip download preview")
        .click();
    harness.run();
    let event = reply(
        1,
        Err(refusal(
            "limits do not fit",
            Some(SettingsTarget::App(
                ApplicationSettingsField::MaxActiveFolders,
            )),
        )),
    );
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(settings(&harness).tab(), Tab::General, "the tab moved");
    // The text is in the note, and the tab that holds the field is marked.
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text.contains("limits do not fit")),
        "the refusal is not shown"
    );
    let tab = harness.get_by_role_and_label(Role::Tab, "Downloads").rect();
    assert!(
        painted_icon_textures(&harness)
            .iter()
            .any(|(rect, _)| tab.contains_rect(*rect)),
        "the tab has no mark"
    );
    // A refusal for a draft that was not edited since still takes the user
    // to the field.
    let mut harness = in_state("waiting");
    let event = reply(
        1,
        Err(refusal(
            "limits do not fit",
            Some(SettingsTarget::App(
                ApplicationSettingsField::MaxActiveFolders,
            )),
        )),
    );
    harness.state_mut().state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(settings(&harness).tab(), Tab::Downloads);
}

#[test]
fn a_folder_created_after_the_first_request_has_its_edits_in_the_second() {
    use dwso::ui::commands::Command;
    let mut harness = in_state("unlocked");
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    harness.run();
    // Its name is selected and focused: typing replaces it.
    harness.key_press(Key::A);
    harness
        .get_by_role_and_label(Role::TextInput, "Name")
        .type_text("Fresh");
    harness.run();
    // A folder that went away since is no more in the request than the new
    // one was.
    harness
        .state_mut()
        .state
        .on_event(UiEvent::FolderDeleted("k2".to_string()), &mut Vec::new());
    harness.run();
    press_ok(&mut harness);
    let [_, (original, draft)] = applications(harness.state())[..] else {
        panic!("a second request is expected");
    };
    let commands = settings_commands(original, draft);
    assert!(
        commands.iter().any(|command| matches!(
            command,
            Command::UpdateFolderName { folder_id, value } if folder_id == "k4" && value == "Fresh"
        )),
        "the new folder's name is not in the request: {commands:?}"
    );
    assert!(original.folders.keys().eq(draft.folders.keys()));
}

#[test]
fn a_field_that_gets_the_focus_through_an_error_is_scrolled_into_view_in_a_small_window() {
    let small = Screen {
        width: 720.0,
        height: 480.0,
        ..PAGE
    };
    let build = || {
        let mut world = open_world("en");
        world.snapshot.active = false;
        let mut harness = harness(world, small, None);
        harness.run();
        harness
    };
    // The message under a field is as much in sight as the field.
    let message_in_view = |harness: &Harness<'_, World>, text: &str| {
        let footer = harness.get_by_role_and_label(Role::Button, "OK").rect();
        painted_text(harness)
            .iter()
            .find(|painted| painted.text.contains(text))
            .is_some_and(|painted| painted.rect.bottom() <= footer.top())
    };
    let in_view = |harness: &Harness<'_, World>, role: Role, name: &str| {
        // A control that is not in the tree at all is out of sight too.
        let Some(field) = harness.query_by_role_and_label(role, name) else {
            return false;
        };
        let field = field.rect();
        let top = harness.get_by_role_and_label(Role::Tab, "Folders").rect();
        let footer = harness.get_by_role_and_label(Role::Button, "OK").rect();
        field.top() >= top.bottom() && field.bottom() <= footer.top()
    };

    // A wrong number in a folder's own limit. The box is typed into where
    // the wheel has scrolled the editor to.
    let mut harness = build();
    click_tab(&mut harness, "Folders");
    choose_folder(&mut harness, "Music");
    let wheel = |harness: &mut Harness<'_, World>, lines: f32| {
        let name = harness
            .get_by_role_and_label(Role::TextInput, "Name")
            .rect();
        harness.hover_at(name.center());
        harness.event(egui::Event::MouseWheel {
            unit: egui::MouseWheelUnit::Point,
            delta: egui::vec2(0.0, lines),
            phase: egui::TouchPhase::Move,
            source: egui::MouseWheelSource::Wheel,
            modifiers: egui::Modifiers::NONE,
        });
        harness.run_steps(10);
    };
    wheel(&mut harness, -400.0);
    type_into(&mut harness, "Max concurrent", "abc");
    // The editor stays scrolled down, so the box is above the view.
    choose_folder(&mut harness, "Movies");
    press_ok(&mut harness);
    harness.run_steps(10);
    assert!(
        in_view(&harness, Role::TextInput, "Max concurrent"),
        "the box with the wrong number is out of sight"
    );
    assert!(
        message_in_view(&harness, "Invalid number"),
        "the message of the wrong number is out of sight"
    );

    // A refusal of a field at the bottom of a tab, and of the editor.
    let cases = [
        (
            "Downloads",
            SettingsTarget::App(ApplicationSettingsField::ReferrerPolicy),
            Role::ComboBox,
            "Referrer policy",
        ),
        (
            "Folders",
            SettingsTarget::Folder(
                "k2".to_string(),
                dwso::ui::settings_fields::SettingsField::FolderReferrerPolicy,
            ),
            Role::ComboBox,
            "Referrer policy",
        ),
    ];
    for (tab, target, role, name) in cases {
        let mut harness = build();
        click_tab(&mut harness, "Downloads");
        type_into(&mut harness, "Retry count", "7");
        click_tab(&mut harness, tab);
        press_ok(&mut harness);
        let event = answer(
            harness.state(),
            Err(refusal("not accepted", Some(target.clone()))),
        );
        harness.state_mut().state.on_event(event, &mut Vec::new());
        harness.run_steps(10);
        assert!(
            in_view(&harness, role, name),
            "{target:?}: the field is out of sight"
        );
        assert!(
            message_in_view(&harness, "not accepted"),
            "{target:?}: the message is out of sight"
        );
    }
}

#[test]
fn a_new_folder_that_the_window_asked_for_is_not_asked_for_again_when_the_dialog_was_open() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness_of(world);
    harness
        .get_by_role_and_label(Role::Button, "New folder")
        .click();
    harness.run();
    // The settings are open before the answer comes.
    harness
        .state_mut()
        .state
        .open_settings(mock_config(), mock_script_files(), fonts());
    harness.run();
    harness
        .state_mut()
        .state
        .on_event(folder_created("k4"), &mut Vec::new());
    harness.run();
    click_last_button(&mut harness, "Cancel");
    assert!(harness.state().state.dialog.is_none());
    // A folder that the dialog itself asked for, whose answer comes late, does
    // not bring the dialog back.
    harness
        .state_mut()
        .state
        .on_event(folder_created("k5"), &mut Vec::new());
    harness.run();
    assert!(
        harness.state().state.dialog.is_none(),
        "the dialog came back for a folder that the window did not ask for"
    );
}

/// Renders the states of `settings.html` to `target/gui-shots/<name of the
/// mock's image>.png`, at the mock's size and at two pixels per point, for a
/// person to put next to `target/mock-shots`. Run it with
/// `cargo test --test gui_settings -- --ignored screens`. `DWSO_SHOTS=folders`
/// draws only the states whose name has that text.
#[test]
#[ignore = "writes images for a person to look at"]
fn screens() {
    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/gui-shots");
    let page = Screen { scale: 2.0, ..PAGE };

    let shoot = |name: &str,
                 screen: Screen,
                 gui: Gui,
                 language: &str,
                 tab: Option<&str>,
                 state: &str| {
        if std::env::var("DWSO_SHOTS").is_ok_and(|only| !name.contains(&only)) {
            return;
        }
        let mut world = open_world(language).with_gui(gui);
        // The window behind the dialog is the mock's main window.
        world.state.show(QueueView::Folder("k1".to_string()));
        world.select(gui_fixture::ERROR_ROW);
        let mut harness = harness(world, screen, Some(renderer.clone()));
        harness.run();
        if let Some(tab) = tab {
            click_tab(&mut harness, tab);
        }
        if state == "folders" || state == "delete-folder" {
            // The mock shows the default folder; its confirmation is of Music.
            let folder = if state == "folders" {
                "default"
            } else {
                "Music"
            };
            harness
                .get_by_role_and_label(Role::ListBoxOption, folder)
                .click();
            harness.run();
            if state == "delete-folder" {
                click_last_button(&mut harness, "Delete");
            }
        }
        if state == "list" {
            // The list of a select that has more entries than it shows.
            let many = (1..=40).map(|n| format!("Sample Font {n}")).collect();
            let world = harness.state_mut();
            world
                .state
                .open_settings(mock_config(), mock_script_files(), many);
            harness.run();
            click_tab(&mut harness, "Appearance");
            harness
                .get_by_role_and_label(Role::ComboBox, "Interface font")
                .click();
            harness.run();
        }
        if state == "error" {
            // The mock's draft has 2 folders at a time, which 3 per folder and a
            // total of 3 do not allow.
            harness
                .get_by_role_and_label(Role::TextInput, "Max active folders")
                .click();
            harness.run();
            harness
                .get_by_role_and_label(Role::TextInput, "Max active folders")
                .type_text("2");
            harness.run();
            harness.get_by_role_and_label(Role::Button, "OK").click();
            harness.run();
            let error = SettingsError {
                error: CommandError::ValidationFailed {
                    error: "concurrent download constraint violated: (max per folder: 3 x max active folders: 2) = 6 > max concurrent downloads: 3".to_string(),
                },
                target: Some(SettingsTarget::App(ApplicationSettingsField::MaxActiveFolders)),
            };
            let world = harness.state_mut();
            let event = answer(world, Err(error));
            world.state.on_event(event, &mut Vec::new());
            harness.run();
        }
        // The pointer rests on nothing, so that no part shows its hover state.
        harness.hover_at(egui::pos2(1.0, 1.0));
        harness.run();
        let image = renderer.draw(&harness).expect("draw");
        image
            .save_png(&dir.join(format!("settings__{name}.png")))
            .expect("write the image");
    };
    let small = Screen {
        width: 720.0,
        height: 480.0,
        ..page
    };
    for theme in ["dark", "light"] {
        let gui = Gui {
            theme: theme.to_string(),
            ..Gui::default()
        };
        let compact = Gui {
            density: "compact".to_string(),
            ..gui.clone()
        };
        shoot(
            &format!("theme-{theme}_density-compact"),
            page,
            compact.clone(),
            "en",
            None,
            "",
        );
        shoot(
            &format!("theme-{theme}_tab-folders_density-compact"),
            page,
            compact.clone(),
            "en",
            Some("Folders"),
            "folders",
        );
        shoot(
            &format!("small-{theme}_tab-folders_density-compact"),
            small,
            compact,
            "en",
            Some("Folders"),
            "folders",
        );
        shoot(
            &format!("small-{theme}"),
            small,
            gui.clone(),
            "en",
            Some("Downloads"),
            "error",
        );
        shoot(
            &format!("small-{theme}_tab-folders"),
            small,
            gui.clone(),
            "en",
            Some("Folders"),
            "folders",
        );
        shoot(
            &format!("ja-{theme}_tab-folders"),
            page,
            gui.clone(),
            "ja",
            Some("フォルダ"),
            "folders",
        );
        shoot(&format!("ja-{theme}"), page, gui.clone(), "ja", None, "");
        shoot(
            &format!("ja-{theme}_tab-downloads"),
            page,
            gui.clone(),
            "ja",
            Some("ダウンロード"),
            "",
        );
        shoot(
            &format!("theme-{theme}_tab-appearance_state-list"),
            page,
            gui.clone(),
            "en",
            Some("Appearance"),
            "list",
        );
        for (suffix, tab, state) in [
            ("_tab-scripts", Some("Scripts"), ""),
            ("_tab-folders", Some("Folders"), "folders"),
            (
                "_tab-folders_state-delete-folder",
                Some("Folders"),
                "delete-folder",
            ),
            ("", None, ""),
            ("_tab-downloads", Some("Downloads"), ""),
            ("_tab-downloads_state-error", Some("Downloads"), "error"),
            ("_tab-appearance", Some("Appearance"), ""),
        ] {
            shoot(
                &format!("theme-{theme}{suffix}"),
                page,
                gui.clone(),
                "en",
                tab,
                state,
            );
        }
    }
}
