//! The Folders tab: the list of folders with New and Delete, and the editor of
//! the selected folder. A field that the folder may take from the application
//! shows the value it has, muted, with "Inherited"; once the folder sets its own
//! value, an "Inherit" button goes back.

use super::draft::{Number, Tab};
use super::form::{self, Form};
use super::{POLICIES, Problem, Select, Settings, check_id, number_id};
use crate::app::config::Folder;
use crate::app::referrer::{Referrer, ReferrerPolicy};
use crate::gui::dialogs::{Env, FOCUS_FRAMES, paragraph};
use crate::gui::icons::{self, Icon};
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    CHECK_SIZE, HAIRLINE, ICON_SIZE, NUMBER_BOX_WIDTH, RADIUS_MD, SETTING_LABEL_WIDTH,
    SETTING_SLOT_WIDTH, SETTINGS_FOLDERS_WIDTH, SPACE_1, SPACE_3, SPACE_5, SPACE_6, TEXT_MD,
    TEXT_SM,
};
use crate::gui::view::dialog::{self, Action, Button, Card};
use crate::ui::command_i18n::localize_command_error;
use crate::ui::intent::Intent;
use crate::ui::settings_diff::SettingsTarget;
use crate::ui::settings_fields::SettingsField as F;
use crate::util::i18n::Translator;
use crate::util::redact::display_header_value;
use egui::{
    Align, CornerRadius, EventFilter, FontFamily, FontId, Id, Key, Modifiers, Rect, Role,
    ScrollArea, Sense, Stroke, StrokeKind, Ui, WidgetInfo, pos2, vec2,
};

/// The width of a select that is not as wide as the others: the policy of a
/// referrer, the state of scripts.
const NARROW: f32 = NUMBER_BOX_WIDTH * 5.0 / 2.0;

/// The entries of the Scripts select of a folder.
const SCRIPTS_INHERITED: usize = 0;
const SCRIPTS_ENABLED: usize = 1;
const SCRIPTS_DISABLED: usize = 2;

/// How many script files the list of a folder shows before it scrolls.
const SCRIPT_ROWS: usize = 3;

/// Sets one of the switches of a folder.
type Switch = fn(&mut Folder, bool);

pub(super) fn name_id(folder: &str) -> Id {
    Id::unique(("settingsfoldername", folder.to_string()))
}

pub(super) fn path_id(folder: &str) -> Id {
    Id::unique(("settingsfolderpath", folder.to_string()))
}

pub(super) fn agent_id(folder: &str) -> Id {
    Id::unique(("settingsfolderagent", folder.to_string()))
}

impl Settings {
    /// The ids of the folders in the order of the list: by the names that the
    /// folders had when the dialog opened, so that a name that is being typed
    /// does not move its row.
    pub(super) fn folder_ids(&self) -> Vec<String> {
        let mut ids: Vec<(&str, &String)> = self
            .draft
            .config
            .folders
            .iter()
            .map(|(id, folder)| {
                let name = self
                    .draft
                    .original()
                    .folders
                    .get(id)
                    .map_or(folder.name.as_str(), |original| original.name.as_str());
                (name, id)
            })
            .collect();
        ids.sort();
        ids.into_iter().map(|(_, id)| id.clone()).collect()
    }

    /// The folder that the editor shows: the one that was chosen, or the first.
    pub(super) fn selected_folder(&self) -> Option<String> {
        self.folder
            .clone()
            .filter(|id| self.draft.config.folders.contains_key(id))
            .or_else(|| self.folder_ids().into_iter().next())
    }

    /// Shows a folder that was just made, with its name selected for typing.
    pub fn show_new_folder(&mut self, id: &str) {
        self.tab = Tab::Folders;
        self.folder = Some(id.to_string());
        self.focus = Some((name_id(id), FOCUS_FRAMES));
        self.select_name = true;
    }

    fn edit_folder(&mut self, id: &str, edit: impl FnOnce(&mut Folder)) {
        if let Some(folder) = self.draft.config_mut().folders.get_mut(id) {
            edit(folder);
        }
    }

    /// Which entry of `SCRIPTS_*` the folder has. A folder that names script
    /// files of its own but not the switch runs scripts as an enabled one does,
    /// and its files are to be seen, so it is one.
    fn folder_scripts(&self, id: &str) -> usize {
        let folder = self.draft.config.folders.get(id);
        match folder.and_then(|folder| folder.scripts_enabled) {
            Some(true) => SCRIPTS_ENABLED,
            Some(false) => SCRIPTS_DISABLED,
            None if folder.is_some_and(|folder| folder.script_files.is_some()) => SCRIPTS_ENABLED,
            None => SCRIPTS_INHERITED,
        }
    }

    /// Whether the application runs a script file. One that is not listed is on.
    fn app_script(&self, file: &str) -> bool {
        let files = &self.draft.config.scripts.files;
        files.get(file).copied().unwrap_or(true)
    }

    /// Whether a folder runs a script file.
    fn folder_script(&self, id: &str, file: &str) -> bool {
        self.draft
            .config
            .folders
            .get(id)
            .and_then(|folder| folder.script_files.as_ref())
            .and_then(|files| files.get(file).copied())
            .unwrap_or_else(|| self.app_script(file))
    }

    /// The user switched a script file of a folder. The folder keeps only what
    /// differs from the application, so the other files follow a change there.
    fn set_folder_script(&mut self, id: &str, file: &str, on: bool) {
        let differs = on != self.app_script(file);
        self.edit_folder(id, |folder| {
            let mut files = folder.script_files.take().unwrap_or_default();
            if differs {
                files.insert(file.to_string(), on);
            } else {
                files.remove(file);
            }
            folder.script_files = (!files.is_empty()).then_some(files);
            // Without a file of its own the folder would become an inherited
            // one, and the list would go away under the pointer.
            if folder.script_files.is_none() && folder.scripts_enabled.is_none() {
                folder.scripts_enabled = Some(true);
            }
        });
    }

    /// The referrer that a folder has, and whether it is its own.
    fn folder_referrer(&self, id: &str) -> (Referrer, bool) {
        let own = self
            .draft
            .config
            .folders
            .get(id)
            .and_then(|folder| folder.referrer.clone());
        let own_set = own.is_some();
        (
            own.unwrap_or_else(|| self.draft.config.download.referrer.clone()),
            own_set,
        )
    }

    /// The limit that a folder that sets none runs with: the limit per folder,
    /// else the total.
    fn inherited_limit(&self) -> u32 {
        let download = &self.draft.config.download;
        download
            .max_concurrent_per_folder
            .unwrap_or(download.max_concurrent)
    }

    /// The entries of the list of a folder select, and the chosen one.
    pub(super) fn folder_options(
        &self,
        which: &Select,
        t: &Translator,
    ) -> Option<(Vec<String>, Option<usize>)> {
        match which {
            Select::FolderScripts(id) => Some((
                // In the order of `SCRIPTS_*`.
                vec![
                    t.t("gui-inherited"),
                    t.t("settings-value-enabled"),
                    t.t("settings-value-disabled"),
                ],
                Some(self.folder_scripts(id)),
            )),
            Select::FolderReferrer(id) => Some((
                POLICIES.map(|policy| t.t(policy.display_key())).to_vec(),
                POLICIES
                    .iter()
                    .position(|policy| *policy == self.folder_referrer(id).0.policy),
            )),
            _ => None,
        }
    }

    /// The user chose entry `index` of a folder select: the folder has its own
    /// value from then on.
    pub(super) fn choose_in_folder(&mut self, which: &Select, index: usize) {
        match which {
            Select::FolderScripts(id) => {
                self.edit_folder(id, |folder| match index {
                    SCRIPTS_ENABLED => folder.scripts_enabled = Some(true),
                    SCRIPTS_DISABLED => folder.scripts_enabled = Some(false),
                    // Everything is the application's, the files too: their
                    // list is hidden, and must not hold what still applies.
                    _ => {
                        folder.scripts_enabled = None;
                        folder.script_files = None;
                    }
                });
            }
            Select::FolderReferrer(id) => {
                let custom = self.folder_referrer(id).0.custom;
                let policy = POLICIES[index.min(POLICIES.len() - 1)];
                self.edit_folder(id, |folder| {
                    folder.referrer = Some(Referrer { policy, custom })
                });
            }
            _ => {}
        }
    }

    /// A refusal of the core that names this field of this folder.
    fn folder_message(&self, t: &Translator, id: &str, field: F) -> Option<String> {
        match self.problem()? {
            Problem::Refused(error)
                if error.target == Some(SettingsTarget::Folder(id.to_string(), field)) =>
            {
                Some(localize_command_error(t, &error.error))
            }
            _ => None,
        }
    }

    pub(super) fn folders_tab(&mut self, ui: &mut Ui, look: &Look, t: &Translator) {
        let area = ui.available_rect_before_wrap();
        let side = SETTINGS_FOLDERS_WIDTH.min(area.width() / 2.0);
        let left = Rect::from_min_size(area.min, vec2(side, area.height()));
        let right = Rect::from_min_max(pos2(left.right() + SPACE_6, area.top()), area.max);
        form::at(ui, left, |ui| self.folder_side(ui, look, t));
        form::at(ui, right, |ui| {
            // The controls keep clear of the bar while it shows.
            ui.spacing_mut().scroll.bar_inner_margin = SPACE_3;
            ScrollArea::vertical()
                .id_salt("settingseditor")
                .auto_shrink(false)
                .show(ui, |ui| self.folder_editor(ui, look, t));
        });
    }

    /// The list of folders, with New and Delete under it.
    fn folder_side(&mut self, ui: &mut Ui, look: &Look, t: &Translator) {
        let (p, control) = (look.palette, look.sizes.control_height);
        let area = ui.available_rect_before_wrap();
        let actions = Rect::from_min_max(pos2(area.left(), area.bottom() - control), area.max);
        let list = Rect::from_min_max(area.min, pos2(area.right(), actions.top() - SPACE_3));
        let radius = CornerRadius::same(RADIUS_MD as u8);
        ui.painter().rect_filled(list, radius, p.field.to_color32());
        let ids = self.folder_ids();
        let mut selected = self.selected_folder();

        // The list as a whole takes the keyboard focus, and Up and Down move
        // the selection. Only a focused list reads them: in a text field they
        // are the field's.
        let list_id = Id::unique("settingsfolderlist");
        let list_focused = ui.memory(|memory| memory.has_focus(list_id));
        if list_focused {
            let step = ui.input_mut(|input| {
                if input.consume_key(Modifiers::NONE, Key::ArrowDown) {
                    1
                } else if input.consume_key(Modifiers::NONE, Key::ArrowUp) {
                    -1
                } else {
                    0
                }
            });
            let at = ids.iter().position(|id| Some(id) == selected.as_ref());
            if step != 0
                && let Some(at) = at
                && let Some(next) = at.checked_add_signed(step).and_then(|next| ids.get(next))
            {
                self.folder = Some(next.clone());
                selected = self.folder.clone();
            }
        }
        let response = ui.interact(list, list_id, Sense::focusable_noninteractive());
        response.widget_info(|| WidgetInfo::labeled(Role::ListBox, true, t.t("gui-folders")));
        if list_focused {
            // The arrow keys act on the list, and do not move the focus away.
            ui.memory_mut(|memory| {
                memory.set_focus_lock_filter(
                    list_id,
                    EventFilter {
                        vertical_arrows: true,
                        ..EventFilter::default()
                    },
                );
            });
        }
        // A folder that became the selected one by anything but a click may be
        // out of sight.
        let reveal = self.folder_seen != selected;
        self.folder_seen.clone_from(&selected);
        let inner = list.shrink2(vec2(HAIRLINE, HAIRLINE + SPACE_1));
        form::at(ui, inner, |ui| {
            ScrollArea::vertical()
                .id_salt("settingsfolders")
                .auto_shrink(false)
                .show(ui, |ui| {
                    ui.spacing_mut().item_spacing = vec2(0.0, 0.0);
                    for id in &ids {
                        let name = self.draft.config.folders[id].name.clone();
                        let shown = if name.is_empty() { id.clone() } else { name };
                        let chosen = selected.as_ref() == Some(id);
                        let (row, _) = ui.allocate_exact_size(
                            vec2(ui.available_width(), look.sizes.row_height),
                            Sense::hover(),
                        );
                        let response = ui.interact(
                            row,
                            Id::unique(("settingsfolder", id.clone())),
                            Sense::CLICK,
                        );
                        response.widget_info(|| {
                            WidgetInfo::selected(Role::ListBoxOption, true, chosen, &shown)
                        });
                        let painter = ui.painter().clone();
                        parts::row_background(&painter, row, look, chosen, &response);
                        if chosen && reveal {
                            ui.scroll_to_rect(row, None);
                        }
                        if chosen && list_focused {
                            parts::focus_ring(&painter, row, look);
                        }
                        let tint = if chosen { p.text } else { p.muted };
                        icons::paint(
                            &painter,
                            Icon::Folder,
                            parts::icon_rect(pos2(
                                row.left() + look.sizes.pane_padding + ICON_SIZE / 2.0,
                                row.center().y,
                            )),
                            tint.to_color32(),
                        );
                        let start =
                            row.left() + look.sizes.pane_padding + ICON_SIZE + look.sizes.cell_gap;
                        parts::tipped_text(
                            ui,
                            Id::unique(("settingsfoldertip", id.clone())),
                            &shown,
                            parts::body_font(ui),
                            p.text.to_color32(),
                            Rect::from_min_max(
                                pos2(start, row.top()),
                                pos2(row.right() - look.sizes.pane_padding, row.bottom()),
                            ),
                            Align::Min,
                        );
                        if response.clicked() {
                            self.folder = Some(id.clone());
                        }
                    }
                });
        });
        ui.painter().rect_stroke(
            list,
            radius,
            Stroke::new(HAIRLINE, p.border.to_color32()),
            StrokeKind::Inside,
        );

        // New and Delete share the width. Neither is the default button: the
        // dialog's is OK, and a delete asks first.
        let half = (actions.width() - SPACE_3) / 2.0;
        let new = Rect::from_min_size(actions.min, vec2(half, control));
        let delete = Rect::from_min_size(
            pos2(actions.right() - half, actions.top()),
            vec2(half, control),
        );
        let make = form::at(ui, new, |ui| {
            parts::button_shaped(
                ui,
                Id::unique("settingsnewfolder"),
                &t.t("gui-new"),
                false,
                true,
                control,
                Some(half),
                look,
            )
            .clicked()
        });
        if make {
            self.outbox.push(Intent::CreateFolder);
        }
        // The default folder cannot be deleted.
        let deletable = selected
            .as_ref()
            .is_some_and(|id| !self.draft.original().is_default_folder(id));
        let ask = form::at(ui, delete, |ui| {
            parts::button_shaped(
                ui,
                Id::unique("settingsdeletefolder"),
                &t.t("gui-cmd-delete"),
                false,
                deletable,
                control,
                Some(half),
                look,
            )
            .clicked()
        });
        if ask {
            self.confirm = selected;
        }
    }

    /// Cuts the room of a row's controls into the part for the controls and
    /// the slot at its end.
    fn split_slot(controls: Rect, slot: f32) -> (Rect, Rect) {
        let rest = Rect::from_min_max(
            controls.min,
            pos2(
                (controls.right() - slot - SPACE_3).max(controls.left()),
                controls.bottom(),
            ),
        );
        let slot = Rect::from_min_size(
            pos2(controls.right() - slot, controls.top()),
            vec2(slot, controls.height()),
        );
        (rest, slot)
    }

    /// The slot at the end of a row: "Inherited" while the value is the
    /// application's, else the button that goes back to it. Gives whether the
    /// button was pressed.
    fn slot(
        &self,
        ui: &mut Ui,
        form: &Form<'_>,
        t: &Translator,
        rect: Rect,
        own: bool,
        salt: Id,
    ) -> bool {
        let (look, control) = (form.look, form.look.sizes.control_height);
        if !own {
            let size = TEXT_SM + parts::body_font(ui).size - TEXT_MD;
            let galley = ui.painter().layout_no_wrap(
                t.t("gui-inherited"),
                FontId::new(size, FontFamily::Proportional),
                look.palette.muted.to_color32(),
            );
            parts::paint_text(ui.painter(), galley, rect, Align::Min);
            return false;
        }
        let response = form::at(ui, rect, |ui| {
            parts::button_shaped(
                ui,
                salt,
                &t.t("gui-inherit"),
                false,
                true,
                control,
                Some(rect.width()),
                look,
            )
        });
        let pressed = response.clicked();
        response.on_hover_text(t.t("gui-inherit-tip"));
        pressed
    }

    /// The list of the script files of a folder, each with a check box, under
    /// the Scripts row and as wide as its fields, `area`.
    fn script_list(&mut self, ui: &mut Ui, look: &Look, t: &Translator, id: &str, area: Rect) {
        let (p, control) = (look.palette, look.sizes.control_height);
        let files = self.script_files.clone();
        let rows = files.len().clamp(1, SCRIPT_ROWS) as f32;
        let height = rows * control + 2.0 * (HAIRLINE + SPACE_1);
        let (row, _) = ui.allocate_exact_size(vec2(ui.available_width(), height), Sense::hover());
        let list = Rect::from_min_max(
            pos2(area.left(), row.top()),
            pos2(area.right(), row.bottom()),
        );
        let radius = CornerRadius::same(RADIUS_MD as u8);
        ui.painter().rect_filled(list, radius, p.field.to_color32());
        let inner = list.shrink2(vec2(HAIRLINE, HAIRLINE + SPACE_1));
        form::at(ui, inner, |ui| {
            if files.is_empty() {
                let galley = ui.painter().layout_no_wrap(
                    t.t("settings-scripts-none"),
                    parts::body_font(ui),
                    p.muted.to_color32(),
                );
                let line = inner.shrink2(vec2(SPACE_3, 0.0));
                parts::paint_text(ui.painter(), galley, line, Align::Min);
                return;
            }
            ScrollArea::vertical()
                .id_salt(("settingsfolderscripts", id.to_string()))
                .auto_shrink(false)
                .show(ui, |ui| {
                    ui.spacing_mut().item_spacing = vec2(0.0, 0.0);
                    for file in &files {
                        let on = self.folder_script(id, file);
                        let (row, _) = ui.allocate_exact_size(
                            vec2(ui.available_width(), control),
                            Sense::hover(),
                        );
                        // The row is a larger target for the box; the box is
                        // what the keyboard and a screen reader get.
                        let target = ui.interact(
                            row,
                            Id::unique(("settingsfolderscriptrow", id.to_string(), file.clone())),
                            Sense::CLICK,
                        );
                        parts::row_background(ui.painter(), row, look, false, &target);
                        let start = row.left() + SPACE_3;
                        let check = form::at(
                            ui,
                            Rect::from_min_size(pos2(start, row.top()), vec2(CHECK_SIZE, control)),
                            |ui| {
                                let id = check_id(&format!("{id} script {file}"));
                                parts::check_box(ui, id, on, file, true, look)
                            },
                        );
                        if check.gained_focus() {
                            ui.scroll_to_rect(row, None);
                        }
                        parts::tipped_text(
                            ui,
                            Id::unique(("settingsfolderscripttip", id.to_string(), file.clone())),
                            file,
                            parts::body_font(ui),
                            p.text.to_color32(),
                            Rect::from_min_max(
                                pos2(start + CHECK_SIZE + SPACE_3, row.top()),
                                pos2(row.right() - SPACE_3, row.bottom()),
                            ),
                            Align::Min,
                        );
                        if target.clicked() || check.clicked() {
                            self.set_folder_script(id, file, !on);
                        }
                    }
                });
        });
        ui.painter().rect_stroke(
            list,
            radius,
            Stroke::new(HAIRLINE, p.border.to_color32()),
            StrokeKind::Inside,
        );
    }

    /// The editor of the selected folder: a row for each field of
    /// `SettingsField`, and under Scripts the script files of a folder that has
    /// them enabled.
    fn folder_editor(&mut self, ui: &mut Ui, look: &Look, t: &Translator) {
        let Some(id) = self.selected_folder() else {
            return;
        };
        let (p, control) = (look.palette, look.sizes.control_height);
        let ctx = ui.ctx().clone();
        let labels: Vec<(String, bool)> = F::all()
            .into_iter()
            .map(|field| (t.t(field.label_key()), false))
            .collect();
        let label_width = Form::label_column(ui, &labels, SETTING_LABEL_WIDTH);
        let form = Form {
            look,
            label_width,
            reveal: self.reveal > 0,
        };

        // The slot is as wide as the word it holds, and not narrower than the
        // mock's. Its `ch` is measured in its own, smaller text size.
        let small = FontId::new(
            TEXT_SM + parts::body_font(ui).size - TEXT_MD,
            FontFamily::Proportional,
        );
        let measure = |ui: &Ui, text: String, font: FontId| {
            ui.painter()
                .layout_no_wrap(text, font, egui::Color32::WHITE)
                .size()
                .x
        };
        let slot_width = (SETTING_SLOT_WIDTH * TEXT_SM / TEXT_MD)
            .max(measure(ui, t.t("gui-inherited"), small))
            .max(measure(ui, t.t("gui-inherit"), parts::body_font(ui)) + 2.0 * SPACE_3);

        let Some(folder) = self.draft.config.folders.get(&id).cloned() else {
            return;
        };
        let is_default = self.draft.original().is_default_folder(&id);

        // Name
        {
            let label = t.t(F::FolderName.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, _) = Self::split_slot(controls, slot_width);
            let message = self.folder_message(t, &id, F::FolderName);
            let field = name_id(&id);
            if self.select_name && ctx.memory(|memory| memory.has_focus(field)) {
                parts::select_all(&ctx, field, &folder.name);
                self.select_name = false;
            }
            let mut text = folder.name.clone();
            let response = form.text_box(
                ui,
                rest,
                field,
                &label,
                &mut text,
                message.is_some(),
                is_default,
                false,
            );
            if response.changed() {
                self.edit_folder(&id, |folder| folder.name = text);
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // Save path
        {
            let label = t.t(F::FolderSavePath.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, _) = Self::split_slot(controls, slot_width);
            let message = self.folder_message(t, &id, F::FolderSavePath);
            let mut text = folder.save_path.to_string_lossy().into_owned();
            let response = form.text_box(
                ui,
                rest,
                path_id(&id),
                &label,
                &mut text,
                message.is_some(),
                false,
                false,
            );
            if response.changed() {
                self.edit_folder(&id, |folder| folder.save_path = text.into());
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // The three switches.
        let switches: [(F, bool, Switch); 3] = [
            (
                F::FolderAutoDate,
                folder.auto_date_directory,
                |folder, on| {
                    folder.auto_date_directory = on;
                },
            ),
            (
                F::FolderAutoStart,
                folder.auto_start_downloads,
                |folder, on| {
                    folder.auto_start_downloads = on;
                },
            ),
            (
                F::FolderPreventDuplicateUrl,
                folder.prevent_duplicate_url,
                |folder, on| {
                    folder.prevent_duplicate_url = on;
                },
            ),
        ];
        for (field, on, set) in switches {
            let label = t.t(field.label_key());
            let controls = form.row(ui, &label, None);
            let message = self.folder_message(t, &id, field);
            let salt = format!("{id} {}", field.label_key());
            if form
                .check(ui, controls, check_id(&salt), on, &label)
                .clicked()
            {
                self.edit_folder(&id, |folder| set(folder, !on));
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // Scripts, and the script files
        {
            let label = t.t(F::FolderScripts.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, _) = Self::split_slot(controls, slot_width);
            let message = self.folder_message(t, &id, F::FolderScripts);
            let scripts = self.folder_scripts(&id);
            self.select(
                ui,
                &form,
                t,
                rest,
                Select::FolderScripts(id.clone()),
                &label,
                NARROW,
                scripts == SCRIPTS_INHERITED,
            );
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
            if scripts == SCRIPTS_ENABLED {
                self.script_list(ui, look, t, &id, rest);
                form.gap(ui);
            }
        }

        // Max concurrent
        {
            let label = t.t(F::FolderMaxConcurrent.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, slot) = Self::split_slot(controls, slot_width);
            let number = Number::FolderMaxConcurrent(id.clone());
            let own = folder.max_concurrent.is_some() || self.draft.is_typed(&number);
            let message = self
                .folder_message(t, &id, F::FolderMaxConcurrent)
                .or_else(|| self.message(t, None, Some(&number)));
            let mut text = if own {
                self.draft.text(&number)
            } else {
                self.inherited_limit().to_string()
            };
            let response = form.number_box(
                ui,
                rest,
                number_id(&number),
                &label,
                "",
                &mut text,
                message.is_some(),
                !own,
            );
            if response.changed() {
                self.draft.edit_number(number.clone(), text);
            }
            let salt = Id::unique(("settingsinherit", id.clone(), "limit"));
            if self.slot(ui, &form, t, slot, own, salt) {
                self.draft.inherit_number(&number);
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // User agent
        {
            let label = t.t(F::FolderUserAgent.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, slot) = Self::split_slot(controls, slot_width);
            let message = self.folder_message(t, &id, F::FolderUserAgent);
            let own = folder.user_agent.is_some();
            let mut text = folder
                .user_agent
                .clone()
                .unwrap_or_else(|| self.draft.config.download.user_agent.clone());
            let response = form.text_box(
                ui,
                rest,
                agent_id(&id),
                &label,
                &mut text,
                message.is_some(),
                false,
                !own,
            );
            if response.changed() {
                self.edit_folder(&id, |folder| folder.user_agent = Some(text));
            }
            let salt = Id::unique(("settingsinherit", id.clone(), "agent"));
            if self.slot(ui, &form, t, slot, own, salt) {
                self.edit_folder(&id, |folder| folder.user_agent = None);
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // Referrer policy, and the text of a custom one
        {
            let label = t.t(F::FolderReferrerPolicy.label_key());
            let controls = form.row(ui, &label, None);
            let (rest, slot) = Self::split_slot(controls, slot_width);
            let message = self.folder_message(t, &id, F::FolderReferrerPolicy);
            let (referrer, own) = self.folder_referrer(&id);
            self.select(
                ui,
                &form,
                t,
                rest,
                Select::FolderReferrer(id.clone()),
                &label,
                NARROW,
                !own,
            );
            if referrer.policy == ReferrerPolicy::Custom {
                let field = Rect::from_min_max(
                    pos2(rest.left() + NARROW + SPACE_3, rest.top()),
                    pos2(
                        rest.right().max(rest.left() + NARROW + SPACE_3),
                        rest.top() + control,
                    ),
                );
                let mut text = referrer.custom.clone();
                let response = form.text_box(
                    ui,
                    field,
                    Id::unique(("settingsfolderreferrer", id.clone())),
                    &label,
                    &mut text,
                    false,
                    false,
                    !own,
                );
                if response.changed() {
                    self.edit_folder(&id, |folder| {
                        folder.referrer = Some(Referrer {
                            policy: ReferrerPolicy::Custom,
                            custom: text,
                        });
                    });
                }
            }
            let salt = Id::unique(("settingsinherit", id.clone(), "referrer"));
            if self.slot(ui, &form, t, slot, own, salt) {
                self.edit_folder(&id, |folder| folder.referrer = None);
            }
            if let Some(message) = message {
                form.message(ui, controls, &message);
            }
            form.gap(ui);
        }

        // Headers: shown, not edited, and the values that are secrets are not
        // in them: not in the text, a tooltip or a name.
        {
            let label = t.t(F::FolderHeaders.label_key());
            let controls = form.row(ui, &label, None);
            let rows = folder.default_headers.len().max(1);
            let list =
                Rect::from_min_size(controls.min, vec2(controls.width(), rows as f32 * control));
            ui.allocate_exact_size(vec2(0.0, list.height() - control), Sense::hover());
            ui.painter().rect_filled(
                list,
                CornerRadius::same(RADIUS_MD as u8),
                p.well.to_color32(),
            );
            // The names share what is left of the width with the values at most
            // half and half, so that a long name does not push a value out.
            let name_width = folder
                .default_headers
                .keys()
                .map(|name| measure(ui, name.clone(), parts::body_font(ui)))
                .fold(0.0, f32::max)
                .min((list.width() - 2.0 * SPACE_3 - SPACE_5) / 2.0);
            for (index, (name, value)) in folder.default_headers.iter().enumerate() {
                let shown = display_header_value(name, value);
                let row = Rect::from_min_size(
                    pos2(list.left() + SPACE_3, list.top() + index as f32 * control),
                    vec2(list.width() - 2.0 * SPACE_3, control),
                );
                let response = ui.interact(
                    row,
                    Id::unique(("settingsheader", id.clone(), name.clone())),
                    Sense::hover(),
                );
                response.widget_info(|| {
                    WidgetInfo::labeled(Role::Label, true, format!("{name}: {shown}"))
                });
                parts::tipped_text(
                    ui,
                    Id::unique(("settingsheadername", id.clone(), name.clone())),
                    name,
                    parts::body_font(ui),
                    p.text.to_color32(),
                    Rect::from_min_size(row.min, vec2(name_width, row.height())),
                    Align::Min,
                );
                let start = row.left() + name_width + SPACE_5;
                parts::tipped_text(
                    ui,
                    Id::unique(("settingsheadervalue", id.clone(), name.clone())),
                    shown,
                    parts::body_font(ui),
                    p.muted.to_color32(),
                    Rect::from_min_max(pos2(start, row.top()), row.max),
                    Align::Min,
                );
            }
            form.gap(ui);
        }
    }

    /// The confirmation of a delete, over the settings. Cancel is the default
    /// button, because Undo brings back the downloads and not the folder.
    pub(super) fn confirm_delete(&mut self, env: &mut Env<'_>) {
        let Some(id) = self.confirm.clone() else {
            return;
        };
        let Some(folder) = self.draft.original().folders.get(&id) else {
            // It was deleted meanwhile.
            self.confirm = None;
            return;
        };
        let t = &*env.snapshot.translator;
        let count = env
            .snapshot
            .folders
            .iter()
            .find(|entry| entry.id == id)
            .map_or(0, |entry| entry.rows.len());
        let title = t.t_args("confirm-delete-folder", &[("name", &folder.name)]);
        let note = if count > 0 {
            t.t_args("gui-delete-folder-note", &[("count", &count)])
        } else {
            t.t("gui-delete-folder-note-empty")
        };
        let (cancel, delete, close) = (
            t.t("dialog-choice-cancel"),
            t.t("gui-delete-folder"),
            t.t("gui-close"),
        );
        let buttons = [
            Button {
                label: &cancel,
                primary: true,
                enabled: true,
            },
            Button {
                label: &delete,
                primary: false,
                enabled: true,
            },
        ];
        let card = Card {
            id: Id::unique("dialogdeletefolder"),
            title: &title,
            close: &close,
            wide: false,
        };
        let look = env.look;
        let action = dialog::show(
            env.ctx,
            look,
            env.composition,
            &card,
            &buttons,
            Some(0),
            |ui, width| paragraph(ui, width, &note, look),
        );
        match action {
            None => {}
            Some(Action::Cancel | Action::Button(0)) => self.confirm = None,
            Some(Action::Button(_)) => {
                self.confirm = None;
                self.outbox.push(Intent::DeleteFolder(id));
            }
        }
    }
}
