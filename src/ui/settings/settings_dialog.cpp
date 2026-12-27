#include "ui/settings/settings_dialog.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <memory>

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

ElementId tabId(Tab tab) { return {.kind = "tab", .key = std::to_string(static_cast<int>(tab))}; }

}  // namespace

std::span<const SettingsDialog::Info> SettingsDialog::infos() {
    using enum Setting;
    using enum Control;
    // In the order of the enumerators.
    static constexpr std::array<Info, static_cast<size_t>(LogFontSize) + 1> kRows = {{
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
            {ScriptsEnabled, Tab::Scripts, Check, "scripts-enabled", "settings-app-scripts-enabled"},
            {FolderName, Tab::Folders, Text, "folder-name", "settings-folder-name"},
            {FolderPath, Tab::Folders, Text, "folder-path", "settings-folder-save-path"},
            {FolderAutoDate, Tab::Folders, Check, "folder-auto-date", "settings-folder-auto-date"},
            {FolderAutoStart, Tab::Folders, Check, "folder-auto-start", "settings-folder-auto-start"},
            {FolderPreventDuplicate, Tab::Folders, Check, "folder-prevent-duplicate",
             "settings-folder-prevent-duplicate-url"},
            {FolderScripts, Tab::Folders, Select, "folder-scripts", "settings-folder-scripts"},
            {FolderLimit, Tab::Folders, Number, "folder-limit", "settings-folder-max-concurrent"},
            {FolderAgent, Tab::Folders, Text, "folder-agent", "settings-folder-user-agent"},
            {FolderReferrer, Tab::Folders, Select, "folder-referrer", "settings-folder-referrer-policy"},
            {FolderReferrerCustom, Tab::Folders, Text, "folder-referrer-custom", "settings-folder-referrer-policy"},
            {FolderHeaders, Tab::Folders, ReadOnly, "folder-headers", "settings-folder-headers"},
            {Theme, Tab::Appearance, Select, "theme", "gui-theme"},
            {Density, Tab::Appearance, Select, "density", "gui-density"},
            {Drawing, Tab::Appearance, Select, "drawing", "gui-drawing"},
            {Font, Tab::Appearance, Select, "font", "gui-font"},
            {FontSize, Tab::Appearance, Number, "font-size", "gui-font-size"},
            {LogFont, Tab::Appearance, Select, "log-font", "gui-log-font"},
            {LogFontSize, Tab::Appearance, Number, "log-font-size", "gui-log-font-size"},
    }};
    return kRows;
}

const SettingsDialog::Info& SettingsDialog::info(Setting setting) { return infos()[static_cast<size_t>(setting)]; }

ElementId SettingsDialog::elementId(const Cell& cell) {
    const Info& row = info(cell.setting);
    // With the key of the folder, so that the focus does not pass to the same row of another folder.
    if (row.tab == Tab::Folders) return {.kind = row.name, .key = cell.folder};
    return {.kind = "setting", .key = std::string(row.name)};
}

std::optional<SettingsDialog::Cell> SettingsDialog::cellOf(const ElementId& id) {
    for (const Info& row : infos()) {
        if (row.tab == Tab::Folders) {
            if (id.kind == row.name) return Cell{.setting = row.setting, .folder = id.key};
        } else if (id.kind == "setting" && id.key == row.name) {
            return Cell{.setting = row.setting};
        }
    }
    return std::nullopt;
}

std::optional<Number> SettingsDialog::numberOf(const Cell& cell) {
    using Kind = Number::Kind;
    switch (cell.setting) {
        case Setting::MaxConcurrent: return Number{.kind = Kind::MaxConcurrent};
        case Setting::MaxPerFolder: return Number{.kind = Kind::MaxPerFolder};
        case Setting::MaxFolders: return Number{.kind = Kind::MaxFolders};
        case Setting::RetryCount: return Number{.kind = Kind::RetryCount};
        case Setting::FontSize: return Number{.kind = Kind::FontSize};
        case Setting::LogFontSize: return Number{.kind = Kind::LogFontSize};
        case Setting::FolderLimit: return Number{.kind = Kind::FolderLimit, .folder = cell.folder};
        default: return std::nullopt;
    }
}

SettingsDialog::Cell SettingsDialog::cellOf(const Number& number) {
    using Kind = Number::Kind;
    switch (number.kind) {
        case Kind::MaxConcurrent: return {.setting = Setting::MaxConcurrent};
        case Kind::MaxPerFolder: return {.setting = Setting::MaxPerFolder};
        case Kind::MaxFolders: return {.setting = Setting::MaxFolders};
        case Kind::RetryCount: return {.setting = Setting::RetryCount};
        case Kind::FontSize: return {.setting = Setting::FontSize};
        case Kind::LogFontSize: return {.setting = Setting::LogFontSize};
        case Kind::FolderLimit: return {.setting = Setting::FolderLimit, .folder = number.folder};
    }
    return {};
}

std::optional<SettingsDialog::Cell> SettingsDialog::cellOf(const SettingsTarget& target) const {
    if (const auto* app = std::get_if<AppSettingsField>(&target)) {
        switch (*app) {
            case AppSettingsField::Language: return Cell{.setting = Setting::Language};
            case AppSettingsField::SkipDownloadPreview: return Cell{.setting = Setting::SkipPreview};
            case AppSettingsField::UserAgent: return Cell{.setting = Setting::UserAgent};
            case AppSettingsField::ReferrerPolicy: return Cell{.setting = Setting::ReferrerPolicy};
            case AppSettingsField::RetryCount: return Cell{.setting = Setting::RetryCount};
            case AppSettingsField::MaxConcurrent: return Cell{.setting = Setting::MaxConcurrent};
            case AppSettingsField::MaxConcurrentPerFolder: return Cell{.setting = Setting::MaxPerFolder};
            case AppSettingsField::MaxActiveFolders: return Cell{.setting = Setting::MaxFolders};
            case AppSettingsField::ScriptsEnabled: return Cell{.setting = Setting::ScriptsEnabled};
            case AppSettingsField::DefaultDirectory: return Cell{.setting = Setting::DefaultDirectory};
        }
    }
    const auto* of_folder = std::get_if<FolderSettingsTarget>(&target);
    if (of_folder == nullptr || folder(of_folder->folder) == nullptr) return std::nullopt;
    const auto at = [of_folder](Setting setting) { return Cell{.setting = setting, .folder = of_folder->folder}; };
    switch (of_folder->field) {
        case FolderSettingsField::Name: return at(Setting::FolderName);
        case FolderSettingsField::SavePath: return at(Setting::FolderPath);
        case FolderSettingsField::AutoDate: return at(Setting::FolderAutoDate);
        case FolderSettingsField::AutoStart: return at(Setting::FolderAutoStart);
        case FolderSettingsField::PreventDuplicateUrl: return at(Setting::FolderPreventDuplicate);
        case FolderSettingsField::Scripts: return at(Setting::FolderScripts);
        case FolderSettingsField::MaxConcurrent: return at(Setting::FolderLimit);
        case FolderSettingsField::UserAgent: return at(Setting::FolderAgent);
        case FolderSettingsField::ReferrerPolicy: return at(Setting::FolderReferrer);
        case FolderSettingsField::Headers: return at(Setting::FolderHeaders);
    }
    return std::nullopt;
}

SettingsDialog::SettingsDialog(FieldHost& host, Config config, std::vector<std::string> families,
                               std::vector<std::string> script_files)
    : host_(host), draft_(std::move(config)), families_(std::move(families)), script_files_(std::move(script_files)) {}

void SettingsDialog::setStyle(const Look& look) {
    style_ = look.body;
    for (auto& [cell, input] : fields_) input.setStyle(style_);
}

void SettingsDialog::notice(Notice shown) { notice_ = std::pair(std::move(shown), draft_.revision()); }

std::optional<SelectList> SettingsDialog::list() {
    if (!list_) return std::nullopt;
    return SelectList{.panel = &list_->panel, .anchor = elementId(list_->cell)};
}

SettingsDialog::Choices SettingsDialog::choices(const Cell& cell, const Translator& t) const {
    const Config& config = draft_.config();
    const Setting setting = cell.setting;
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
        case Setting::FolderScripts:
            // In the order of the values that folderScripts() gives.
            texts({"gui-inherited", "settings-value-enabled", "settings-value-disabled"});
            found.selected = folderScripts(cell.folder);
            break;
        case Setting::FolderReferrer:
            texts({"settings-referrer-none", "settings-referrer-same-as-url", "settings-referrer-url-path",
                   "settings-referrer-url-origin", "settings-referrer-custom"});
            found.selected = static_cast<size_t>(std::ranges::find(kPolicies, folderReferrer(cell.folder).policy) -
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

std::string SettingsDialog::shownValue(const Cell& cell, const Translator& t) const {
    const Gui& gui = draft_.config().gui;
    // The fonts are not listed for every frame.
    if (cell.setting == Setting::Font) return gui.font_family.empty() ? t.text("gui-font-default") : gui.font_family;
    if (cell.setting == Setting::LogFont) {
        return gui.log_font_family.empty() ? std::string(kLogFontDefault) : gui.log_font_family;
    }
    Choices found = choices(cell, t);
    if (found.selected) return std::move(found.labels.at(*found.selected));
    // Only the language can be none of its choices.
    return draft_.config().general.language;
}

void SettingsDialog::choose(const Cell& cell, size_t index) {
    switch (cell.setting) {
        case Setting::Language: draft_.edit().general.language = kLanguageValues.at(index); break;
        case Setting::OnClose: draft_.edit().gui.on_close = kOnCloseValues.at(index); break;
        case Setting::ReferrerPolicy: draft_.edit().download.referrer.policy = kPolicies.at(index); break;
        case Setting::FolderScripts:
            editFolder(cell.folder, [index](Folder& edited) {
                if (index == 0) {
                    // Everything is that of the application, the files too: their list is hidden.
                    edited.scripts_enabled.reset();
                    edited.script_files.reset();
                } else {
                    edited.scripts_enabled = index == 1;
                }
            });
            break;
        case Setting::FolderReferrer: {
            const Referrer chosen{.policy = kPolicies.at(index), .custom = folderReferrer(cell.folder).custom};
            editFolder(cell.folder, [&chosen](Folder& edited) { edited.referrer = chosen; });
            break;
        }
        case Setting::Theme: draft_.edit().gui.theme = kThemeValues.at(index); break;
        case Setting::Density: draft_.edit().gui.density = kDensityValues.at(index); break;
        case Setting::Drawing: draft_.edit().gui.drawing = kDrawingValues.at(index); break;
        case Setting::Font:
        case Setting::LogFont: {
            const std::string family = index == 0 ? std::string() : list_->panel.lines.at(index).label;
            Gui& gui = draft_.edit().gui;
            (cell.setting == Setting::Font ? gui.font_family : gui.log_font_family) = family;
            break;
        }
        default: break;
    }
}

void SettingsDialog::open(const Cell& cell, const Translator& t, bool keyboard) {
    const Choices found = choices(cell, t);
    OpenList opened{.cell = cell, .panel = {}};
    for (size_t i = 0; i < found.labels.size(); ++i) {
        opened.panel.lines.push_back({.label = found.labels[i], .mark = found.selected == i});
    }
    opened.panel.highlight = found.selected;
    opened.panel.keyboard = keyboard;
    opened.panel.reveal = true;
    list_ = std::move(opened);
    prefix_.clear();
}

bool SettingsDialog::checked(const Cell& cell) const {
    const Config& config = draft_.config();
    if (cell.setting == Setting::SkipPreview) return config.general.skip_download_preview;
    if (cell.setting == Setting::ScriptsEnabled) return config.scripts.enabled;
    const Folder* const shown = folder(cell.folder);
    if (shown == nullptr) return false;
    if (cell.setting == Setting::FolderAutoDate) return shown->auto_date_directory;
    if (cell.setting == Setting::FolderAutoStart) return shown->auto_start_downloads;
    return shown->prevent_duplicate_url;
}

void SettingsDialog::toggle(const Cell& cell) {
    const bool on = !checked(cell);
    if (cell.setting == Setting::SkipPreview) {
        draft_.edit().general.skip_download_preview = on;
    } else if (cell.setting == Setting::ScriptsEnabled) {
        draft_.edit().scripts.enabled = on;
    } else {
        editFolder(cell.folder, [&cell, on](Folder& edited) {
            if (cell.setting == Setting::FolderAutoDate) {
                edited.auto_date_directory = on;
            } else if (cell.setting == Setting::FolderAutoStart) {
                edited.auto_start_downloads = on;
            } else {
                edited.prevent_duplicate_url = on;
            }
        });
    }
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
            if (panel.highlight) choose(list_->cell, *panel.highlight);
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
    if (focus->kind == "folder-list" && (event.key == Key::Up || event.key == Key::Down)) {
        const std::vector<std::string> ids = folderIds();
        const auto at = std::ranges::find(ids, folder_);
        if (at == ids.end()) return true;
        if (event.key == Key::Up && at != ids.begin()) folder_ = *(at - 1);
        if (event.key == Key::Down && at + 1 != ids.end()) folder_ = *(at + 1);
        reveal_folder_ = true;
        return true;
    }
    if (focus->kind == "tab" && (event.key == Key::Left || event.key == Key::Right)) {
        const size_t step = event.key == Key::Right ? 1 : kTabCount - 1;
        selectTab(static_cast<Tab>((static_cast<size_t>(tab_) + step) % kTabCount));
        wanted_ = tabId(tab_);
        return true;
    }
    const std::optional<Cell> cell = cellOf(*focus);
    if (event.key == Key::Down && cell && info(cell->setting).control == Control::Select && !pending_) {
        open(*cell, *context.snapshot.translator, true);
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
        if (id.kind == "option") choose(list_->cell, static_cast<size_t>(std::stoul(id.key)));
        if (id.kind == "option" || id.kind == "beside") list_.reset();
        return;
    }
    if (id.kind == "tab") {
        selectTab(static_cast<Tab>(std::stoi(id.key)));
        wanted_ = id;
        return;
    }
    if (id.kind == "folder-row") {
        folder_ = id.key;
        // The list is the control, which Up and Down then move in.
        wanted_ = ElementId{.kind = "folder-list"};
        return;
    }
    if (pending_ || clickOther(id, context)) return;
    const std::optional<Cell> cell = cellOf(id);
    if (!cell) return;
    if (info(cell->setting).control == Control::Check) {
        toggle(*cell);
    } else if (info(cell->setting).control == Control::Select) {
        open(*cell, *context.snapshot.translator, false);
    }
}

void SettingsDialog::selectTab(Tab tab) { tab_ = tab; }

void SettingsDialog::show(const Cell& cell) {
    tab_ = info(cell.setting).tab;
    if (ofFolder(cell.setting)) {
        folder_ = cell.folder;
        reveal_folder_ = true;
    }
    wanted_ = elementId(cell);
    reveal_ = cell;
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
        problem_ = Problem{.row = cellOf(*wrong), .cause = *wrong, .revision = draft_.revision()};
        show(*problem_->row);
        return After::Stay;
    }
    if (!draft_.changed()) return After::Close;
    // A card that is set already is not asked about, so that the other settings can be changed while it fails.
    const Drawing drawing = draft_.config().gui.drawingChoice();
    if (drawing == Drawing::Gpu && drawing != draft_.original().gui.drawingChoice()) {
        if (const auto usable = context.host.checkDrawing(drawing); !usable) {
            problem_ = Problem{
                    .row = Cell{.setting = Setting::Drawing}, .cause = usable.error(), .revision = draft_.revision()};
            show(*problem_->row);
            return After::Stay;
        }
    }
    problem_.reset();
    notice_.reset();
    pending_ = ++context.requests;
    // At once, so that nothing is typed into the draft between this and the next frame.
    for (auto& [cell, input] : fields_) input.setEnabled(false);
    context.host.send(
            intent::ApplySettings{.request = *pending_, .original = draft_.original(), .draft = draft_.config()});
    return After::Stay;
}

After SettingsDialog::onEvent(const UiEvent& event, DialogContext& /*context*/) {
    if (const auto* answer = std::get_if<ui_event::SettingsApplied>(&event);
        answer != nullptr && pending_ == answer->request) {
        pending_.reset();
        if (!answer->refusal) return After::Close;
        problem_ = Problem{.cause = answer->refusal->refusal, .revision = draft_.revision()};
        if (answer->refusal->target) problem_->row = cellOf(*answer->refusal->target);
        if (problem_->row) show(*problem_->row);
    } else if (const auto* read = std::get_if<ui_event::SettingsRead>(&event)) {
        draft_.rebase(read->config);
        script_files_ = read->script_files;
        // At once: a key that is handled before the next frame must not write an old text back.
        for (auto& [cell, input] : fields_) syncField(cell, input);
    } else if (const auto* created = std::get_if<ui_event::FolderCreated>(&event)) {
        draft_.folderCreated(created->id, created->config);
        script_files_ = created->script_files;
        select_name_ = created->id;
        show({.setting = Setting::FolderName, .folder = created->id});
    } else if (const auto* deleted = std::get_if<ui_event::FolderDeleted>(&event)) {
        draft_.folderDeleted(deleted->id);
        if (list_ && list_->cell.folder == deleted->id) list_.reset();
    }
    return After::Stay;
}

std::string SettingsDialog::fieldText(const Cell& cell) const {
    const Download& download = draft_.config().download;
    if (const std::optional<Number> number = numberOf(cell)) {
        if (cell.setting == Setting::FolderLimit && !ownLimit(cell.folder)) {
            // What a folder that sets none runs with.
            return std::to_string(download.max_concurrent_per_folder.value_or(download.max_concurrent));
        }
        return draft_.text(*number);
    }
    if (cell.setting == Setting::DefaultDirectory) return download.default_directory;
    if (cell.setting == Setting::UserAgent) return download.user_agent;
    if (cell.setting == Setting::ReferrerCustom) return download.referrer.custom;
    const Folder* const shown = folder(cell.folder);
    if (shown == nullptr) return {};
    if (cell.setting == Setting::FolderName) return shown->name;
    if (cell.setting == Setting::FolderPath) return shown->save_path;
    if (cell.setting == Setting::FolderAgent) return shown->user_agent.value_or(download.user_agent);
    return folderReferrer(cell.folder).custom;
}

void SettingsDialog::typedInto(const Cell& cell, const std::string& text) {
    // A composition can end after the folder of its field is gone.
    if (ofFolder(cell.setting) && folder(cell.folder) == nullptr) return;
    if (const std::optional<Number> number = numberOf(cell)) {
        draft_.type(*number, text);
    } else if (cell.setting == Setting::DefaultDirectory) {
        draft_.edit().download.default_directory = text;
    } else if (cell.setting == Setting::UserAgent) {
        draft_.edit().download.user_agent = text;
    } else if (cell.setting == Setting::ReferrerCustom) {
        draft_.edit().download.referrer.custom = text;
    } else {
        editFolder(cell.folder, [&cell, &text](Folder& edited) {
            if (cell.setting == Setting::FolderName) {
                edited.name = text;
            } else if (cell.setting == Setting::FolderPath) {
                edited.save_path = text;
            } else if (cell.setting == Setting::FolderAgent) {
                edited.user_agent = text;
            } else {
                edited.referrer = Referrer{.policy = dwso::ReferrerPolicy::Custom, .custom = text};
            }
        });
    }
}

void SettingsDialog::syncField(const Cell& cell, TextField& input) const {
    // A composition is not in the text yet; it becomes a change of the user when it is completed.
    if (input.composing() || (ofFolder(cell.setting) && folder(cell.folder) == nullptr)) return;
    const std::string text = fieldText(cell);
    if (input.text() == text) return;
    input.setText(text);
    // A number is short, and the next digit goes behind it. A long text shows its start.
    if (numberOf(cell)) input.select(input.text().size(), input.text().size());
}

TextField& SettingsDialog::field(const Cell& cell, Frame& frame) {
    const auto [at, made] = fields_.try_emplace(cell, host_);
    TextField& input = at->second;
    if (made) {
        const std::optional<Number> number = numberOf(cell);
        input.setStyle(style_);
        input.setAlignRight(number.has_value());
        input.setSelectsOnEntry(number.has_value());
        if (number && number->optional() && !ofFolder(cell.setting)) {
            input.setPlaceholder(frame.snapshot.translator->text("settings-value-not-set"));
        }
        input.setOnChange([this, cell] { typedInto(cell, fields_.at(cell).text()); });
    }
    // Also what was inherited since the last frame.
    syncField(cell, input);
    input.setEnabled(!pending_ && !(cell.setting == Setting::FolderName && isDefaultFolder(cell.folder)));
    if (cell.setting == Setting::FolderName && select_name_ == cell.folder) {
        input.select(0, input.text().size());
        select_name_.reset();
    }
    return input;
}

const SettingsDialog::Problem* SettingsDialog::problem() const {
    return problem_ && problem_->revision == draft_.revision() ? &*problem_ : nullptr;
}

std::string SettingsDialog::messageAt(const Cell& cell, const Translator& t) const {
    const Problem* const found = problem();
    return found != nullptr && found->row == cell ? message(*found, t) : std::string();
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
    if (number.kind == Number::Kind::RetryCount) {
        return t.text("settings-invalid-number", {{"value", draft_.text(number)}});
    }
    return t.text(number.optional() ? "gui-limit-invalid-optional" : "gui-limit-invalid");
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
        const bool marked = found != nullptr && found->row && info(found->row->setting).tab == tab;
        const Rect place{.x = x, .y = area.y, .width = parts::tabWidth(frame, label, marked), .height = area.height};
        parts::tab(frame, tabId(tab), place, label, tab == tab_, marked);
        x += place.width + sizes.space_1;
    }
}

void SettingsDialog::drawRows(Frame& frame, const Rect& area) {
    if (tab_ == Tab::Scripts) {
        drawScripts(frame, area);
        return;
    }
    if (tab_ == Tab::Folders) {
        drawFolders(frame, area);
        return;
    }
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    struct Row {
        Cell cell;
        form::Label label;
        std::string message{};
        float height = 0;
    };
    std::vector<Row> rows;
    std::vector<form::Label> labels;
    for (const Info& found : infos()) {
        if (found.tab != tab_ || found.setting == Setting::ReferrerCustom) continue;
        const form::Label label{.text = t.text(found.label), .restart = found.setting == Setting::RetryCount};
        labels.push_back(label);
        const Cell cell{.setting = found.setting};
        rows.push_back({.cell = cell, .label = label, .message = messageAt(cell, t)});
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
            if (row.cell == *reveal_) {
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
        const Rect control =
                form::row(frame, {.x = area.x, .y = y, .width = width, .height = row.height}, label_width, row.label,
                          row.message, info(row.cell.setting).name, t.text("gui-restart-required"));
        drawControl(frame, control, row.cell, !row.message.empty());
        y += row.height + sizes.space_3;
    }
    frame.popClip();
    parts::scrollBars(frame, view);
}

void SettingsDialog::drawControl(Frame& frame, const Rect& area, const Cell& cell, bool refused) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Info& row = info(cell.setting);
    const std::string name = t.text(row.label);
    Rect place = area;
    switch (row.control) {
        case Control::Check:
            place.width = sizes.check_size;
            parts::checkBox(frame, elementId(cell), place, checked(cell), name, !pending_);
            break;
        case Control::Text:
        case Control::Number: {
            if (row.control == Control::Number) place.width = sizes.number_box_width * 3 / 2;
            TextField& input = field(cell, frame);
            input.setInvalid(refused);
            input.setMuted((cell.setting == Setting::FolderLimit && !ownLimit(cell.folder)) ||
                           (cell.setting == Setting::FolderAgent && !folder(cell.folder)->user_agent));
            parts::field(frame, elementId(cell), place, input, name);
            break;
        }
        case Control::Select: {
            const bool app_referrer = cell.setting == Setting::ReferrerPolicy;
            const bool folder_referrer = cell.setting == Setting::FolderReferrer;
            const bool narrow = app_referrer || folder_referrer || cell.setting == Setting::FolderScripts;
            place.width = std::min(area.width, narrow ? sizes.number_box_width * 5 / 2 : sizes.field_width * 5 / 4);
            const bool inherited = (folder_referrer && !folder(cell.folder)->referrer) ||
                                   (cell.setting == Setting::FolderScripts && folderScripts(cell.folder) == 0);
            parts::select(frame, elementId(cell), place, shownValue(cell, t), name, list_ && list_->cell == cell,
                          !pending_, refused, inherited);
            const bool custom =
                    (app_referrer && draft_.config().download.referrer.policy == dwso::ReferrerPolicy::Custom) ||
                    (folder_referrer && folderReferrer(cell.folder).policy == dwso::ReferrerPolicy::Custom);
            if (custom) {
                const float x = place.x + place.width + sizes.space_3;
                const Cell text{.setting = app_referrer ? Setting::ReferrerCustom : Setting::FolderReferrerCustom,
                                .folder = cell.folder};
                TextField& input = field(text, frame);
                input.setInvalid(refused);
                input.setMuted(inherited);
                parts::field(frame, elementId(text),
                             {.x = x, .y = area.y, .width = area.x + area.width - x, .height = area.height}, input,
                             name);
            }
            break;
        }
        case Control::ReadOnly: break;
    }
}

void SettingsDialog::drawScripts(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Cell enabled{.setting = Setting::ScriptsEnabled};
    const form::Label label{.text = t.text(info(Setting::ScriptsEnabled).label), .restart = true};
    const std::string message = messageAt(enabled, t);

    const float label_width = form::labelColumn(frame, std::span(&label, 1));
    const float files = static_cast<float>(std::max<size_t>(1, script_files_.size()));
    const float card_height = 2 * sizes.space_3 + sizes.control_height + files * (sizes.space_3 + sizes.control_height);
    float width = area.width;
    float row_height = form::rowHeight(frame, width - label_width - sizes.space_5, message);
    float content = row_height + sizes.space_5 + card_height;
    if (content > area.height) {
        width -= sizes.scrollbar_width + sizes.space_3;
        row_height = form::rowHeight(frame, width - label_width - sizes.space_5, message);
        content = row_height + sizes.space_5 + card_height;
    }

    ScrollState& scroll = scroll_[static_cast<size_t>(tab_)];
    if (reveal_) {
        scroll.y = 0;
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
    const Rect control = form::row(frame, {.x = area.x, .y = y, .width = width, .height = row_height}, label_width,
                                   label, message, info(Setting::ScriptsEnabled).name, t.text("gui-restart-required"));
    drawControl(frame, control, enabled, !message.empty());
    y += row_height + sizes.space_5;

    // The card pads its rows, so its label column gives the padding back and the controls stay on the edge of the row
    // above.
    frame.canvas.fillRect({.x = area.x, .y = y, .width = width, .height = card_height}, p.well, sizes.radius_md);
    const float left = area.x + sizes.space_4;
    const float right = area.x + width - sizes.space_4;
    y += sizes.space_3;
    const std::string reload = t.text("gui-reload-scripts");
    const float button = parts::textButtonWidth(frame, reload);
    parts::text(frame, t.text("settings-scripts-header", {{"count", std::to_string(script_files_.size())}}),
                frame.look.strong, p.text,
                {.x = left, .y = y, .width = right - button - left, .height = sizes.control_height});
    parts::textButton(frame, {.kind = "reload-scripts"},
                      {.x = right - button, .y = y, .width = button, .height = sizes.control_height}, reload, false,
                      !pending_);
    y += sizes.control_height + sizes.space_3;

    const float name_width = label_width - sizes.space_4;
    if (script_files_.empty()) {
        parts::text(frame, t.text("settings-scripts-none"), frame.look.body, p.muted,
                    {.x = left, .y = y, .width = right - left, .height = sizes.control_height});
    }
    for (const std::string& file : script_files_) {
        parts::tippedText(frame, {.kind = "script-name", .key = file}, file, frame.look.body, p.text,
                          {.x = left, .y = y, .width = name_width, .height = sizes.control_height});
        parts::checkBox(frame, {.kind = "script", .key = file},
                        {.x = area.x + label_width + sizes.space_5,
                         .y = y,
                         .width = sizes.check_size,
                         .height = sizes.control_height},
                        appScript(file), file, !pending_);
        y += sizes.control_height + sizes.space_3;
    }
    frame.popClip();
    parts::scrollBars(frame, view);
}

}  // namespace dwso
