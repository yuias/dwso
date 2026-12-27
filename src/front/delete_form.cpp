#include "front/delete_form.h"

#include <algorithm>
#include <iterator>
#include <set>

namespace dwso {

std::vector<Uuid> stillQueued(std::span<const Uuid> ids, const Snapshot& snapshot) {
    const std::set<Uuid> wanted(ids.begin(), ids.end());
    std::set<Uuid> found;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (wanted.contains(row.id)) found.insert(row.id);
        }
    }
    std::vector<Uuid> left;
    std::ranges::copy_if(ids, std::back_inserter(left), [&found](const Uuid& id) { return found.contains(id); });
    return left;
}

}  // namespace dwso
