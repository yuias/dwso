#include "session/settings_operations.h"

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <vector>

#include "contract/refusal.h"
#include "model/config.h"

namespace dwso {
namespace {

// The folders are `a`, the default one, `b` and `c`.
Config threeFolders() {
    Config config = defaultConfig(R"(\\example-nas\downloads)");
    config.folders["a"] = {.name = "default", .save_path = R"(\\example-nas\downloads)"};
    config.folders["b"] = {.name = "Movies", .save_path = R"(\\example-nas\movies)"};
    config.folders["c"] = {.name = "Music", .save_path = R"(\\example-nas\music)"};
    return config;
}

struct Drafted {
    Config current = threeFolders();
    const Config original = current;
    Config draft = current;

    auto apply() { return applyDraft(current, original, draft); }

    // The refusal of the draft, which changed nothing.
    SettingsRefusal refused() {
        const Config before = current;
        const auto applied = apply();
        REQUIRE_FALSE(applied);
        CHECK(current == before);
        return applied.error();
    }
};

SettingsTarget folderField(std::string folder, FolderSettingsField field) {
    return FolderSettingsTarget{.folder = std::move(folder), .field = field};
}

TEST_CASE("A draft that swaps the names of two folders is applied") {
    Drafted d;
    d.draft.folders["b"].name = "Music";
    d.draft.folders["c"].name = "Movies";

    REQUIRE(d.apply());
    CHECK(d.current.folders["b"].name == "Music");
    CHECK(d.current.folders["c"].name == "Movies");
}

TEST_CASE("A blank default directory is refused at its field") {
    Drafted d;
    d.draft.download.default_directory = "  ";

    const SettingsRefusal refusal = d.refused();
    CHECK(refusal.refusal.kind == Refusal::Kind::EmptyDefaultDirectory);
    CHECK(refusal.target == SettingsTarget(AppSettingsField::DefaultDirectory));
}

TEST_CASE("A blank save path of a folder is refused at its field") {
    Drafted d;
    d.draft.folders["b"].save_path = " ";

    const SettingsRefusal refusal = d.refused();
    CHECK(refusal.refusal.kind == Refusal::Kind::EmptyFolderSavePath);
    CHECK(refusal.target == folderField("b", FolderSettingsField::SavePath));
}

TEST_CASE("A blank name of a folder is refused at its field") {
    Drafted d;
    d.draft.folders["b"].name = " ";

    const SettingsRefusal refusal = d.refused();
    CHECK(refusal.refusal.kind == Refusal::Kind::EmptyFolderName);
    CHECK(refusal.target == folderField("b", FolderSettingsField::Name));
}

TEST_CASE("The folder `default` keeps its name") {
    Drafted d;
    d.draft.folders["a"].name = "Other";

    CHECK(d.refused().refusal.kind == Refusal::Kind::DefaultFolderRename);
}

TEST_CASE("A name that another folder has is refused at the renamed one") {
    Drafted d;
    d.draft.folders["c"].name = " Movies ";

    const SettingsRefusal refusal = d.refused();
    CHECK(refusal.refusal.kind == Refusal::Kind::DuplicateFolderName);
    CHECK(refusal.refusal.detail == "Movies");
    CHECK(refusal.target == folderField("c", FolderSettingsField::Name));
}

TEST_CASE("A limit of a folder above the total is refused at that limit") {
    Drafted d;
    d.draft.folders["b"].max_concurrent = 4;  // the total is 3

    const SettingsRefusal refusal = d.refused();
    CHECK(refusal.refusal.kind == Refusal::Kind::Validation);
    CHECK(refusal.target == folderField("b", FolderSettingsField::MaxConcurrent));
}

TEST_CASE("A rule between the limits is refused at the one that the draft changed") {
    Drafted d;
    d.current.download.max_concurrent_per_folder = 2;
    Config original = d.current;
    d.draft = d.current;
    d.draft.download.parallel_folder_count = 2;  // 2 x 2 is above 3

    const auto applied = applyDraft(d.current, original, d.draft);
    REQUIRE_FALSE(applied);
    CHECK(applied.error().target == SettingsTarget(AppSettingsField::MaxActiveFolders));
}

TEST_CASE("A changed folder that is gone meanwhile is refused") {
    Drafted d;
    d.draft.folders["b"].auto_date_directory = true;
    d.current.folders.erase("b");

    CHECK(d.refused().refusal.kind == Refusal::Kind::FolderNotFound);
}

TEST_CASE("A limit that was changed elsewhere meanwhile is kept") {
    Drafted d;
    d.draft.general.language = "ja";
    d.current.download.max_concurrent = 7;

    REQUIRE(d.apply());
    CHECK(d.current.download.max_concurrent == 7);
    CHECK(d.current.general.language == "ja");
}

TEST_CASE("Paths are stored without the blanks around them") {
    Drafted d;
    d.draft.download.default_directory = R"( \\example-nas\dl )";

    REQUIRE(d.apply());
    CHECK(d.current.download.default_directory == R"(\\example-nas\dl)");
}

TEST_CASE("The changed settings that count after a restart are given") {
    Drafted d;
    d.draft.download.retry_count = 5;
    d.draft.scripts.enabled = false;

    const auto applied = d.apply();
    REQUIRE(applied);
    CHECK(*applied == std::vector{AppSettingsField::RetryCount, AppSettingsField::ScriptsEnabled});
}

}  // namespace
}  // namespace dwso
