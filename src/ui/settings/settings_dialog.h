#ifndef DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_
#define DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "contract/event.h"
#include "contract/notice.h"
#include "contract/refusal.h"
#include "contract/translator.h"
#include "ui/dialog.h"
#include "ui/settings/draft.h"
#include "ui/text_field.h"

// The dialog of the settings. Everything that is changed in it is a draft until OK.

namespace dwso {

class SettingsDialog final : public Dialog {
public:
    // `families` are the installed fonts.
    SettingsDialog(FieldHost& host, Config config, std::vector<std::string> families);

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    void click(const ElementId& id, DialogContext& context) override;
    bool key(const KeyEvent& event, const std::optional<ElementId>& focus, DialogContext& context) override;
    void typed(std::string_view text, DialogContext& context) override;
    After onEvent(const UiEvent& event, DialogContext& context) override;
    std::optional<ElementId> takeFocus() override { return std::exchange(wanted_, std::nullopt); }
    void setStyle(const Look& look) override;
    std::optional<SelectList> list() override;
    void closeList() override { list_.reset(); }

    // The request of OK that has no answer yet.
    std::optional<uint64_t> pending() const { return pending_; }
    // A notice that came while the dialog is open, which is where it is shown.
    void notice(Notice shown);

private:
    // The rows of the tabs, with the one that is a second field of a row.
    enum class Setting {
        Language,
        SkipPreview,
        OnClose,
        DefaultDirectory,
        MaxConcurrent,
        MaxPerFolder,
        MaxFolders,
        RetryCount,
        UserAgent,
        ReferrerPolicy,
        ReferrerCustom,
        Theme,
        Density,
        Drawing,
        Font,
        FontSize,
        LogFont,
        LogFontSize
    };
    enum class Control { Text, Number, Check, Select };

    struct Info {
        Setting setting;
        Tab tab;
        Control control;
        std::string_view name;   // the key of the element
        std::string_view label;  // the id of the text
    };

    // Why OK, or the core, did not take the draft.
    struct Problem {
        std::optional<Setting> row{};  // where it is shown; none: the note
        // A refusal, a box whose text is no number, or why the graphics card cannot be used.
        std::variant<Refusal, Number, std::string> cause;
        uint64_t revision = 0;  // of the draft, so that the message goes with the next edit
    };

    struct OpenList {
        Setting setting;
        Panel panel;
    };

    struct Choices {
        std::vector<std::string> labels{};
        std::optional<size_t> selected{};  // nothing where the value is none of them
    };

    static const Info& info(Setting setting);
    static std::optional<Number> numberOf(Setting setting);
    // The row whose control has this id.
    static std::optional<Setting> settingOf(const ElementId& id);

    Choices choices(Setting setting, const Translator& t) const;
    // What a select shows while its list is closed.
    std::string shownValue(Setting setting, const Translator& t) const;
    void choose(Setting setting, size_t index);
    void open(Setting setting, const Translator& t, bool keyboard);
    bool keyInList(const KeyEvent& event);

    // The text of the field of a row, as the draft has it.
    std::string fieldText(Setting setting) const;
    TextField& field(Setting setting, Frame& frame);

    void selectTab(Tab tab);
    // Shows the row, with its field or control in focus.
    void show(Setting setting);
    // The problem that still belongs to what is in the dialog.
    const Problem* problem() const;
    std::string message(const Problem& problem, const Translator& t) const;

    void drawBody(Frame& frame, const Rect& area);
    void drawTabs(Frame& frame, const Rect& area);
    void drawRows(Frame& frame, const Rect& area);
    void drawControl(Frame& frame, const Rect& area, Setting setting, bool refused);

    FieldHost& host_;
    Draft draft_;
    std::vector<std::string> families_;
    Tab tab_ = Tab::General;
    std::array<ScrollState, 5> scroll_{};    // by tab
    std::map<Setting, TextField> fields_{};  // made when first shown; the nodes of a map stay where they are
    std::optional<OpenList> list_{};
    std::string prefix_{};  // the letters typed into the list since the last pause
    std::chrono::steady_clock::time_point typed_at_{};
    std::optional<uint64_t> pending_{};
    std::optional<Problem> problem_{};
    std::optional<std::pair<Notice, uint64_t>> notice_{};  // with the revision, as the problem
    std::optional<ElementId> wanted_{};
    std::optional<Setting> reveal_{};  // the row that the next frame scrolls to
    TextStyle style_{};
};

}  // namespace dwso

#endif  // DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_
