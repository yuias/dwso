#include "contract/notice.h"

#include <variant>

namespace dwso {
namespace {

struct Judge {
    bool operator()(const notice::Added& added) const {
        const AddSummary& summary = added.summary;
        return added.skipped_files > 0 || added.too_large > 0 || summary.duplicates > 0 || summary.invalid_ranges > 0 ||
               !summary.start_errors.empty() || summary.truncated;
    }
    bool operator()(const notice::Restored& restored) const { return restored.refused > 0 || restored.not_started > 0; }
    bool operator()(const notice::ConfigReloaded& /*done*/) const { return false; }
    bool operator()(const notice::ScriptsReloaded& /*done*/) const { return false; }
    bool operator()(const notice::RestartRequired& /*done*/) const { return false; }
    // Every other one says that something did not happen.
    template <class Other>
    bool operator()(const Other& /*other*/) const {
        return true;
    }
};

}  // namespace

bool isError(const Notice& notice) { return std::visit(Judge{}, notice); }

}  // namespace dwso
