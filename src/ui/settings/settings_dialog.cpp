#include "ui/settings/settings_dialog.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "base/lowercase.h"
#include "contract/intent.h"
#include "contract/notice_text.h"
#include "contract/snapshot.h"
#include "ui/look_icons.h"
#include "ui/parts.h"
#include "ui/settings/form.h"

namespace dwso {
namespace {

constexpr size_t kReloadButton = 0;
constexpr size_t kCancelButton = 1;
constexpr size_t kOkButton = 2;
constexpr size_t kTabCount = 5;
constexpr size_t kPageLines = 10;
// A pause this long between two letters starts a new word to look for.
constexpr std::chrono::seconds kTypePause{1};
constexpr std::string_view kLogFontDefault = "Consolas";

constexpr std::array<std::string_view, kTabCount> kTabTexts = {"settings-tab-general", "settings-tab-downloads",
                                                               "settings-tab-scripts", "settings-tab-folders",
                                                               "gui-tab-appearance"};
constexpr std::array<ReferrerPolicy, 5> kPolicies = {ReferrerPolicy::None, ReferrerPolicy::SameAsUrl,
                                                     ReferrerPolicy::UrlPath, ReferrerPolicy::UrlOrigin,
                                                     ReferrerPolicy::Custom};
constexpr std::array<std::string_view, 3> kOnCloseValues = {"exit", "ask", "tray"};
constexpr std::array<std::string_view, 3> kThemeValues = {"system", "light", "dark"};
constexpr std::array<std::string_view, 2> kDensityValues = {"compact", "comfortable"};
constexpr std::array<std::string_view, 2> kDrawingValues = {"software", "gpu"};
constexpr std::array<std::string_view, 2> kLanguageValues = {"en", "ja"};
constexpr std::array<std::string_view, 2> kLanguageNames = {"English", "日本語"};

ElementId settingId(std::string_view name) { return {.kind = "setting", .key = std::string(name)}; }
ElementId tabId(Tab tab) { return {.kind = "tab", .key = std::to_string(static_cast<int>(tab))}; }

}  // namespace

const SettingsDialog::Info& SettingsDialog::info(Setting setting) {
    using enum Setting;
    using enum Control;
    // In the order of the enumerators, which is that of the rows.
    static constexpr std::array<Info, 18> kRows = {{
            {Language, Tab::General, Select, "language", "settings-app-language"},
            {SkipPreview, Tab::General, Check, "skip-preview", "settings-app-skip-download-preview"},
            {OnClose, Tab::General, Select, "on-close", "gui-on-close"},
            {DefaultDirectory, Tab::Downloads, Text, "default-directory", "settings-app-default-directory"},
            {MaxConcurrent, Tab::Downloads, Number, "max-concurrent", "settings-app-max-concurrent"},
            {MaxPerFolder, Tab::Downloads, Number, "max-per-folder", "settings-app-max-concurrent-per-folder"},
            {MaxFolders, Tab::Downloads, Number, "max-active-folders", "settings-app-max-active-folders"},
            {RetryCount, Tab::Downloads, Number, "retry-count", "settings-app-retry-count"},
            {UserAgent, Tab::Downloads, Text, "user-agent", "settings-app-user-agent"},
            {ReferrerPolicy, Tab::Downloads, Select, "referrer-policy", "settings-app-referrer-policy"},
            {ReferrerCustom, Tab::Downloads, Text, "referrer-custom", "settings-app-referrer-policy"},
            {Theme, Tab::Appearance, Select, "theme", "gui-theme"},
            {Density, Tab::Appearance, Select, "density", "gui-density"},
            {Drawing, Tab::Appearance, Select, "drawing", "gui-drawing"},
            {Font, Tab::Appearance, Select, "font", "gui-font"},
            {FontSize, Tab::Appearance, Number, "font-size", "gui-font-size"},
            {LogFont, Tab::Appearance, Select, "log-font", "gui-log-font"},
            {LogFontSize, Tab::Appearance, Number, "log-font-size", "gui-log-font-size"},
    }};
    return kRows.at(static_cast<size_t>(setting));
}

std::optional<Number> SettingsDialog::numberOf(Setting setting) {
    using Kind = Number::Kind;
    switch (setting) {
        case Setting::MaxConcurrent: return Number{.kind = Kind::MaxConcurrent};
        case Setting::MaxPerFolder: return Number{.kind = Kind::MaxPerFolder};
        case Setting::MaxFolders: return Number{.kind = Kind::MaxFolders};
        case Setting::RetryCount: return Number{.kind = Kind::RetryCount};
        case Setting::FontSize: return Number{.kind = Kind::FontSize};
        case Setting::LogFontSize: return Number{.kind = Kind::LogFontSize};
        default: return std::nullopt;
    }
}

std::optional<SettingsDialog::Setting> SettingsDialog::settingOf(const ElementId& id) {
    if (id.kind != "setting") return std::nullopt;
    for (int i = 0; i <= static_cast<int>(Setting::LogFontSize); ++i) {
        if (info(static_cast<Setting>(i)).name == id.key) return static_cast<Setting>(i);
    }
    return std::nullopt;
}

SettingsDialog::SettingsDialog(FieldHost& host, Config config, std::vector<std::string> families)
    : host_(host), draft_(std::move(config)), families_(std::move(families)) {}

void SettingsDialog::setStyle(const Look& look) {
    style_ = look.body;
    for (auto& [setting, input] : fields_) input.setStyle(style_);
}

void SettingsDialog::notice(Notice shown) { notice_ = std::pair(std::move(shown), draft_.revision()); }

std::optional<SelectList> SettingsDialog::list() {
    if (!list_) return std::nullopt;
    return SelectList{.panel = &list_->panel, .anchor = settingId(info(list_->setting).name)};
}

SettingsDialog::Choices SettingsDialog::choices(Setting setting, const Translator& t) const {
    const Config& config = draft_.config();
    Choices found;
    const auto texts = [&](std::initializer_list<std::string_view> ids) {
        for (const std::string_view id : ids) found.labels.push_back(t.text(id));
    };
    switch (setting) {
        case Setting::Language:
            found.labels.assign(kLanguageNames.begin(), kLanguageNames.end());
            for (size_t i = 0; i < kLanguageValues.size(); ++i) {
                if (config.general.language == kLanguageValues[i]) found.selected = i;
            }
            break;
        case Setting::OnClose:
            texts({"gui-on-close-exit", "gui-on-close-ask", "gui-on-close-tray"});
            found.selected = static_cast<size_t>(config.gui.onCloseChoice());
            break;
        case Setting::ReferrerPolicy:
            texts({"settings-referrer-none", "settings-referrer-same-as-url", "settings-referrer-url-path",
                   "settings-referrer-url-origin", "settings-referrer-custom"});
            found.selected = static_cast<size_t>(std::ranges::find(kPolicies, config.download.referrer.policy) -
                                                 kPolicies.begin());
            break;
        case Setting::Theme:
            texts({"gui-theme-system", "gui-theme-light", "gui-theme-dark"});
            found.selected = static_cast<size_t>(config.gui.themeChoice());
            break;
        case Setting::Density:
            texts({"gui-density-compact", "gui-density-comfortable"});
            found.selected = static_cast<size_t>(config.gui.densityChoice());
            break;
        case Setting::Drawing:
            texts({"gui-drawing-software", "gui-drawing-gpu"});
            found.selected = static_cast<size_t>(config.gui.drawingChoice());
            break;
        case Setting::Font:
        case Setting::LogFont: {
            const bool log = setting == Setting::LogFont;
            const std::string& current = log ? config.gui.log_font_family : config.gui.font_family;
            found.labels.push_back(log ? std::string(kLogFontDefault) : t.text("gui-font-default"));
            if (current.empty()) found.selected = 0;
            const std::string wanted = toLowercase(current);
            for (const std::string& family : families_) {
                // It is the first entry of the log already.
                if (log && family == kLogFontDefault) continue;
                if (!current.empty() && toLowercase(family) == wanted) found.selected = found.labels.size();
                found.labels.push_back(family);
            }
            break;
        }
        default: break;
    }
    return found;
}

std::string SettingsDialog::shownValue(Setting setting, const Translator& t) const {
    const Gui& gui = draft_.config().gui;
    // The fonts are not listed for every frame.
    if (setting == Setting::Font) return gui.font_family.empty() ? t.text("gui-font-default") : gui.font_family;
    if (setting == Setting::LogFont) {
        return gui.log_font_family.empty() ? std::string(kLogFontDefault) : gui.log_font_family;
    }
    Choices found = choices(setting, t);
    if (found.selected) return std::move(found.labels.at(*found.selected));
    // Only the language can be none of its choices.
    return draft_.config().general.language;
}

void SettingsDialog::choose(Setting setting, size_t index) {
    switch (setting) {
        case Setting::Language: draft_.edit().general.language = kLanguageValues.at(index); break;
        case Setting::OnClose: draft_.edit().gui.on_close = kOnCloseValues.at(index); break;
        case Setting::ReferrerPolicy: draft_.edit().download.referrer.policy = kPolicies.at(index); break;
        case Setting::Theme: draft_.edit().gui.theme = kThemeValues.at(index); break;
        case Setting::Density: draft_.edit().gui.density = kDensityValues.at(index); break;
        case Setting::Drawing: draft_.edit().gui.drawing = kDrawingValues.at(index); break;
        case Setting::Font:
        case Setting::LogFont: {
            const std::string family = index == 0 ? std::string() : list_->panel.lines.at(index).label;
            Gui& gui = draft_.edit().gui;
            (setting == Setting::Font ? gui.font_family : gui.log_font_family) = family;
            break;
        }
        default: break;
    }
}

void SettingsDialog::open(Setting setting, const Translator& t, bool keyboard) {
    const Choices found = choices(setting, t);
    OpenList opened{.setting = setting, .panel = {}};
    for (size_t i = 0; i < found.labels.size(); ++i) {
        opened.panel.lines.push_back({.label = found.labels[i], .mark = found.selected == i});
    }
    opened.panel.highlight = found.selected;
    opened.panel.keyboard = keyboard;
    opened.panel.reveal = true;
    list_ = std::move(opened);
    prefix_.clear();
}

bool SettingsDialog::keyInList(const KeyEvent& event) {
    // What is left to Windows also gives the letters that are typed into the list.
    if (event.alt || event.ctrl) return false;
    Panel& panel = list_->panel;
    switch (event.key) {
        case Key::Up:
        case Key::Down:
        case Key::Home:
        case Key::End: stepPanel(panel, event.key); return true;
        case Key::PageUp:
        case Key::PageDown: {
            const size_t last = panel.lines.size() - 1;
            const size_t at = panel.highlight.value_or(0);
            panel.highlight =
                    event.key == Key::PageUp ? at - std::min(at, kPageLines) : std::min(last, at + kPageLines);
            panel.keyboard = true;
            panel.reveal = true;
            return true;
        }
        case Key::Enter:
            if (event.repeat) return true;
            if (panel.highlight) choose(list_->setting, *panel.highlight);
            list_.reset();
            return true;
        case Key::Escape:
        case Key::Tab:
            if (!event.repeat) list_.reset();
            return true;
        default: return false;
    }
}

bool SettingsDialog::key(const KeyEvent& event, const std::optional<ElementId>& focus, DialogContext& context) {
    if (list_) return keyInList(event);
    if (event.alt || event.ctrl || event.shift || !focus) return false;
    if (focus->kind == "tab" && (event.key == Key::Left || event.key == Key::Right)) {
        const size_t step = event.key == Key::Right ? 1 : kTabCount - 1;
        selectTab(static_cast<Tab>((static_cast<size_t>(tab_) + step) % kTabCount));
        wanted_ = tabId(tab_);
        return true;
    }
    const std::optional<Setting> setting = settingOf(*focus);
    if (event.key == Key::Down && setting && info(*setting).control == Control::Select && !pending_) {
        open(*setting, *context.snapshot.translator, true);
        return true;
    }
    return false;
}

void SettingsDialog::typed(std::string_view text, DialogContext& context) {
    // Enter, Tab and the like arrive as control characters too.
    if (!list_ || text.empty() || static_cast<unsigned char>(text.front()) < ' ') return;
    const std::chrono::steady_clock::time_point now = context.host.now();
    if (now - typed_at_ > kTypePause) prefix_.clear();
    typed_at_ = now;
    prefix_ += toLowercase(text);
    Panel& panel = list_->panel;
    for (size_t i = 0; i < panel.lines.size(); ++i) {
        if (!toLowercase(panel.lines[i].label).starts_with(prefix_)) continue;
        panel.highlight = i;
        panel.keyboard = true;
        panel.reveal = true;
        break;
    }
}

void SettingsDialog::click(const ElementId& id, DialogContext& context) {
    if (list_) {
        // The scroll bar of the list is used without closing it.
        if (id.kind == "option") choose(list_->setting, static_cast<size_t>(std::stoul(id.key)));
        if (id.kind == "option" || id.kind == "beside") list_.reset();
        return;
    }
    if (id.kind == "tab") {
        selectTab(static_cast<Tab>(std::stoi(id.key)));
        wanted_ = id;
        return;
    }
    const std::optional<Setting> setting = settingOf(id);
    if (!setting || pending_) return;
    if (info(*setting).control == Control::Check) {
        bool& checked = draft_.edit().general.skip_download_preview;
        checked = !checked;
    } else if (info(*setting).control == Control::Select) {
        open(*setting, *context.snapshot.translator, false);
    }
}

void SettingsDialog::selectTab(Tab tab) { tab_ = tab; }

void SettingsDialog::show(Setting setting) {
    tab_ = info(setting).tab;
    wanted_ = settingId(info(setting).name);
    reveal_ = setting;
}

After SettingsDialog::press(size_t button, DialogContext& context) {
    if (button == kCancelButton) return After::Close;
    if (button == kReloadButton) {
        problem_.reset();
        notice_.reset();
        context.host.send(intent::ReloadConfig{});
        return After::Stay;
    }
    if (button != kOkButton || pending_) return After::Stay;
    if (const std::optional<Number> wrong = draft_.firstWrong()) {
        problem_ = Problem{.cause = *wrong, .revision = draft_.revision()};
        for (int i = 0; i <= static_cast<int>(Setting::LogFontSize); ++i) {
            if (numberOf(static_cast<Setting>(i)) == *wrong) problem_->row = static_cast<Setting>(i);
        }
        if (problem_->row) show(*problem_->row);
        return After::Stay;
    }
    if (!draft_.changed()) return After::Close;
    // A card that is set already is not asked about, so that the other settings can be changed while it fails.
    const Drawing drawing = draft_.config().gui.drawingChoice();
    if (drawing == Drawing::Gpu && drawing != draft_.original().gui.drawingChoice()) {
        if (const auto usable = context.host.checkDrawing(drawing); !usable) {
            problem_ = Problem{.row = Setting::Drawing, .cause = usable.error(), .revision = draft_.revision()};
            show(Setting::Drawing);
            return After::Stay;
        }
    }
    problem_.reset();
    notice_.reset();
    pending_ = ++context.requests;
    // At once, so that nothing is typed into the draft between this and the next frame.
    for (auto& [setting, input] : fields_) input.setEnabled(false);
    context.host.send(
            intent::ApplySettings{.request = *pending_, .original = draft_.original(), .draft = draft_.config()});
    return After::Stay;
}

After SettingsDialog::onEvent(const UiEvent& event, DialogContext& /*context*/) {
    if (const auto* answer = std::get_if<ui_event::SettingsApplied>(&event);
        answer != nullptr && pending_ == answer->request) {
        pending_.reset();
        if (!answer->refusal) return After::Close;
        for (auto& [setting, input] : fields_) input.setEnabled(true);
        problem_ = Problem{.cause = answer->refusal->refusal, .revision = draft_.revision()};
        if (const std::optional<SettingsTarget>& target = answer->refusal->target) {
            if (const auto* app = std::get_if<AppSettingsField>(&*target)) {
                switch (*app) {
                    case AppSettingsField::Language: problem_->row = Setting::Language; break;
                    case AppSettingsField::SkipDownloadPreview: problem_->row = Setting::SkipPreview; break;
                    case AppSettingsField::UserAgent: problem_->row = Setting::UserAgent; break;
                    case AppSettingsField::ReferrerPolicy: problem_->row = Setting::ReferrerPolicy; break;
                    case AppSettingsField::RetryCount: problem_->row = Setting::RetryCount; break;
                    case AppSettingsField::MaxConcurrent: problem_->row = Setting::MaxConcurrent; break;
                    case AppSettingsField::MaxConcurrentPerFolder: problem_->row = Setting::MaxPerFolder; break;
                    case AppSettingsField::MaxActiveFolders: problem_->row = Setting::MaxFolders; break;
                    case AppSettingsField::DefaultDirectory: problem_->row = Setting::DefaultDirectory; break;
                    // Its tab has no rows yet.
                    case AppSettingsField::ScriptsEnabled: break;
                }
            }
        }
        if (problem_->row) show(*problem_->row);
    } else if (const auto* read = std::get_if<ui_event::SettingsRead>(&event)) {
        draft_.rebase(read->config);
        // A composition is not in the text yet; it becomes a change of the user when it is completed.
        for (auto& [setting, input] : fields_) {
            if (input.composing()) continue;
            if (const std::string text = fieldText(setting); input.text() != text) input.setText(text);
        }
    }
    return After::Stay;
}

std::string SettingsDialog::fieldText(Setting setting) const {
    if (const std::optional<Number> number = numberOf(setting)) return draft_.text(*number);
    const Download& download = draft_.config().download;
    if (setting == Setting::DefaultDirectory) return download.default_directory;
    if (setting == Setting::UserAgent) return download.user_agent;
    return download.referrer.custom;
}

TextField& SettingsDialog::field(Setting setting, Frame& frame) {
    const auto [at, made] = fields_.try_emplace(setting, host_);
    TextField& input = at->second;
    if (made) {
        input.setStyle(style_);
        const std::optional<Number> number = numberOf(setting);
        input.setAlignRight(number.has_value());
        if (number && number->optional()) {
            input.setPlaceholder(frame.snapshot.translator->text("settings-value-not-set"));
        }
        input.setText(fieldText(setting));
        // A number is short, and the next digit goes behind it. A long text shows its start.
        if (number) input.select(input.text().size(), input.text().size());
        input.setOnChange([this, setting] {
            const std::string& text = fields_.at(setting).text();
            if (const std::optional<Number> numbered = numberOf(setting)) {
                draft_.type(*numbered, text);
                return;
            }
            Download& download = draft_.edit().download;
            if (setting == Setting::DefaultDirectory) {
                download.default_directory = text;
            } else if (setting == Setting::UserAgent) {
                download.user_agent = text;
            } else {
                download.referrer.custom = text;
            }
        });
    }
    input.setEnabled(!pending_);
    return input;
}

const SettingsDialog::Problem* SettingsDialog::problem() const {
    return problem_ && problem_->revision == draft_.revision() ? &*problem_ : nullptr;
}

std::string SettingsDialog::message(const Problem& problem, const Translator& t) const {
    if (const auto* refusal = std::get_if<Refusal>(&problem.cause)) {
        return noticeText(t, notice::Failed{.refusal = *refusal});
    }
    if (const auto* card = std::get_if<std::string>(&problem.cause)) {
        return t.text("gui-drawing-failed", {{"error", *card}});
    }
    const Number& number = std::get<Number>(problem.cause);
    if (number.fontSize()) {
        return t.text("gui-font-size-invalid", {{"min", std::to_string(Gui{.font_size = 0}.fontSize())},
                                                {"max", std::to_string(Gui{.font_size = UINT32_MAX}.fontSize())}});
    }
    return t.text(number.optional() ? "settings-invalid-number-optional" : "settings-invalid-number",
                  {{"value", draft_.text(number)}});
}

DialogView SettingsDialog::view(Frame& frame, float /*width*/) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    std::string blocked;
    if (frame.snapshot.active) {
        blocked = t.text("cmd-error-reload-active-downloads");
    } else if (draft_.changed()) {
        blocked = t.text("gui-reload-unsaved");
    }
    return {.title = t.text("gui-cmd-settings"),
            .body = {{.draw = [this](Frame& in, const Rect& area) { drawBody(in, area); }}},
            .buttons = {{.label = t.text("gui-reload-config"),
                         .enabled = blocked.empty() && !pending_,
                         .left = true,
                         .tooltip = blocked},
                        {.label = t.text("dialog-choice-cancel")},
                        {.label = t.text("gui-ok"), .primary = true, .enabled = !pending_}},
            .default_button = kOkButton,
            .fixed = Size{.width = sizes.settings_width, .height = sizes.settings_height}};
}

void SettingsDialog::drawBody(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    drawTabs(frame, {.x = area.x, .y = area.y, .width = area.width, .height = sizes.tab_height});

    // The note above the footer: a refusal that has no row, else a notice.
    std::string text;
    bool error = true;
    if (const Problem* const found = problem(); found != nullptr && !found->row) {
        text = message(*found, t);
    } else if (notice_ && notice_->second == draft_.revision()) {
        text = noticeText(t, notice_->first);
        error = isError(notice_->first);
    }
    float bottom = area.y + area.height;
    if (!text.empty()) {
        const float height = parts::noteHeight(frame, area.width, text);
        parts::note(frame, {.x = area.x, .y = bottom - height, .width = area.width, .height = height}, text, error);
        bottom -= height + sizes.space_5;
    }
    const float top = area.y + sizes.tab_height + sizes.space_5;
    drawRows(frame, {.x = area.x, .y = top, .width = area.width, .height = std::max(0.0F, bottom - top)});
}

void SettingsDialog::drawTabs(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    frame.canvas.fillRect(
            {.x = area.x, .y = area.y + area.height - sizes.hairline, .width = area.width, .height = sizes.hairline},
            frame.look.palette.line);
    const Problem* const found = problem();
    float x = area.x;
    for (size_t i = 0; i < kTabCount; ++i) {
        const Tab tab = static_cast<Tab>(i);
        const std::string label = t.text(kTabTexts[i]);
        const bool marked = found != nullptr && found->row && info(*found->row).tab == tab;
        const Rect place{.x = x, .y = area.y, .width = parts::tabWidth(frame, label, marked), .height = area.height};
        parts::tab(frame, tabId(tab), place, label, tab == tab_, marked);
        x += place.width + sizes.space_1;
    }
}

void SettingsDialog::drawRows(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    struct Row {
        Setting setting;
        form::Label label;
        std::string message{};
        float height = 0;
    };
    std::vector<Row> rows;
    std::vector<form::Label> labels;
    const Problem* const found = problem();
    for (int i = 0; i <= static_cast<int>(Setting::LogFontSize); ++i) {
        const Setting setting = static_cast<Setting>(i);
        if (info(setting).tab != tab_ || setting == Setting::ReferrerCustom) continue;
        const form::Label label{.text = t.text(info(setting).label), .restart = setting == Setting::RetryCount};
        labels.push_back(label);
        Row row{.setting = setting, .label = label};
        if (found != nullptr && found->row == setting) row.message = message(*found, t);
        rows.push_back(std::move(row));
    }

    const float label_width = form::labelColumn(frame, labels);
    float control_width = area.width - label_width - sizes.space_5;
    const auto measure = [&] {
        float height = 0;
        for (Row& row : rows) {
            row.height = form::rowHeight(frame, control_width, row.message);
            height += row.height + (height == 0 ? 0 : sizes.space_3);
        }
        return height;
    };
    float content = measure();
    // The controls keep clear of the bar while it shows.
    if (content > area.height) {
        control_width -= sizes.scrollbar_width + sizes.space_3;
        content = measure();
    }
    const float width = label_width + sizes.space_5 + control_width;

    ScrollState& scroll = scroll_[static_cast<size_t>(tab_)];
    if (reveal_) {
        float top = 0;
        for (const Row& row : rows) {
            if (row.setting == *reveal_) {
                scroll.y = std::min(std::max(scroll.y, top + row.height - area.height), top);
                break;
            }
            top += row.height + sizes.space_3;
        }
        reveal_.reset();
    }
    const ScrollArea view{.id = {.kind = "settings-scroll", .key = std::to_string(static_cast<int>(tab_))},
                          .view = area,
                          .content_width = area.width,
                          .content_height = content,
                          .state = &scroll,
                          .row = sizes.control_height + sizes.space_3};
    frame.addScroll(view);
    frame.pushClip(area);
    float y = area.y - scroll.y;
    for (const Row& row : rows) {
        const Rect control = form::row(frame, {.x = area.x, .y = y, .width = width, .height = row.height}, label_width,
                                       row.label, row.message, info(row.setting).name, t.text("gui-restart-required"));
        drawControl(frame, control, row.setting, !row.message.empty());
        y += row.height + sizes.space_3;
    }
    frame.popClip();
    parts::scrollBars(frame, view);
}

void SettingsDialog::drawControl(Frame& frame, const Rect& area, Setting setting, bool refused) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Info& row = info(setting);
    const std::string name = t.text(row.label);
    Rect place = area;
    switch (row.control) {
        case Control::Check:
            place.width = sizes.check_size;
            parts::checkBox(frame, settingId(row.name), place, draft_.config().general.skip_download_preview, name,
                            !pending_);
            break;
        case Control::Text:
        case Control::Number: {
            if (row.control == Control::Number) place.width = sizes.number_box_width * 3 / 2;
            TextField& input = field(setting, frame);
            input.setInvalid(refused);
            parts::field(frame, settingId(row.name), place, input, name);
            break;
        }
        case Control::Select: {
            const bool narrow = setting == Setting::ReferrerPolicy;
            place.width = std::min(area.width, narrow ? sizes.number_box_width * 5 / 2 : sizes.field_width * 5 / 4);
            parts::select(frame, settingId(row.name), place, shownValue(setting, t), name,
                          list_ && list_->setting == setting, !pending_, refused);
            if (narrow && draft_.config().download.referrer.policy == dwso::ReferrerPolicy::Custom) {
                const float x = place.x + place.width + sizes.space_3;
                const Info& custom = info(Setting::ReferrerCustom);
                TextField& input = field(Setting::ReferrerCustom, frame);
                input.setInvalid(refused);
                parts::field(frame, settingId(custom.name),
                             {.x = x, .y = area.y, .width = area.x + area.width - x, .height = area.height}, input,
                             name);
            }
            break;
        }
    }
}

}  // namespace dwso
