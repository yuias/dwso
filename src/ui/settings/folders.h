#ifndef DWSO_UI_SETTINGS_FOLDERS_H_
#define DWSO_UI_SETTINGS_FOLDERS_H_

#include <cstddef>
#include <string>

#include "ui/dialog.h"

// The question before a folder is deleted. The Folders tab itself is a part of SettingsDialog.

namespace dwso {

// Lies over the settings. Cancel is its default button, because Undo brings back the downloads and not the folder.
class DeleteFolderDialog final : public Dialog {
public:
    // `name` is that of the folder as the core has it.
    DeleteFolderDialog(std::string folder, std::string name);

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;
    After onEvent(const UiEvent& event, DialogContext& context) override;

private:
    std::string folder_;
    std::string name_;
};

}  // namespace dwso

#endif  // DWSO_UI_SETTINGS_FOLDERS_H_
