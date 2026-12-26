//! The Scripts tab: the switch for all scripts, and a check box for each script
//! file that the core found.

use super::form::{self, Form};
use super::{Settings, check_id};
use crate::gui::parts;
use crate::gui::style::tokens::{RADIUS_MD, SPACE_3, SPACE_4};
use crate::gui::view::dialog::FIXED_GAP;
use crate::ui::intent::Intent;
use crate::ui::settings_fields::ApplicationSettingsField as App;
use crate::util::i18n::Translator;
use egui::{Align, CornerRadius, Id, Layout, Sense, Ui, vec2};

impl Settings {
    pub(super) fn scripts(&mut self, ui: &mut Ui, form: &Form<'_>, t: &Translator) {
        let (look, control) = (form.look, form.look.sizes.control_height);
        let p = look.palette;

        let label = t.t(App::ScriptsEnabled.label_key());
        let restart = App::ScriptsEnabled
            .requires_restart()
            .then(|| t.t("gui-restart-required"));
        let controls = form.row(ui, &label, restart.as_deref(), false);
        let enabled = self.draft.config.scripts.enabled;
        if form
            .check(ui, controls, check_id("scripts"), enabled, &label)
            .clicked()
        {
            self.draft.config_mut().scripts.enabled = !enabled;
        }
        if let Some(message) = self.message(t, Some(App::ScriptsEnabled), None) {
            form.message(ui, controls, &message);
        }
        // The card is a block of its own: the gap of the panel, not of a row.
        ui.add_space(FIXED_GAP);

        // The card: its title with the button, and a row for each file. The
        // card pads its rows, so its label column gives the padding back and
        // the controls stay on the edge of the rows above.
        let files = self.script_files.clone();
        let rows = files.len().max(1) as f32;
        let height = 2.0 * SPACE_3 + control + rows * (SPACE_3 + control);
        let (card, _) = ui.allocate_exact_size(vec2(ui.available_width(), height), Sense::hover());
        ui.painter().rect_filled(
            card,
            CornerRadius::same(RADIUS_MD as u8),
            p.well.to_color32(),
        );
        let inner = card.shrink2(vec2(SPACE_4, SPACE_3));
        let rows_form = Form {
            look,
            label_width: form.label_width - SPACE_4,
            reveal: form.reveal,
        };
        form::at(ui, inner, |ui| {
            let (title, _) = ui.allocate_exact_size(vec2(inner.width(), control), Sense::hover());
            let text = t.t_args("settings-scripts-header", &[("count", &files.len())]);
            let galley =
                ui.painter()
                    .layout_no_wrap(text, parts::strong_font(ui), p.text.to_color32());
            parts::paint_text(ui.painter(), galley, title, Align::Min);
            let reload = form::at_with(ui, title, Layout::right_to_left(Align::Center), |ui| {
                parts::button_shaped(
                    ui,
                    Id::unique("scriptsreload"),
                    &t.t("gui-reload-scripts"),
                    false,
                    true,
                    control,
                    None,
                    look,
                )
                .clicked()
            });
            if reload {
                // The list of files is read again with the config.
                self.outbox.push(Intent::ReloadScripts);
                self.outbox.push(Intent::OpenSettings);
            }
            ui.add_space(SPACE_3);

            if files.is_empty() {
                let (line, _) =
                    ui.allocate_exact_size(vec2(inner.width(), control), Sense::hover());
                let galley = ui.painter().layout_no_wrap(
                    t.t("settings-scripts-none"),
                    parts::body_font(ui),
                    p.muted.to_color32(),
                );
                parts::paint_text(ui.painter(), galley, line, Align::Min);
            }
            for name in &files {
                let controls = rows_form.row(ui, name, None, false);
                // A script that is not listed is on.
                let on = self
                    .draft
                    .config
                    .scripts
                    .files
                    .get(name)
                    .copied()
                    .unwrap_or(true);
                if rows_form
                    .check(ui, controls, check_id(&format!("script {name}")), on, name)
                    .clicked()
                {
                    self.draft
                        .config_mut()
                        .scripts
                        .files
                        .insert(name.clone(), !on);
                }
                rows_form.gap(ui);
            }
        });
    }
}
