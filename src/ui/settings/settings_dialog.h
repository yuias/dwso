#ifndef DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_
#define DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "contract/event.h"
#include "contract/notice.h"
#include "contract/refusal.h"
#include "contract/translator.h"
#include "model/config.h"
#include "ui/dialog.h"
#include "ui/settings/draft.h"
#include "ui/text_field.h"

// The dialog of the settings. Everything that is changed in it is a draft until OK, except the folders that are made
// and deleted and what is read again. The Folders tab is in folders.cpp.

namespace dwso {

class SettingsDialog final : public Dialog {
public:
    // `families` are the installed fonts, `script_files` the names in the scripts directory.
    SettingsDialog(FieldHost& host, Config config, std::vector<std::string> families,
                   std::vector<std::string> script_files);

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
    std::unique_ptr<Dialog> takeDialog() override { return std::move(asked_); }

    // The request of OK that has no answer yet.
    std::optional<uint64_t> pending() const { return pending_; }
    // A notice that came while the dialog is open, which is where it is shown.
    void notice(Notice shown);

private:
    // The rows of the tabs in their order, with those that are a second field of a row. The rows from FolderName on are
    // of the folder that the Folders tab shows.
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
        ScriptsEnabled,
        FolderName,
        FolderPath,
        FolderAutoDate,
        FolderAutoStart,
        FolderPreventDuplicate,
        FolderScripts,
        FolderLimit,
        FolderAgent,
        FolderReferrer,
        FolderReferrerCustom,
        FolderHeaders,
        Theme,
        Density,
        Drawing,
        Font,
        FontSize,
        LogFont,
        LogFontSize
    };
    enum class Control { Text, Number, Check, Select, ReadOnly };

    struct Info {
        Setting setting;
        Tab tab;
        Control control;
        std::string_view name;   // the key of the element; of a row of a folder, its kind
        std::string_view label;  // the id of the text
    };

    // One row, of the application or of the folder with this key.
    struct Cell {
        Setting setting = Setting::Language;
        std::string folder{};

        auto operator<=>(const Cell&) const = default;
    };

    // Why OK, or the core, did not take the draft.
    struct Problem {
        std::optional<Cell> row{};  // where it is shown; none: the note
        // A refusal, a box whose text is no number, or why the graphics card cannot be used.
        std::variant<Refusal, Number, std::string> cause;
        uint64_t revision = 0;  // of the draft, so that the message goes with the next edit
    };

    struct OpenList {
        Cell cell;
        Panel panel;
    };

    struct Choices {
        std::vector<std::string> labels{};
        std::optional<size_t> selected{};  // nothing where the value is none of them
    };

    // By Setting.
    static std::span<const Info> infos();
    static const Info& info(Setting setting);
    static bool ofFolder(Setting setting) { return info(setting).tab == Tab::Folders; }
    static ElementId elementId(const Cell& cell);
    // The row whose control has this id.
    static std::optional<Cell> cellOf(const ElementId& id);
    static std::optional<Number> numberOf(const Cell& cell);
    static Cell cellOf(const Number& number);
    // Where a refusal of the core is shown; nothing when the dialog has no row for it.
    std::optional<Cell> cellOf(const SettingsTarget& target) const;

    // Null when the draft has no folder of this key.
    const Folder* folder(const std::string& id) const;
    // Nothing happens to a folder that is gone.
    void editFolder(const std::string& id, const std::function<void(Folder&)>& edit);
    // In the order of the names with which the dialog opened, so that a name that is typed does not move its row.
    std::vector<std::string> folderIds() const;
    // The folder `default`, which keeps its name and is not deleted.
    bool isDefaultFolder(const std::string& id) const;
    // Which entry of the Scripts select the folder has.
    size_t folderScripts(const std::string& id) const;
    bool appScript(const std::string& file) const;
    bool folderScript(const std::string& id, const std::string& file) const;
    void setFolderScript(const std::string& id, const std::string& file, bool on);
    // The policy and text that the folder has, its own or those of the application.
    const Referrer& folderReferrer(const std::string& id) const;
    // Whether the box of the limit is that of the folder, not of the application.
    bool ownLimit(const std::string& id) const;
    void inherit(const Cell& cell);

    Choices choices(const Cell& cell, const Translator& t) const;
    // What a select shows while its list is closed.
    std::string shownValue(const Cell& cell, const Translator& t) const;
    void choose(const Cell& cell, size_t index);
    void open(const Cell& cell, const Translator& t, bool keyboard);
    bool keyInList(const KeyEvent& event);
    bool checked(const Cell& cell) const;
    void toggle(const Cell& cell);
    // A click on what only the Folders and Scripts tabs have. False when the element is none of it.
    bool clickOther(const ElementId& id, DialogContext& context);

    // The text of the field of a row, as the draft has it.
    std::string fieldText(const Cell& cell) const;
    void typedInto(const Cell& cell, const std::string& text);
    // Gives the field the text that the draft has now.
    void syncField(const Cell& cell, TextField& input) const;
    TextField& field(const Cell& cell, Frame& frame);

    void selectTab(Tab tab);
    // Shows the row, with its field or control in focus.
    void show(const Cell& cell);
    // The problem that still belongs to what is in the dialog.
    const Problem* problem() const;
    std::string message(const Problem& problem, const Translator& t) const;
    // The message of the problem where it is shown at this row; empty without one.
    std::string messageAt(const Cell& cell, const Translator& t) const;

    void drawBody(Frame& frame, const Rect& area);
    void drawTabs(Frame& frame, const Rect& area);
    void drawRows(Frame& frame, const Rect& area);
    // `width` is that of the control column of the row.
    void drawControl(Frame& frame, const Rect& area, const Cell& cell, bool refused);
    void drawScripts(Frame& frame, const Rect& area);
    void drawFolders(Frame& frame, const Rect& area);
    void drawFolderList(Frame& frame, const Rect& area);
    void drawFolderEditor(Frame& frame, const Rect& area);
    void drawScriptList(Frame& frame, const Rect& area);
    void drawHeaders(Frame& frame, const Rect& area);

    FieldHost& host_;
    Draft draft_;
    std::vector<std::string> families_;
    std::vector<std::string> script_files_;
    Tab tab_ = Tab::General;
    std::array<ScrollState, 5> scroll_{};  // by tab
    ScrollState folder_list_scroll_{};
    ScrollState script_list_scroll_{};  // of the script files of a folder
    // Made when first shown; the nodes of a map stay where they are. The fields of a folder that is gone are kept until
    // the dialog closes, because the window can still hold one.
    std::map<Cell, TextField> fields_{};
    std::string folder_{};        // that the Folders tab shows
    bool reveal_folder_ = false;  // the next frame scrolls the list to it
    // The new folder whose name is to be selected, so that it is typed over.
    std::optional<std::string> select_name_{};
    std::unique_ptr<Dialog> asked_{};
    std::optional<OpenList> list_{};
    std::string prefix_{};  // the letters typed into the list since the last pause
    std::chrono::steady_clock::time_point typed_at_{};
    std::optional<uint64_t> pending_{};
    std::optional<Problem> problem_{};
    std::optional<std::pair<Notice, uint64_t>> notice_{};  // with the revision, as the problem
    std::optional<ElementId> wanted_{};
    std::optional<Cell> reveal_{};  // the row that the next frame scrolls to
    TextStyle style_{};
};

}  // namespace dwso

#endif  // DWSO_UI_SETTINGS_SETTINGS_DIALOG_H_
