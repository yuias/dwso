#include "front/edit_form.h"

#include "base/utf.h"
#include "front/task_facts.h"
#include "model/naming.h"
#include "model/task_edit.h"

namespace dwso {

EditStart editStart(const DownloadTask& focused, size_t targets) {
    ShownHeaders headers = headersOf(focused);
    return {.name = focused.filename,
            .path = focused.save_path,
            .referrer = std::move(headers.referrer),
            .headers = std::move(headers.others),
            .nameable = targets == 1 && neverStarted(focused)};
}

std::optional<std::string> changedText(std::string_view now, std::string_view before) {
    const std::string_view trimmed = trimWhiteSpace(now);
    if (trimmed == trimWhiteSpace(before)) return std::nullopt;
    return std::string(trimmed);
}

std::optional<EditProblem> editProblem(const std::optional<std::string>& name, std::string_view path) {
    if (name && (name->empty() || sanitizeFilename(*name) != *name)) return EditProblem::Name;
    if (trimWhiteSpace(path).empty()) return EditProblem::SavePath;
    return std::nullopt;
}

}  // namespace dwso
