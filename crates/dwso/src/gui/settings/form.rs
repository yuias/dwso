//! The parts of a settings form: a row with its label, number and text boxes
//! placed in the row, and the list that a select opens. Rows are laid out by
//! hand: the label column has one width for a tab, so its controls share a left
//! edge.

use crate::gui::icons::{self, Icon};
use crate::gui::parts::{self, Field, FieldShape};
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    CHECK_SIZE, HAIRLINE, ICON_SIZE, NUMBER_BOX_WIDTH, RADIUS_LG, RADIUS_MD, SPACE_1, SPACE_3,
    SPACE_5,
};
use egui::{
    Align, Area, Context, CornerRadius, Event, Id, Key, Modifiers, Order, Rect, Response, Role,
    ScrollArea, Sense, Stroke, StrokeKind, Ui, UiBuilder, WidgetInfo, pos2, vec2,
};

/// How many entries a list shows before it scrolls.
const LIST_ROWS: usize = 10;

/// How long a pause between two letters starts a new word to look for.
const TYPE_AHEAD_SECONDS: f64 = 1.0;

/// Runs `body` in `rect`, which the caller has taken from its parent already,
/// so the parent's cursor does not move.
pub fn at<R>(ui: &mut Ui, rect: Rect, body: impl FnOnce(&mut Ui) -> R) -> R {
    at_with(ui, rect, egui::Layout::top_down(Align::Min), body)
}

/// [`at`] with a layout.
pub fn at_with<R>(
    ui: &mut Ui,
    rect: Rect,
    layout: egui::Layout,
    body: impl FnOnce(&mut Ui) -> R,
) -> R {
    let mut child = ui.new_child(UiBuilder::new().max_rect(rect).layout(layout));
    body(&mut child)
}

/// The geometry of the rows of one tab.
#[derive(Clone, Copy)]
pub struct Form<'a> {
    pub look: &'a Look,
    /// The width of the label column; the controls start after it and the gap.
    pub label_width: f32,
    /// The field of an error is to be scrolled into view with its message.
    pub reveal: bool,
}

impl<'a> Form<'a> {
    /// The width of the label column that holds the widest of `labels` and is
    /// not narrower than the mock's.
    pub fn label_column(ui: &Ui, labels: &[(String, bool)], least: f32) -> f32 {
        let font = parts::body_font(ui);
        let star = ui
            .painter()
            .layout_no_wrap("*".to_owned(), parts::strong_font(ui), egui::Color32::WHITE)
            .size()
            .x;
        labels
            .iter()
            .map(|(label, marked)| {
                let text = ui
                    .painter()
                    .layout_no_wrap(label.clone(), font.clone(), egui::Color32::WHITE)
                    .size()
                    .x;
                text + if *marked { SPACE_1 + star } else { 0.0 }
            })
            .fold(least, f32::max)
    }

    /// The label of a row, and the room of its controls: as high as a control,
    /// from after the label column to the right edge. `restart` is the name of
    /// the mark that follows the label of a setting that needs a restart.
    /// `sub` is a script file under a setting: indented and muted. A label that
    /// is wider than its column is cut, and its whole text is the tooltip.
    pub fn row(&self, ui: &mut Ui, label: &str, restart: Option<&str>, sub: bool) -> Rect {
        let (p, height) = (self.look.palette, self.look.sizes.control_height);
        let (rect, _) = ui.allocate_exact_size(vec2(ui.available_width(), height), Sense::hover());
        let indent = if sub { SPACE_5 } else { 0.0 };
        let colour = if sub { p.muted } else { p.text };
        let font = parts::body_font(ui);
        let star = restart.map(|_| {
            ui.painter().layout_no_wrap(
                "*".to_owned(),
                parts::strong_font(ui),
                p.muted.to_color32(),
            )
        });
        // The column holds the label and the mark; a little room for the
        // rounding of the measured widths.
        let mark = star.as_ref().map_or(0.0, |star| SPACE_1 + star.size().x);
        let text = parts::tipped_text(
            ui,
            Id::unique(("settinglabel", label)),
            label,
            font,
            colour.to_color32(),
            Rect::from_min_max(
                pos2(rect.left() + indent, rect.top()),
                pos2(rect.left() + self.label_width - mark + 0.5, rect.bottom()),
            ),
            Align::Min,
        );
        if let (Some(name), Some(galley)) = (restart, star) {
            let star = parts::paint_text(
                ui.painter(),
                galley,
                Rect::from_min_max(pos2(text.right() + SPACE_1, rect.top()), rect.max),
                Align::Min,
            );
            ui.interact(star, Id::unique(("restart", label)), Sense::hover())
                .on_hover_text(name);
        }
        Rect::from_min_max(
            pos2(rect.left() + self.label_width + SPACE_5, rect.top()),
            rect.max,
        )
    }

    /// The text under the control of the last row, in the error colour, and
    /// the gap to the next row.
    pub fn message(&self, ui: &mut Ui, controls: Rect, text: &str) {
        ui.add_space(SPACE_1);
        let galley = ui.painter().layout(
            text.to_owned(),
            parts::body_font(ui),
            self.look.palette.error.to_color32(),
            controls.width(),
        );
        let (rect, _) =
            ui.allocate_exact_size(vec2(ui.available_width(), galley.size().y), Sense::hover());
        ui.painter().galley(
            pos2(controls.left(), rect.top()),
            galley,
            egui::Color32::PLACEHOLDER,
        );
        if self.reveal {
            let field = Rect::from_min_max(controls.min, pos2(controls.max.x, rect.bottom()));
            ui.scroll_to_rect(field, None);
        }
    }

    /// A check box at the start of `controls`.
    pub fn check(
        &self,
        ui: &mut Ui,
        controls: Rect,
        id: Id,
        checked: bool,
        name: &str,
    ) -> Response {
        let rect = Rect::from_min_size(
            controls.min,
            vec2(CHECK_SIZE, self.look.sizes.control_height),
        );
        at(ui, rect, |ui| {
            parts::check_box(ui, id, checked, name, true, self.look)
        })
    }

    /// The gap between two rows.
    pub fn gap(&self, ui: &mut Ui) {
        ui.add_space(SPACE_3);
    }

    /// The shape of the text fields of a form.
    pub fn shape(&self, end: bool, muted: bool) -> FieldShape {
        FieldShape {
            height: self.look.sizes.control_height,
            end,
            muted,
        }
    }

    /// A number box at the start of `controls`.
    #[allow(clippy::too_many_arguments)]
    pub fn number_box(
        &self,
        ui: &mut Ui,
        controls: Rect,
        id: Id,
        name: &str,
        placeholder: &str,
        text: &mut String,
        invalid: bool,
        muted: bool,
    ) -> Response {
        let width = NUMBER_BOX_WIDTH * 1.5;
        let rect = Rect::from_min_size(controls.min, vec2(width, self.look.sizes.control_height));
        let field = Field {
            id,
            width,
            placeholder,
            name,
            invalid,
            disabled: false,
        };
        let shape = self.shape(true, muted);
        at(ui, rect, |ui| {
            parts::text_field_shaped(ui, text, &field, shape, self.look)
        })
    }

    /// A text box over `rect`.
    #[allow(clippy::too_many_arguments)]
    pub fn text_box(
        &self,
        ui: &mut Ui,
        rect: Rect,
        id: Id,
        name: &str,
        text: &mut String,
        invalid: bool,
        disabled: bool,
        muted: bool,
    ) -> Response {
        let field = Field {
            id,
            width: rect.width(),
            placeholder: "",
            name,
            invalid,
            disabled,
        };
        let shape = self.shape(false, muted);
        at(ui, rect, |ui| {
            parts::text_field_shaped(ui, text, &field, shape, self.look)
        })
    }
}

/// The list that a select opens. `K` says which select it is.
#[derive(Debug)]
pub struct Popup<K> {
    pub key: K,
    labels: Vec<String>,
    /// The entry that the select holds, which carries a check mark.
    selected: Option<usize>,
    /// The select that opened it: the list goes under it, or above it.
    pub anchor: Rect,
    highlight: Option<usize>,
    /// The letters typed since the last pause, in lower case.
    typed: String,
    typed_at: f64,
    /// The list is to scroll to the highlighted entry.
    reveal: bool,
    scroll: f32,
    /// Tells this list's parts from those of the list before it.
    serial: u64,
}

/// What a list asks of the dialog.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PopupKey {
    None,
    Close,
    Choose(usize),
}

impl<K> Popup<K> {
    pub fn open(
        key: K,
        labels: Vec<String>,
        selected: Option<usize>,
        anchor: Rect,
        serial: u64,
    ) -> Self {
        Self {
            key,
            labels,
            selected,
            anchor,
            highlight: selected,
            typed: String::new(),
            typed_at: f64::NEG_INFINITY,
            reveal: true,
            scroll: 0.0,
            serial,
        }
    }

    /// Reads the keys of the frame, which are the list's while it is open: the
    /// arrows and Home, End and the Page keys move, Enter chooses, Escape and
    /// Tab close, and letters jump to the first entry that begins with them. A
    /// pause of a second starts a new word.
    pub fn read_keys(&mut self, ctx: &Context) -> PopupKey {
        let last = self.labels.len().saturating_sub(1);
        let (mut escape, mut enter) = (false, false);
        let mut step: Option<isize> = None;
        let mut jump = None;
        let mut typed = String::new();
        let now = ctx.input(|input| input.time);
        ctx.input_mut(|input| {
            escape = input.consume_key(Modifiers::NONE, Key::Escape)
                | input.consume_key(Modifiers::NONE, Key::Tab);
            enter = input.consume_key(Modifiers::NONE, Key::Enter);
            if input.consume_key(Modifiers::NONE, Key::ArrowDown) {
                step = Some(1);
            }
            if input.consume_key(Modifiers::NONE, Key::ArrowUp) {
                step = Some(-1);
            }
            if input.consume_key(Modifiers::NONE, Key::PageDown) {
                step = Some(LIST_ROWS as isize);
            }
            if input.consume_key(Modifiers::NONE, Key::PageUp) {
                step = Some(-(LIST_ROWS as isize));
            }
            if input.consume_key(Modifiers::NONE, Key::Home) {
                jump = Some(0);
            }
            if input.consume_key(Modifiers::NONE, Key::End) {
                jump = Some(last);
            }
            input.events.retain(|event| match event {
                Event::Text(text) => {
                    typed.push_str(text);
                    false
                }
                _ => true,
            });
        });
        if escape {
            return PopupKey::Close;
        }
        if enter {
            return self.highlight.map_or(PopupKey::Close, PopupKey::Choose);
        }
        if let Some(step) = step {
            let from = self
                .highlight
                .map_or(if step > 0 { -1 } else { 1 }, |at| at as isize);
            self.highlight = Some((from + step).clamp(0, last as isize) as usize);
            self.reveal = true;
        }
        if let Some(at) = jump {
            self.highlight = Some(at);
            self.reveal = true;
        }
        let typed: String = typed.chars().filter(|c| !c.is_control()).collect();
        if !typed.is_empty() {
            if now - self.typed_at > TYPE_AHEAD_SECONDS {
                self.typed.clear();
            }
            self.typed_at = now;
            self.typed.push_str(&typed.to_lowercase());
            if let Some(found) = self
                .labels
                .iter()
                .position(|label| label.to_lowercase().starts_with(&self.typed))
            {
                self.highlight = Some(found);
                self.reveal = true;
            }
        }
        PopupKey::None
    }

    /// Draws the list over everything, with a layer under it that takes a click
    /// beside it, which closes the list.
    pub fn show(&mut self, ctx: &Context, look: &Look) -> PopupKey {
        // The list is a menu of the mock, with the paddings of one.
        let (p, sizes) = (look.palette, &look.sizes);
        let item = sizes.menu_item_height;
        let window = ctx.content_rect();
        let frame = HAIRLINE + sizes.menu_padding;
        let width = self.anchor.width();

        // Under the select if the list fits there, else on the side that has
        // more room; a list that does not fit scrolls.
        let below = window.bottom() - self.anchor.bottom() - sizes.menu_drop;
        let above = self.anchor.top() - window.top() - sizes.menu_drop;
        let wanted = self.labels.len().min(LIST_ROWS) as f32 * item + 2.0 * frame;
        let under = wanted <= below || below >= above;
        let room = if under { below } else { above };
        let height = wanted
            .min(room.max(item + 2.0 * frame))
            .max(item + 2.0 * frame);
        let height = (((height - 2.0 * frame) / item).floor().max(1.0)) * item + 2.0 * frame;
        let top = if under {
            self.anchor.bottom() + sizes.menu_drop
        } else {
            self.anchor.top() - sizes.menu_drop - height
        };
        let rect = Rect::from_min_size(pos2(self.anchor.left(), top), vec2(width, height));

        let mut key = PopupKey::None;
        let beside = Area::new(Id::unique(("selectbeside", self.serial)))
            .order(Order::Tooltip)
            .movable(false)
            .constrain(false)
            .fade_in(false)
            .fixed_pos(window.min)
            .sense(Sense::hover())
            .show(ctx, |ui| {
                let response = ui.allocate_rect(window, Sense::CLICK);
                response.widget_info(|| WidgetInfo::labeled(Role::GenericContainer, false, ""));
                response
            })
            .inner;
        if beside.clicked() || beside.secondary_clicked() {
            return PopupKey::Close;
        }

        let moved = ctx.input(|input| input.pointer.delta() != egui::Vec2::ZERO);
        Area::new(Id::unique(("selectlist", self.serial)))
            .order(Order::Tooltip)
            .movable(false)
            .constrain(false)
            .fade_in(false)
            .fixed_pos(rect.min)
            .sense(Sense::hover())
            .show(ctx, |ui| {
                let (rect, _) = ui.allocate_exact_size(rect.size(), Sense::hover());
                let painter = ui.painter().clone();
                let radius = CornerRadius::same(RADIUS_LG as u8);
                painter.add(crate::gui::style::shadow(p.shadow_popup).as_shape(rect, radius));
                painter.rect_filled(rect, radius, p.popup.to_color32());
                painter.rect_stroke(
                    rect,
                    radius,
                    Stroke::new(HAIRLINE, p.border.to_color32()),
                    StrokeKind::Inside,
                );
                let list = rect.shrink2(vec2(frame, frame));
                let view = list.height();
                let mut area = ScrollArea::vertical()
                    .id_salt(("selectscroll", self.serial))
                    .auto_shrink(false);
                if self.reveal
                    && let Some(at) = self.highlight
                {
                    let start = at as f32 * item;
                    if start < self.scroll {
                        self.scroll = start;
                    } else if start + item > self.scroll + view {
                        self.scroll = start + item - view;
                    }
                    area = area.vertical_scroll_offset(self.scroll);
                    self.reveal = false;
                }
                let font = parts::body_font(ui);
                let marked = self.selected;
                let highlight = self.highlight;
                let mut hovered = None;
                let output = at(ui, list, |ui| {
                    // Entries touch each other; `show_rows` counts the spacing too.
                    ui.spacing_mut().item_spacing = vec2(0.0, 0.0);
                    area.show_rows(ui, item, self.labels.len(), |ui, range| {
                        for index in range {
                            let (row, _) = ui.allocate_exact_size(
                                vec2(ui.available_width(), item),
                                Sense::hover(),
                            );
                            let id = Id::unique(("selectitem", self.serial, index));
                            let response = ui.interact(row, id, Sense::click());
                            let label = &self.labels[index];
                            response.widget_info(|| {
                                WidgetInfo::selected(
                                    Role::ListBoxOption,
                                    true,
                                    marked == Some(index),
                                    label,
                                )
                            });
                            if response.hovered() && moved {
                                hovered = Some(index);
                            }
                            let radius = CornerRadius::same(RADIUS_MD as u8);
                            if response.is_pointer_button_down_on() {
                                ui.painter().rect_filled(row, radius, p.press.to_color32());
                            } else if highlight == Some(index) {
                                ui.painter().rect_filled(row, radius, p.hover.to_color32());
                            }
                            if marked == Some(index) {
                                icons::paint(
                                    ui.painter(),
                                    Icon::Check,
                                    parts::icon_rect(pos2(
                                        row.left() + sizes.menu_item_padding + ICON_SIZE / 2.0,
                                        row.center().y,
                                    )),
                                    p.muted.to_color32(),
                                );
                            }
                            let start = row.left()
                                + sizes.menu_item_padding
                                + ICON_SIZE
                                + sizes.menu_item_gap;
                            let galley = parts::elided(
                                ui.painter(),
                                label,
                                font.clone(),
                                p.text.to_color32(),
                                row.right() - sizes.menu_item_padding - start,
                            );
                            parts::paint_text(
                                ui.painter(),
                                galley,
                                Rect::from_min_max(pos2(start, row.top()), row.max),
                                Align::Min,
                            );
                            if response.clicked() {
                                key = PopupKey::Choose(index);
                            }
                        }
                    })
                });
                self.scroll = output.state.clamped_offset().y;
                if let Some(index) = hovered {
                    self.highlight = Some(index);
                }
            });
        key
    }
}
