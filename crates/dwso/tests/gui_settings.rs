//! The settings dialog without a window: egui_kittest runs the frame function,
//! and the off-screen renderer draws it to pixels for a person to look at.
#![cfg(windows)]

mod gui_fixture;
// This file draws images only and does not count their colours.
#[allow(dead_code)]
mod offscreen;

use dwso::app::config::{Config, Gui};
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
            Output::Intent(Intent::ApplySettings { original, draft }) => {
                Some((&**original, &**draft))
            }
            _ => None,
        })
        .collect()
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
        .get_by_role_and_label(Role::CheckBox, "Skip Download Preview")
        .click();
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Max Concurrent Per Folder", "2");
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
    world
        .state
        .on_event(UiEvent::SettingsApplied(Ok(())), &mut Vec::new());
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
    type_into(&mut harness, "Max Active Folders", "2");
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
    world
        .state
        .on_event(UiEvent::SettingsApplied(Err(error)), &mut Vec::new());
    harness.run();

    // The tab that holds the field is shown, with the text under the field.
    assert_eq!(settings(&harness).tab(), Tab::Downloads);
    let texts = painted_text(&harness);
    let message = texts
        .iter()
        .find(|text| text.text.contains("constraint"))
        .expect("the message is drawn");
    let field = harness.get_by_role_and_label(Role::TextInput, "Max Active Folders");
    let (field, message) = (field.rect(), message.rect);
    assert!(message.top() >= field.bottom() && message.top() - field.bottom() < 8.0);
    assert_eq!(message.left().round(), field.left().round());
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
    type_into(&mut harness, "Max Concurrent Downloads", "1");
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
        world
            .state
            .on_event(UiEvent::SettingsApplied(Err(error)), &mut Vec::new());
        // A refusal needs a request that it answers.
        harness.run();
        let painted = painted_text(&harness);
        assert!(
            painted.iter().any(|shown| shown.text.contains(text)),
            "`{text}` is not shown: nobody sent anything"
        );
        // Send again, so the next refusal has a request to answer.
        type_into(&mut harness, "Max Concurrent Downloads", "1");
        press_ok(&mut harness);
    }
}

#[test]
fn text_that_is_no_number_sends_nothing_and_shows_the_message_at_its_field() {
    let mut harness = harness(open_world("en"), PAGE, None);
    harness.run();
    click_tab(&mut harness, "Downloads");
    type_into(&mut harness, "Retry Count", "abc");
    press_ok(&mut harness);
    assert!(applications(harness.state()).is_empty());
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == "Invalid number: 'abc'. Enter a whole number.")
    );
    // The same for a font size, which must lie in its range, on its own tab.
    type_into(&mut harness, "Retry Count", "4");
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
    type_into(&mut harness, "Max Concurrent Per Folder", "");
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
        .get_by_role_and_label(Role::CheckBox, "Skip Download Preview")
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
    type_into(&mut harness, "Retry Count", "9");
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
                .get_by_role_and_label(Role::TextInput, "Max Active Folders")
                .click();
            harness.run();
            harness
                .get_by_role_and_label(Role::TextInput, "Max Active Folders")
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
            world
                .state
                .on_event(UiEvent::SettingsApplied(Err(error)), &mut Vec::new());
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
        let comfortable = Gui {
            density: "comfortable".to_string(),
            ..gui.clone()
        };
        shoot(
            &format!("theme-{theme}_density-comfortable"),
            page,
            comfortable,
            "en",
            None,
            "",
        );
        shoot(
            &format!("small-{theme}"),
            small,
            gui.clone(),
            "en",
            Some("Downloads"),
            "error",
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
