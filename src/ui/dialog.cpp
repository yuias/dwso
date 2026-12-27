#include "ui/dialog.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "contract/translator.h"
#include "ui/look_icons.h"
#include "ui/parts.h"
#include "ui/text_field.h"

namespace dwso {
namespace {

// `.fact-grid`, the label column.
constexpr float kFactLabelWidth = 12 * kChWidth;

// The height of one line of a style. A sizes token is raised to the line of the interface font only.
float lineOf(Frame& frame, const TextStyle& style) { return std::ceil(frame.text.get(" ", style).height()); }

Block wrapped(Frame& frame, float width, std::string text, const TextStyle& style, const Color& color) {
    const TextLimit limit{.kind = TextLimit::Kind::Wrap, .width = width};
    const float height = frame.text.get(text, style, limit).height();
    return {.height = height, .draw = [text = std::move(text), style, color, limit](Frame& in, const Rect& rect) {
                in.canvas.drawText(in.text.get(text, style, limit), {.x = rect.x, .y = rect.y}, color);
            }};
}

}  // namespace

size_t drawDialog(Frame& frame, const Rect& room, Dialog& dialog) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const float border = sizes.hairline;
    const float padding = sizes.dialog_padding;
    const DialogView view = dialog.view(frame, sizes.dialog_width - 2 * (padding + border));

    // The header reaches over the top and right padding by the margin of the close button.
    const float top = border + padding - sizes.space_2;
    const float under_header = (view.fixed ? sizes.space_5 : sizes.space_6) - sizes.space_4;
    const float above_footer = view.fixed ? sizes.space_5 : sizes.space_6;
    const float around =
            top + sizes.icon_btn_size + under_header + above_footer + sizes.dialog_button_height + padding + border;
    float body = 0;
    for (size_t i = 0; i < view.body.size(); ++i) {
        body += view.body[i].height + (i == 0 ? 0 : view.body[i].gap);
    }
    float width = view.wide ? sizes.dialog_wide_width : sizes.dialog_width;
    float height = around + body;
    const float most = room.height - 2 * sizes.space_2;
    if (view.fixed) {
        width = view.fixed->width;
        height = std::min(view.fixed->height, most);
        body = height - around;
    }
    // Less than the body where the card is higher than its room.
    float seen = body;
    if (!view.fixed && height > most) {
        seen = std::max(0.0F, most - around);
        height = around + seen;
    }
    const Rect card{.x = std::round(room.x + (room.width - width) / 2),
                    .y = std::max(room.y, std::round(room.y + (room.height - height) / 2)),
                    .width = width,
                    .height = height};

    frame.canvas.fillRect(room, p.scrim);
    frame.canvas.dropShadow(card, sizes.radius_lg, p.shadow_dialog);
    frame.canvas.fillRect(card, p.popup, sizes.radius_lg);
    frame.canvas.strokeRect(card, p.border, sizes.hairline, sizes.radius_lg);

    const float left = card.x + border + padding;
    const float inside = width - 2 * (border + padding);
    float y = card.y + top;
    const float side = sizes.icon_btn_size;
    const Rect close{.x = left + inside + sizes.space_2 - side, .y = y, .width = side, .height = side};
    parts::tippedText(frame, {.kind = "dialog-title"}, view.title, frame.look.title, p.text,
                      {.x = left, .y = y, .width = close.x - left, .height = side});
    parts::iconButton(frame, {.kind = "dialog-close"}, close, IconName::Close,
                      frame.snapshot.translator->text("gui-close"));
    y += side + under_header;

    const bool scrolls = body > seen;
    // As wide as the card, so that the bar lies in the padding, beside the blocks.
    const ScrollArea area{.id = {.kind = "dialog-scroll"},
                          .view = {.x = card.x + border, .y = y, .width = width - 2 * border, .height = seen},
                          .content_width = width - 2 * border,
                          .content_height = body,
                          .state = &dialog.bodyScroll(),
                          .row = sizes.row_height};
    float at = y;
    if (scrolls) {
        frame.addScroll(area);
        frame.pushClip(area.view);
        at -= area.state->y;
    }
    for (size_t i = 0; i < view.body.size(); ++i) {
        if (i > 0) at += view.body[i].gap;
        const float block = view.fixed ? body : view.body[i].height;
        view.body[i].draw(frame, {.x = left, .y = at, .width = inside, .height = block});
        at += block;
    }
    if (scrolls) {
        frame.popClip();
        parts::scrollBars(frame, area);
    }
    y += seen + above_footer;

    std::vector<Rect> places(view.buttons.size());
    float start = left;
    float end = left + inside;
    for (size_t i = 0; i < view.buttons.size(); ++i) {
        if (!view.buttons[i].left) continue;
        places[i] = {.x = start, .y = y, .width = parts::textButtonWidth(frame, view.buttons[i].label)};
        start += places[i].width + sizes.space_4;
    }
    for (size_t i = view.buttons.size(); i-- > 0;) {
        if (view.buttons[i].left) continue;
        const float wide = parts::textButtonWidth(frame, view.buttons[i].label);
        end -= wide;
        places[i] = {.x = end, .y = y, .width = wide};
        end -= sizes.space_4;
    }
    // In the order of the list, which is that of Tab.
    for (size_t i = 0; i < view.buttons.size(); ++i) {
        const DialogButton& button = view.buttons[i];
        places[i].height = sizes.dialog_button_height;
        parts::textButton(frame, {.kind = "button", .key = std::to_string(i)}, places[i], button.label, button.primary,
                          button.enabled, button.tooltip);
    }
    return view.default_button;
}

std::vector<Block> fieldBlocks(Frame& frame, float width, Field field) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    field.field->setInvalid(!field.message.empty());
    std::vector<Block> blocks;
    blocks.push_back({.gap = sizes.space_5,
                      .height = sizes.leading_md,
                      .draw = [label = field.label](Frame& in, const Rect& rect) {
                          parts::text(in, label, in.look.body, in.look.palette.muted, rect);
                      }});
    blocks.push_back(
            {.gap = sizes.space_2,
             .height = sizes.dialog_control_height,
             .draw = [id = field.id, input = field.field, name = field.label, tooltip = field.tooltip](
                             Frame& in, const Rect& rect) { parts::field(in, id, rect, *input, name, tooltip); }});
    if (!field.message.empty()) {
        blocks.push_back(wrapped(frame, width, std::move(field.message), frame.look.small_text, p.error));
        blocks.back().gap = sizes.space_2;
    } else if (!field.hint.empty()) {
        blocks.push_back(paragraph(frame, width, field.hint, true));
        blocks.back().gap = sizes.space_2 + sizes.space_1;
    }
    return blocks;
}

Block paragraph(Frame& frame, float width, std::string_view text, bool hint) {
    const Look& look = frame.look;
    Block block = wrapped(frame, width, std::string(text), hint ? look.small_text : look.body,
                          hint ? look.palette.muted : look.palette.text);
    block.gap = look.sizes.space_5;
    return block;
}

Block fact(Frame& frame, std::string key, std::string name, std::string value, bool muted) {
    return {.gap = frame.look.sizes.space_3,
            .height = frame.look.sizes.leading_md,
            .draw = [key = std::move(key), name = std::move(name), value = std::move(value), muted](Frame& in,
                                                                                                    const Rect& rect) {
                const tokens::Palette& p = in.look.palette;
                parts::tippedText(in, {.kind = "fact-name", .key = key}, name, in.look.body, p.muted,
                                  {.x = rect.x, .y = rect.y, .width = kFactLabelWidth, .height = rect.height});
                const float start = rect.x + kFactLabelWidth + in.look.sizes.space_5;
                parts::tippedText(
                        in, {.kind = "fact", .key = key}, value, in.look.body, muted ? p.muted : p.text,
                        {.x = start, .y = rect.y, .width = rect.x + rect.width - start, .height = rect.height});
            }};
}

Block note(Frame& frame, float width, std::string text) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const float inset = sizes.space_3 + sizes.icon_size + sizes.space_3;
    const TextLimit limit{.kind = TextLimit::Kind::Wrap, .width = width - inset - sizes.space_3};
    const float height = frame.text.get(text, frame.look.body, limit).height() + 2 * sizes.space_3;
    return {.gap = sizes.space_5,
            .height = height,
            .draw = [text = std::move(text), limit, inset](Frame& in, const Rect& rect) {
                const tokens::Palette& p = in.look.palette;
                const tokens::Sizes& s = in.look.sizes;
                in.canvas.fillRect(rect, p.error_soft, s.radius_md);
                // The icon stands at the first line.
                parts::icon(in, IconName::Error,
                            {.x = rect.x + s.space_3 + s.icon_size / 2,
                             .y = rect.y + s.space_3 + lineOf(in, in.look.body) / 2},
                            p.status_error);
                in.canvas.drawText(in.text.get(text, in.look.body, limit),
                                   {.x = rect.x + inset, .y = rect.y + s.space_3}, p.text);
            }};
}

}  // namespace dwso
