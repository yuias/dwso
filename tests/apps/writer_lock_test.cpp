// Commands that write, without a daemon, as processes that work on one config directory at the same time.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "apps/daemon_setup.h"
#include "base/utf.h"
#include "support/test_server.h"

namespace dwso {
namespace {

using testing::DaemonSetup;
using testing::Resource;
using testing::TestServer;

TEST_CASE("Two add that are started together keep both tasks") {
    const DaemonSetup setup;
    const auto first = testing::startDwso(setup.options({L"add", L"-q", L"http://127.0.0.1:9/first.bin"}));
    const auto second = testing::startDwso(setup.options({L"add", L"-q", L"http://127.0.0.1:9/second.bin"}));
    first->closeInput();
    second->closeInput();

    CHECK(first->wait() == 0u);
    CHECK(second->wait() == 0u);
    CHECK(setup.queue().size() == 2);
}

TEST_CASE("Beside start --wait, list works and a change ends with 4") {
    TestServer server;
    server.serve("/slow.bin", Resource{.size = 1000, .stall_at = 100});
    const DaemonSetup setup;
    const std::u16string url = toUtf16(server.url("/slow.bin"));
    const testing::DwsoRun add = setup.run({L"add", L"-q", std::wstring(url.begin(), url.end())});
    REQUIRE(add.code == 0u);
    const std::string id = add.output.substr(0, add.output.find('\n'));

    const auto waiting = testing::startDwso(setup.options({L"start", std::wstring(id.begin(), id.end()), L"--wait"}));
    waiting->closeInput();
    // By its GET it has loaded the queue, so it holds the writer lock.
    REQUIRE(testing::waitUntil([&server] {
        return std::ranges::any_of(server.requests(),
                                   [](const testing::SeenRequest& request) { return request.method == "GET"; });
    }));

    const testing::DwsoRun list = setup.run({L"list"});
    CHECK(list.code == 0u);
    CHECK(list.output.contains(id));
    const testing::DwsoRun change = setup.run({L"add", L"-q", L"http://127.0.0.1:9/other.bin"});
    CHECK(change.code == 4u);
    CHECK(change.errors == "Error: another dwso is working on this config directory; try again when it has ended\n");
    CHECK(setup.queue().size() == 1);
}

}  // namespace
}  // namespace dwso
