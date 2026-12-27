#include "front/delete_form.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

namespace dwso {
namespace {

Uuid id(int number) {
    Uuid out;
    out.bytes[15] = static_cast<uint8_t>(number);
    return out;
}

TEST_CASE("Downloads that are gone are left out, and the others keep their order") {
    Snapshot snapshot;
    snapshot.folders = {{.id = "a", .rows = {{.id = id(1)}}}, {.id = "b", .rows = {{.id = id(3)}}}};
    const std::vector<Uuid> asked = {id(3), id(2), id(1)};
    CHECK(stillQueued(asked, snapshot) == std::vector{id(3), id(1)});
}

}  // namespace
}  // namespace dwso
