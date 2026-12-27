#include "contract/notice_text.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "contract/notice.h"
#include "contract/refusal.h"
#include "contract/translator.h"

namespace dwso {
namespace {

Notice added(AddSummary summary) { return notice::Added{.folder = "default", .summary = std::move(summary)}; }

// One for each message that a notice can show, so that a text that falls back to English is seen.
std::vector<Notice> noticeForEachMessage() {
    std::vector<Notice> notices{
            added({.added = 1}),
            added({.added = 2}),
            added({.duplicates = 1}),
            added({.invalid_ranges = 1}),
            added({.start_errors = {"no slot"}}),
            added({.truncated = true}),
            notice::Added{.skipped_files = 1},
            notice::Added{.too_large = 1},
            notice::NoUrl{},
            notice::Busy{.count = 1},
            notice::Skipped{.count = 1},
            notice::NotStarted{.count = 1},
            notice::Restored{.restored = 1},
            notice::Restored{.refused = 1},
            notice::NotMoved{.count = 1},
            notice::OpenFailed{.path = "downloads"},
            notice::SaveFailed{.error = "disk full"},
            notice::ConfigReloaded{},
            notice::ScriptsReloaded{},
            notice::FontMissing{.name = "Noto"},
            notice::ClipboardBusy{},
            notice::ClipboardTooLarge{},
            notice::DrawingFailed{.error = "x"},
    };
    using enum Refusal::Kind;
    for (const Refusal::Kind kind :
         {FolderNotFound, EmptyFolderName, EmptyDefaultDirectory, EmptyFolderSavePath, DuplicateFolderName,
          DefaultFolderRename, DefaultFolderDelete, FolderBusy, ReloadWhileActive, ScriptsDisabled, ReloadScripts,
          ReloadConfig, Validation, NotSaved}) {
        notices.emplace_back(notice::Failed{.refusal = {.kind = kind, .detail = "x", .count = 1}});
    }
    using enum AppSettingsField;
    for (const AppSettingsField field :
         {Language, SkipDownloadPreview, UserAgent, ReferrerPolicy, RetryCount, MaxConcurrent, MaxConcurrentPerFolder,
          MaxActiveFolders, ScriptsEnabled, DefaultDirectory}) {
        notices.emplace_back(notice::RestartRequired{.fields = {field}});
    }
    return notices;
}

TEST_CASE("Every message of a notice is there in English and in Japanese") {
    const Translator english("en", {});
    const Translator japanese("ja", {});

    for (const Notice& notice : noticeForEachMessage()) {
        const std::string in_english = noticeText(english, notice);
        const std::string in_japanese = noticeText(japanese, notice);
        INFO(in_english << " / " << in_japanese);
        CHECK_FALSE(in_english.empty());
        CHECK(in_japanese != in_english);
        for (const std::string& text : {in_english, in_japanese}) {
            CHECK_FALSE(text.contains("[missing:"));
            CHECK_FALSE(text.contains("{{"));
        }
    }
}

TEST_CASE("A folder that is kept says that its downloads are still stopping") {
    const Notice notice = notice::Failed{.refusal = {.kind = Refusal::Kind::FolderBusy, .count = 2}};

    CHECK(noticeText(Translator("en", {}), notice) ==
          "The folder was kept: 2 download(s) are still stopping. Delete it again in a moment");
}

TEST_CASE("An undo names the downloads that it could not start again after the others, as an error") {
    const Notice notice = notice::Restored{.restored = 2, .not_started = 1};

    CHECK(noticeText(Translator("en", {}), notice) ==
          "2 download(s) restored; 1 download(s) not started: the server failed too often, try again later");
    CHECK(isError(notice));
}

}  // namespace
}  // namespace dwso
