#include "contract/snapshot.h"

#include <catch2/catch_test_macros.hpp>

#include "model/task.h"

namespace dwso {
namespace {

TEST_CASE("A download that waits for a slot is shown as pending") {
    const Row row{.status = DownloadStatus::Downloading, .waiting = true};

    CHECK(row.shownStatus() == DownloadStatus::Pending);
}

}  // namespace
}  // namespace dwso
