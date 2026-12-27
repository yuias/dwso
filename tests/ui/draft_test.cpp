#include "ui/settings/draft.h"

#include <catch2/catch_test_macros.hpp>
#include <optional>

#include "support/mock_data.h"

namespace dwso {
namespace {

using Kind = Number::Kind;

const Number kTotal{.kind = Kind::MaxConcurrent};

TEST_CASE("A limit of 0 is not taken") {
    Draft draft(mockConfig());
    draft.type(kTotal, "0");
    CHECK(draft.firstWrong() == kTotal);
    CHECK(draft.config().download.max_concurrent == 3);
}

TEST_CASE("A text that is no number is not taken, and stays in its box") {
    Draft draft(mockConfig());
    draft.type(kTotal, "x");
    CHECK(draft.firstWrong() == kTotal);
    CHECK(draft.text(kTotal) == "x");
    CHECK(draft.changed());
}

TEST_CASE("A retry count of 0 is taken") {
    Draft draft(mockConfig());
    draft.type({.kind = Kind::RetryCount}, "0");
    CHECK_FALSE(draft.firstWrong());
    CHECK(draft.config().download.retry_count == 0);
}

TEST_CASE("An empty box unsets an optional limit") {
    Draft draft(mockConfig());
    draft.type({.kind = Kind::MaxPerFolder}, "");
    CHECK_FALSE(draft.firstWrong());
    CHECK_FALSE(draft.config().download.max_concurrent_per_folder);
}

TEST_CASE("A font size of 40 is not taken") {
    Draft draft(mockConfig());
    draft.type({.kind = Kind::FontSize}, "40");
    CHECK(draft.firstWrong() == Number{.kind = Kind::FontSize});
}

TEST_CASE("A 0 that the file holds is not an error until it is typed") {
    Config config = mockConfig();
    config.download.max_concurrent = 0;
    Draft draft(config);
    CHECK_FALSE(draft.firstWrong());
    CHECK_FALSE(draft.changed());
}

TEST_CASE("The first wrong box is that of the earlier tab") {
    Draft draft(mockConfig());
    draft.type({.kind = Kind::FontSize}, "x");
    draft.type({.kind = Kind::MaxFolders}, "x");
    CHECK(draft.firstWrong() == Number{.kind = Kind::MaxFolders});
}

TEST_CASE("A number that is typed as it was keeps its text and changes nothing") {
    Draft draft(mockConfig());
    draft.type(kTotal, "03");
    CHECK(draft.text(kTotal) == "03");
    CHECK_FALSE(draft.changed());
}

TEST_CASE("A read configuration keeps what the user changed and gives the rest its new value") {
    Draft draft(mockConfig());
    draft.type(kTotal, "5");
    draft.type({.kind = Kind::RetryCount}, "03");  // as it was
    Config read = mockConfig();
    read.download.max_concurrent = 4;
    read.download.retry_count = 9;
    read.general.language = "ja";

    draft.rebase(read);

    CHECK(draft.original() == read);
    CHECK(draft.text(kTotal) == "5");
    CHECK(draft.config().download.max_concurrent == 5);
    CHECK(draft.text({.kind = Kind::RetryCount}) == "9");
    CHECK(draft.config().general.language == "ja");
}

TEST_CASE("A folder that was created or deleted is so in the original too") {
    Draft draft(mockConfig());
    Config config = mockConfig();
    config.folders["new"] = {.name = "folder_1", .save_path = "new"};

    draft.folderCreated("new", config);
    draft.folderDeleted("k1");

    CHECK(draft.original().folders.contains("new"));
    CHECK_FALSE(draft.original().folders.contains("k1"));
    CHECK_FALSE(draft.changed());
}

}  // namespace
}  // namespace dwso
