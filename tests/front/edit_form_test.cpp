#include "front/edit_form.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

TEST_CASE("The name can be changed of one download that has not started") {
    const DownloadTask task;
    CHECK(editStart(task, 1).nameable);
    CHECK_FALSE(editStart(task, 2).nameable);
}

TEST_CASE("A value that differs in blanks only has not been changed") {
    CHECK_FALSE(changedText("  downloads ", "downloads").has_value());
    CHECK(changedText(" other ", "downloads") == "other");
}

TEST_CASE("A file name that is none is refused") { CHECK(editProblem("a/b.zip", "downloads") == EditProblem::Name); }

TEST_CASE("An emptied save path is refused") { CHECK(editProblem(std::nullopt, "  ") == EditProblem::SavePath); }

}  // namespace
}  // namespace dwso
