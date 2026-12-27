#ifndef DWSO_FRONT_EDIT_FORM_H_
#define DWSO_FRONT_EDIT_FORM_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "model/task.h"

// The rules of the dialog that changes the save path and the referrer of one or several downloads, and the file name of
// one that has not started.

namespace dwso {

// What the dialog opens with.
struct EditStart {
    std::string name{};
    std::string path{};
    std::string referrer{};
    std::vector<std::pair<std::string, std::string>> headers{};  // the others, with what may be shown of their values
    bool nameable = false;                                       // one target, which has not started
};
// Of `focused`, one of the `targets` downloads that the dialog changes.
EditStart editStart(const DownloadTask& focused, size_t targets);

// The text without the white space around it, when that differs from what was there.
std::optional<std::string> changedText(std::string_view now, std::string_view before);

enum class EditProblem { Name, SavePath };
// `name` is the file name that is to be set, if one is; `path` is the text of the field.
std::optional<EditProblem> editProblem(const std::optional<std::string>& name, std::string_view path);

// What a field has, and what it showed when the dialog opened.
struct EditedText {
    std::string_view now{};
    std::string_view before{};
};
// What Save does: it is refused, or sends what was changed, or has nothing to send.
struct EditSave {
    std::optional<EditProblem> problem{};
    std::optional<intent::EditItems> send{};
};
// `targets` are the downloads of the dialog that are still there. `name` is nothing where the name cannot be set.
EditSave editSave(std::vector<Uuid> targets, const std::optional<EditedText>& name, const EditedText& path,
                  const EditedText& referrer);

}  // namespace dwso

#endif  // DWSO_FRONT_EDIT_FORM_H_
