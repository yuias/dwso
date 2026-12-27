// The target is called as OLE calls it. No window is registered.

#include "shell/windows/drop_target.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>
#include <vector>

#include "fake_data.h"

namespace dwso {
namespace {

using testing::FakeData;
using testing::utf16Bytes;

// The window behind the target.
struct Target {
    bool accepts = true;
    int overs = 0;
    int leaves = 0;
    std::vector<DroppedData> drops{};
    FakeData data{{{.format = CF_UNICODETEXT, .bytes = utf16Bytes(u"https://example.com/a")}}};
    wil::com_ptr<IDropTarget> target =
            makeDropTarget({.accepts = [this] { return accepts; },
                            .over = [this](POINT /*at*/) { ++overs; },
                            .leave = [this] { ++leaves; },
                            .drop = [this](POINT /*at*/, DroppedData dropped) { drops.push_back(std::move(dropped)); },
                            .failed = [](const char* why) { FAIL(why); }},
                           932);

    // What the target answers to a source that allows this.
    DWORD enter(DWORD allowed, IDataObject* offered = nullptr) {
        DWORD effect = allowed;
        REQUIRE(target->DragEnter(offered ? offered : &data, 0, {}, &effect) == S_OK);
        return effect;
    }

    DWORD drop(DWORD allowed) {
        DWORD effect = allowed;
        REQUIRE(target->Drop(&data, 0, {}, &effect) == S_OK);
        return effect;
    }
};

TEST_CASE("A source that may only move gets the answer that nothing is done") {
    Target t;
    CHECK(t.enter(DROPEFFECT_MOVE) == DROPEFFECT_NONE);
    CHECK(t.overs == 0);
}

TEST_CASE("A source that may only link gets a link") {
    Target t;
    CHECK(t.enter(DROPEFFECT_LINK) == DROPEFFECT_LINK);
    CHECK(t.overs == 1);
}

TEST_CASE("A drop hands over what was read, as a copy and not a move") {
    Target t;
    t.enter(DROPEFFECT_COPY | DROPEFFECT_MOVE);
    CHECK(t.drop(DROPEFFECT_COPY | DROPEFFECT_MOVE) == DROPEFFECT_COPY);
    REQUIRE(t.drops.size() == 1);
    CHECK(t.drops.front().text == "https://example.com/a");
}

TEST_CASE("A window that stops accepting is left, and nothing is dropped on it") {
    Target t;
    t.enter(DROPEFFECT_COPY);
    t.accepts = false;
    CHECK(t.drop(DROPEFFECT_COPY) == DROPEFFECT_NONE);
    CHECK(t.leaves == 1);
    CHECK(t.drops.empty());
}

TEST_CASE("Data without a format that is read is refused") {
    Target t;
    FakeData picture({{.format = CF_DIB, .bytes = "picture"}});
    CHECK(t.enter(DROPEFFECT_COPY, &picture) == DROPEFFECT_NONE);
}

}  // namespace
}  // namespace dwso
