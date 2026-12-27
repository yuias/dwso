#ifndef DWSO_UI_DIALOGS_QUIT_H_
#define DWSO_UI_DIALOGS_QUIT_H_

#include <cstddef>

#include "ui/dialog.h"

namespace dwso {

// The question before the window closes while downloads run. Cancel is its default button, so that a stray Enter keeps
// them running.
class QuitDialog final : public Dialog {
public:
    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
};

}  // namespace dwso

#endif  // DWSO_UI_DIALOGS_QUIT_H_
