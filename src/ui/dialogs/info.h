#ifndef DWSO_UI_DIALOGS_INFO_H_
#define DWSO_UI_DIALOGS_INFO_H_

#include <cstddef>
#include <string>
#include <utility>

#include "ui/dialog.h"

// The two dialogs that only tell: the keyboard shortcuts and the version.

namespace dwso {

// What About shows.
struct ProgramInfo {
    std::string version{};  // with the commit
    std::string pipe{};     // of the control pipe
};

class ShortcutsDialog final : public Dialog {
public:
    DialogView view(Frame& frame, float width) override;
    After press(size_t /*button*/, DialogContext& /*context*/) override { return After::Close; }
};

class AboutDialog final : public Dialog {
public:
    explicit AboutDialog(ProgramInfo program) : program_(std::move(program)) {}

    DialogView view(Frame& frame, float width) override;
    After press(size_t /*button*/, DialogContext& /*context*/) override { return After::Close; }

private:
    ProgramInfo program_;
};

}  // namespace dwso

#endif  // DWSO_UI_DIALOGS_INFO_H_
