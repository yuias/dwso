#include "session/queue_operations.h"

#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/post.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/notice.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/task.h"
#include "session/stop_flag.h"
#include "session/url_source.h"

namespace dwso {
namespace {

using testing::Fixture;
using testing::FixtureOptions;
using testing::makeTask;
using Ids = std::vector<Uuid>;

// The operations on real downloads, whose attempts end when the test says so.
struct Operations : Fixture {
    explicit Operations(FixtureOptions options = {})
        : Fixture(std::move(options)), operations(*downloads, stopped, [](LogLevel, const std::string&) {}) {}

    std::optional<Notice> run(QueueOperations::Result operation) { return complete(std::move(operation)); }

    // Tasks in the folder `a`, in this order.
    Ids addSome(size_t count) {
        Ids ids;
        for (size_t i = 0; i < count; ++i) ids.push_back(add(std::format("http://host.test/{}.bin", i)));
        return ids;
    }

    // The queue of the folder `a`.
    Ids queued() const {
        Ids ids;
        for (const DownloadTask& each : downloads->tasks("a")) ids.push_back(each.id);
        return ids;
    }

    // Five failed downloads in a row pause the host of these tests.
    void pauseHost() {
        for (int i = 0; i < 5; ++i) {
            const Uuid id = add(std::format("http://host.test/broken{}.bin", i));
            start(id);
            finish(id, {.error = "broken"});
            until([&] { return downloads->runState(id) == RunState::Idle; });
        }
    }

    DownloadStatus status(Uuid id) const { return task(id).status; }

    StopFlag stopped;
    QueueOperations operations;
};

template <class T>
T noticeOf(const std::optional<Notice>& notice) {
    REQUIRE(notice);
    REQUIRE(std::holds_alternative<T>(*notice));
    return std::get<T>(*notice);
}

TEST_CASE("with a running download as the focused one, the runs of the targets are paused") {
    Operations operations({.total = 1});
    const Ids ids = operations.addSome(3);
    operations.start(ids[0]);
    operations.start(ids[1]);

    CHECK_FALSE(operations.run(operations.operations.toggle(ids[0], ids)));

    CHECK(operations.status(ids[0]) == DownloadStatus::Paused);
    CHECK(operations.status(ids[1]) == DownloadStatus::Paused);
    CHECK(operations.status(ids[2]) == DownloadStatus::Pending);  // it had no run
}

TEST_CASE("with an idle download as the focused one, the targets are started") {
    Operations operations;
    const Ids ids = operations.addSome(2);

    CHECK_FALSE(operations.run(operations.operations.toggle(ids[1], ids)));

    CHECK(operations.status(ids[0]) == DownloadStatus::Downloading);
    CHECK(operations.status(ids[1]) == DownloadStatus::Downloading);
}

TEST_CASE("a start that a paused host refuses is counted") {
    Operations operations;
    operations.pauseHost();
    const Uuid id = operations.add("http://host.test/next.bin");

    const auto notice = operations.run(operations.operations.toggle(id, {id}));

    CHECK(noticeOf<notice::NotStarted>(notice).count == 1);
}

TEST_CASE("a start of a download that is being stopped is counted as busy") {
    Operations operations({.attempts = 2});
    const Uuid id = operations.add();
    operations.start(id);
    operations.finish(id, {.error = "broken"});
    operations.until([&] { return operations.downloads->runState(id) == RunState::RetryBackoff; });

    // The pause has asked the run to stop, and the run has not yet ended when the start reaches it.
    std::shared_ptr<std::optional<std::optional<Notice>>> started;
    asio::post(*operations.context, [&] {
        asio::co_spawn(*operations.context, operations.downloads->pause(id), asio::detached);
        started = operations.spawn(operations.operations.toggle(std::nullopt, {id}));
    });
    operations.until([&] { return started && started->has_value(); });

    CHECK(noticeOf<notice::Busy>(**started).count == 1);
}

TEST_CASE("retry starts only the failed targets") {
    Operations operations({.tasks = {makeTask("http://host.test/a.bin", "a", DownloadStatus::Error),
                                     makeTask("http://host.test/b.bin", "a", DownloadStatus::Paused)}});
    const Ids ids = operations.queued();

    operations.run(operations.operations.retry(ids));

    CHECK(operations.status(ids[0]) == DownloadStatus::Downloading);
    CHECK(operations.status(ids[1]) == DownloadStatus::Paused);
}

TEST_CASE("resume all starts the paused and the failed downloads, not the pending ones") {
    Operations operations({.tasks = {makeTask("http://host.test/a.bin", "a", DownloadStatus::Error),
                                     makeTask("http://host.test/b.bin", "b", DownloadStatus::Paused),
                                     makeTask("http://host.test/c.bin", "a", DownloadStatus::Pending)}});
    const Ids ids = operations.queued();
    const Uuid other = operations.downloads->tasks("b").at(0).id;

    operations.run(operations.operations.resumeAll());

    CHECK(operations.status(ids[0]) == DownloadStatus::Downloading);
    CHECK(operations.status(other) == DownloadStatus::Downloading);
    CHECK(operations.status(ids[1]) == DownloadStatus::Pending);
}

TEST_CASE("the start of a folder starts its pending downloads only") {
    Operations operations({.tasks = {makeTask("http://host.test/a.bin", "a", DownloadStatus::Pending),
                                     makeTask("http://host.test/b.bin", "a", DownloadStatus::Paused),
                                     makeTask("http://host.test/c.bin", "b", DownloadStatus::Pending)}});
    const Ids ids = operations.queued();

    operations.run(operations.operations.startFolder("a"));

    CHECK(operations.status(ids[0]) == DownloadStatus::Downloading);
    CHECK(operations.status(ids[1]) == DownloadStatus::Paused);
    CHECK(operations.status(operations.downloads->tasks("b").at(0).id) == DownloadStatus::Pending);
}

TEST_CASE("a pause that does not end in time is counted") {
    Operations operations({.claim_wait = std::chrono::milliseconds(1)});
    operations.attempts.stubborn = true;
    const Uuid id = operations.add();
    operations.start(id);
    operations.until([&] { return operations.attempts.running(id) != nullptr; });

    CHECK(noticeOf<notice::Busy>(operations.run(operations.operations.pauseAll())).count == 1);
    operations.end(id, {});
}

TEST_CASE("an undone delete gives the downloads back in their places") {
    Operations operations;
    const Ids ids = operations.addSome(5);

    CHECK_FALSE(operations.run(operations.operations.deleteTasks({ids[0], ids[2], ids[3]})));
    CHECK(operations.queued() == Ids{ids[1], ids[4]});
    REQUIRE(operations.downloads->history().size() == 3);
    CHECK(operations.downloads->history()[0].status == DownloadStatus::Deleted);
    CHECK(operations.operations.undoBatches() == 1);

    const auto notice = operations.run(operations.operations.undoDelete());

    CHECK(noticeOf<notice::Restored>(notice).restored == 3);
    CHECK(operations.queued() == ids);
    CHECK(operations.downloads->history().empty());
    CHECK(operations.operations.undoBatches() == 0);
}

TEST_CASE("a deleted failed download has in History the retries that the list showed") {
    DownloadTask failed = makeTask("http://host.test/a.bin", "a", DownloadStatus::Error);
    failed.retry_count = 4;
    Operations operations({.tasks = {failed}});

    operations.run(operations.operations.deleteTasks({failed.id}));

    REQUIRE(operations.downloads->history().size() == 1);
    CHECK(operations.downloads->history()[0].retry_count == 3);

    operations.run(operations.operations.undoDelete());

    // The record itself keeps its count.
    CHECK(operations.task(failed.id).retry_count == 4);
}

TEST_CASE("the eleventh delete drops the first one from the undo") {
    Operations operations;
    const Ids ids = operations.addSome(11);
    for (const Uuid id : ids) operations.run(operations.operations.deleteTasks({id}));
    REQUIRE(operations.operations.undoBatches() == 10);

    while (operations.operations.undoBatches() > 0) operations.run(operations.operations.undoDelete());

    CHECK(operations.queued() == Ids(ids.begin() + 1, ids.end()));
    CHECK_FALSE(operations.run(operations.operations.undoDelete()));
}

TEST_CASE("an undo counts the downloads that are not started again") {
    // The folder `b` starts what is put into it.
    Operations operations({.configure = [](Config& config) { config.folders["b"].auto_start_downloads = true; }});
    operations.pauseHost();
    const Uuid id = operations.add("http://host.test/next.bin", "b");
    operations.run(operations.operations.deleteTasks({id}));

    const auto restored = noticeOf<notice::Restored>(operations.run(operations.operations.undoDelete()));

    CHECK(restored.restored == 1);
    CHECK(restored.not_started == 1);
}

TEST_CASE("all downloads of a folder are deleted as one batch") {
    Operations operations;
    const Ids ids = operations.addSome(2);
    const Uuid other = operations.add("http://host.test/other.bin", "b");

    operations.run(operations.operations.deleteFolderTasks("a"));

    CHECK(operations.queued().empty());
    CHECK(operations.downloads->task(other));
    CHECK(operations.operations.undoBatches() == 1);
}

TEST_CASE("a failed save is told in place of what the operation has to say") {
    Operations operations;
    const Uuid id = operations.add();
    operations.run(operations.operations.deleteTasks({id}));
    operations.flush();
    // Nothing can be renamed over a directory.
    std::filesystem::remove(operations.directory.queueFile());
    std::filesystem::create_directory(operations.directory.queueFile());

    const auto notice = operations.run(operations.operations.undoDelete());

    CHECK_FALSE(noticeOf<notice::SaveFailed>(notice).error.empty());
}

TEST_CASE("targets move up one row, behind a target that stays") {
    Operations operations;
    const Ids ids = operations.addSome(5);

    operations.run(operations.operations.reorder({ids[0], ids[2], ids[3]}, ReorderTo::Up));

    CHECK(operations.queued() == Ids{ids[0], ids[2], ids[3], ids[1], ids[4]});
}

TEST_CASE("targets move down one row, the last one to the end") {
    Operations operations;
    const Ids ids = operations.addSome(4);

    operations.run(operations.operations.reorder({ids[0], ids[2]}, ReorderTo::Down));

    CHECK(operations.queued() == Ids{ids[1], ids[0], ids[3], ids[2]});
}

TEST_CASE("targets move to the top as a block in their order") {
    Operations operations;
    const Ids ids = operations.addSome(4);

    operations.run(operations.operations.reorder({ids[1], ids[3]}, ReorderTo::Top));

    CHECK(operations.queued() == Ids{ids[1], ids[3], ids[0], ids[2]});
}

TEST_CASE("targets move to the bottom as a block in their order") {
    Operations operations;
    const Ids ids = operations.addSome(4);

    operations.run(operations.operations.reorder({ids[0], ids[2]}, ReorderTo::Bottom));

    CHECK(operations.queued() == Ids{ids[1], ids[3], ids[0], ids[2]});
}

TEST_CASE("a limit that the configuration does not allow is refused") {
    // Two folders with two downloads each need a limit of at least four.
    Operations operations({.total = 4, .configure = [](Config& config) {
                               config.download.max_concurrent_per_folder = 2;
                               config.download.parallel_folder_count = 2;
                           }});

    const auto notice = operations.run(operations.operations.setMaxConcurrent(1));

    CHECK(noticeOf<notice::Failed>(notice).refusal.kind == Refusal::Kind::Validation);
    CHECK(operations.downloads->limits().total == 4);
}

TEST_CASE("added links go to the named folder, without its duplicates") {
    Operations operations({.configure = [](Config& config) { config.folders["b"].prevent_duplicate_url = true; }});
    operations.add("http://host.test/a.bin", "b");

    const auto notice =
            operations.run(operations.operations.add(urlsOfText("http://host.test/a.bin http://host.test/b.bin"), "b"));

    const auto added = noticeOf<notice::Added>(notice);
    CHECK(added.folder == "other");
    CHECK(added.summary.added == 1);
    CHECK(added.summary.duplicates == 1);
    CHECK(operations.downloads->tasks("b").size() == 2);
}

TEST_CASE("links for a folder that is gone are refused") {
    Operations operations;

    const auto notice = operations.run(operations.operations.add(urlsOfText("http://host.test/a.bin"), "gone"));

    CHECK(noticeOf<notice::Failed>(notice).refusal.kind == Refusal::Kind::FolderNotFound);
}

TEST_CASE("a text without a link gives its own notice") {
    Operations operations;

    const auto notice = operations.run(operations.operations.add(urlsOfText("no link"), "a"));

    CHECK(noticeOf<notice::NoUrl>(notice).too_large == 0);
}

TEST_CASE("an edit changes the referrer, the save path and the name of a download that never started") {
    Operations operations;
    const Uuid id = operations.add();

    CHECK_FALSE(operations.run(operations.operations.edit(
            {.targets = {id}, .save_path = "elsewhere", .referrer = "http://host.test/p", .filename = "new.bin"})));

    CHECK(operations.task(id).save_path == "elsewhere");
    CHECK(operations.task(id).headers.at("Referer") == "http://host.test/p");
    CHECK(operations.task(id).filename == "new.bin");
}

TEST_CASE("an emptied referrer removes the header") {
    DownloadTask task = makeTask();
    task.headers = {{"referer", "http://host.test/p"}, {"Accept-Language", "ja"}};
    Operations operations({.tasks = {task}});

    operations.run(operations.operations.edit({.targets = {task.id}, .referrer = ""}));

    CHECK(operations.task(task.id).headers == std::map<std::string, std::string>{{"Accept-Language", "ja"}});
}

TEST_CASE("a running download is counted once by an edit of its path and name") {
    Operations operations;
    const Uuid id = operations.add();
    operations.start(id);

    const auto notice =
            operations.run(operations.operations.edit({.targets = {id}, .save_path = "elsewhere", .filename = "x"}));

    CHECK(noticeOf<notice::Skipped>(notice).count == 1);
}

TEST_CASE("a move of a running download makes it pending in the new folder") {
    Operations operations;
    const Uuid id = operations.add();
    operations.start(id);

    CHECK_FALSE(operations.run(operations.operations.changeFolder({id}, "b")));

    CHECK(operations.task(id).folder_id == "b");
    CHECK(operations.status(id) == DownloadStatus::Pending);
}

TEST_CASE("a move to a folder that is not there is counted") {
    Operations operations;
    const Uuid id = operations.add();

    const auto notice = operations.run(operations.operations.changeFolder({id}, "gone"));

    CHECK(noticeOf<notice::NotMoved>(notice).count == 1);
}

TEST_CASE("a deleted folder gives its downloads back to the default folder by one undo") {
    Operations operations;
    const Uuid first = operations.add("http://host.test/a.bin", "b");
    const Uuid second = operations.add("http://host.test/b.bin", "b");

    const auto removal = operations.complete(operations.operations.deleteFolder("b"));
    CHECK(removal.removed);
    CHECK_FALSE(removal.notice);
    CHECK_FALSE(operations.downloads->config().folders.contains("b"));
    CHECK(operations.operations.undoBatches() == 1);

    operations.run(operations.operations.undoDelete());

    CHECK(operations.queued() == Ids{first, second});
}

TEST_CASE("a download that is busy keeps its folder") {
    Operations operations({.claim_wait = std::chrono::milliseconds(1)});
    operations.attempts.stubborn = true;
    const Uuid id = operations.add("http://host.test/a.bin", "b");
    operations.start(id);
    operations.until([&] { return operations.attempts.running(id) != nullptr; });

    const auto removal = operations.complete(operations.operations.deleteFolder("b"));

    CHECK_FALSE(removal.removed);
    const auto notice = noticeOf<notice::Failed>(removal.notice);
    CHECK(notice.refusal.kind == Refusal::Kind::FolderBusy);
    CHECK(notice.refusal.count == 1);
    CHECK(operations.downloads->config().folders.contains("b"));
    operations.end(id, {});
}

TEST_CASE("a download that was added while its folder was deleted goes with it") {
    Operations operations;
    operations.add("http://host.test/a.bin", "b");

    // The add runs while the configuration is saved, on the thread that both wait for.
    const auto removal = operations.spawn(operations.operations.deleteFolder("b"));
    const auto added =
            operations.spawn(operations.downloads->add({.urls = {"http://host.test/late.bin"}, .folder_id = "b"}));
    operations.until([&] { return removal->has_value() && added->has_value(); });

    REQUIRE(**added);
    CHECK(operations.downloads->tasks().empty());
    CHECK(operations.operations.undoBatches() == 1);
    CHECK(operations.downloads->history().size() == 2);
}

TEST_CASE("the folder `default` is not deleted") {
    Operations operations;
    operations.add();

    const auto removal = operations.complete(operations.operations.deleteFolder("a"));

    CHECK(noticeOf<notice::Failed>(removal.notice).refusal.kind == Refusal::Kind::DefaultFolderDelete);
    CHECK(operations.downloads->tasks("a").size() == 1);
}

TEST_CASE("a move of a download whose run does not end in time is counted as busy") {
    Operations operations({.claim_wait = std::chrono::milliseconds(1)});
    operations.attempts.stubborn = true;
    const Uuid id = operations.add();
    operations.start(id);
    operations.until([&] { return operations.attempts.running(id) != nullptr; });

    CHECK(noticeOf<notice::Busy>(operations.run(operations.operations.changeFolder({id}, "b"))).count == 1);
    operations.end(id, {});
}

}  // namespace
}  // namespace dwso
