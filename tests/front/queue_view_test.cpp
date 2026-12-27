#include "front/queue_view.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

// The folder `gone` that was shown is not in it. The default one is not the first.
Snapshot twoFolders() {
    Snapshot snapshot;
    snapshot.folders = {{.id = "first", .name = "first"}, {.id = "usual", .name = "usual", .is_default = true}};
    return snapshot;
}

TEST_CASE("A folder that is gone gives way to the default one, which the core is to be told") {
    QueueView view;
    view.folder = "gone";
    CHECK(followFolders(view, twoFolders()) == "usual");
    CHECK(view.folder == "usual");
    CHECK_FALSE(view.history);
}

TEST_CASE("In History a folder that is gone is replaced and History stays") {
    QueueView view;
    view.folder = "gone";
    view.showHistory();
    CHECK(followFolders(view, twoFolders()) == "usual");
    CHECK(view.folder == "usual");
    CHECK(view.history);
}

}  // namespace
}  // namespace dwso
