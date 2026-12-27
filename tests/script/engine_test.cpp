#include "script/engine.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>
#include <vector>

#include "script/engine_fixture.h"
#include "script/events.h"

namespace dwso {
namespace {

using testing::ScriptFixture;
using namespace std::chrono_literals;
using Lines = std::vector<std::string>;

BeforeRequestEvent request(std::string url = "u") { return {.url = std::move(url)}; }

// A clock that is a second later each time that it is asked.
MonotonicClock tickingClock() {
    return [time = std::chrono::steady_clock::time_point()]() mutable { return time += 1s; };
}

TEST_CASE("Scripts run in the order of the bytes of their names, and the handlers of one in the order of their calls") {
    ScriptFixture f;
    f.write("a.js",
            "dwso.on('beforeRequest', e => { e.url += 'a1'; });"
            "dwso.on('beforeRequest', e => { e.url += 'a2'; });");
    f.write("B.js", "dwso.on('beforeRequest', e => { e.url += 'B'; });");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.url == "uBa1a2");
    CHECK(report.ran == 3);
}

TEST_CASE("A script that is switched off is passed over, and one without a switch runs") {
    ScriptFixture f;
    f.write("a.js", "dwso.on('beforeRequest', e => { e.url += 'a'; });");
    f.write("b.js", "dwso.on('beforeRequest', e => { e.url += 'b'; });");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    f.scripts().run(event, {{"a.js", false}});

    CHECK(event.url == "ub");
}

TEST_CASE("A filter is compared with the URL as the handlers before have left it") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.url = 'https://pbs.twimg.com/a'; });
        dwso.on('beforeRequest', e => { e.headers['New'] = '1'; }, 'twimg.com');
        dwso.on('beforeRequest', e => { e.headers['Old'] = '1'; }, 'example.com');
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request("https://example.com/a");

    f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"New", "1"}});
}

TEST_CASE("Each handler gets a new object, and false skips the later ones after its changes are taken") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.seen = true; });
        dwso.on('beforeRequest', e => { e.headers['Seen'] = String(e.seen); return false; });
        dwso.on('beforeRequest', e => { e.url = 'later'; });
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"Seen", "undefined"}});
    CHECK(event.url == "u");
    CHECK(report.stopped);
    CHECK(report.ran == 2);
}

TEST_CASE("The changes of a handler that throws are dropped, and the next handler runs") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.url += 'thrown'; throw new Error('boom'); });
        dwso.on('beforeRequest', e => { e.url += 'next'; });
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.url == "unext");
    CHECK(report.ran == 1);
    REQUIRE(report.errors.size() == 1);
    CHECK(report.errors[0].starts_with("a.js: Error: boom"));
}

TEST_CASE("A changed member of a wrong type is an error of this handler alone") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.headers['First'] = '1'; });
        dwso.on('beforeRequest', e => { e.headers['X-Count'] = 5; });
        dwso.on('beforeRequest', e => { e.headers['Last'] = '1'; });
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"First", "1"}, {"Last", "1"}});
    CHECK(report.ran == 2);
    CHECK(f.logged(LogLevel::Error, "Script execution error in a.js: headers is not an object with strings as values"));
}

TEST_CASE("A file that fails to load registers nothing, and the others load") {
    ScriptFixture f;
    const std::string handler = "dwso.on('beforeRequest', e => { e.url += 'failed'; });";
    f.write("a.js", handler + "throw new Error('boom');");
    f.write("b.js", handler + "dwso.on('noSuchEvent', () => {});");
    f.write("c.js", handler + "dwso.on('beforeRequest', () => {}, '^(');");
    f.write("d.js", "dwso.on('beforeRequest', e => { e.url += 'd'; });");

    const auto loaded = f.load();

    REQUIRE_FALSE(loaded);
    CHECK(loaded.error().message.starts_with("3 script(s) failed to load: a.js: Error: boom"));
    CHECK(loaded.error().message.contains("; b.js: Invalid event name: noSuchEvent; "));
    CHECK(loaded.error().message.contains("; c.js: Invalid URL filter pattern: ^(: "));
    CHECK(f.logged(LogLevel::Error, "Failed to load script b.js: Invalid event name: noSuchEvent"));
    CHECK(f.logged(LogLevel::Info, "Loaded script: d.js"));
    BeforeRequestEvent event = request();
    f.scripts().run(event, {});
    CHECK(event.url == "ud");
}

TEST_CASE("A file that runs too long while it loads registers nothing") {
    ScriptFixture f;
    f.options.now = tickingClock();
    f.write("a.js", "dwso.on('beforeRequest', e => { e.url += 'a'; }); for (;;) {}");

    const auto loaded = f.load();

    REQUIRE_FALSE(loaded);
    CHECK(loaded.error().message == "1 script(s) failed to load: a.js: ran longer than 30 s");
    BeforeRequestEvent event = request();
    CHECK(f.scripts().run(event, {}).ran == 0);
}

TEST_CASE("A handler that runs past the time limit is ended, and the later one runs") {
    ScriptFixture f;
    f.options.now = tickingClock();
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.url += 'looped'; for (;;) {} });
        dwso.on('beforeRequest', e => { e.url += 'later'; });
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.url == "ulater");
    CHECK(report.errors == Lines{"a.js: ran longer than 30 s"});
    CHECK(f.logged(LogLevel::Error, "Script execution error in a.js: ran longer than 30 s"));
}

TEST_CASE("Without a time limit, a handler that is asked about 100 times ends") {
    ScriptFixture f;
    int asked = 0;
    f.options.time_limit = 0ms;
    f.options.now = tickingClock();
    f.options.interrupted = [&asked] {
        ++asked;
        return false;
    };
    // QuickJS asks every 10,000 steps.
    f.write("a.js", "dwso.on('beforeRequest', e => { for (let i = 0; i < 1100000; i++) {} e.url = 'done'; });");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    f.scripts().run(event, {});

    CHECK(event.url == "done");
    CHECK(asked >= 100);
}

TEST_CASE("An interrupted handler ends, and no later one runs") {
    ScriptFixture f;
    bool armed = false;
    int asked = 0;
    f.options.interrupted = [&] { return armed && ++asked >= 5; };
    f.write("a.js", R"js(
        dwso.on('beforeRequest', e => { e.url += 'looped'; for (;;) {} });
        dwso.on('beforeRequest', e => { e.url += 'later'; });
    )js");
    REQUIRE(f.load());
    armed = true;
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.url == "u");
    CHECK(report.ran == 0);
    CHECK(report.errors == Lines{"a.js: the script was interrupted"});
}

TEST_CASE("What a script has kept in a global is gone after a reload") {
    ScriptFixture f;
    f.write("a.js",
            "dwso.on('beforeRequest', e => { globalThis.count = (globalThis.count || 0) + 1; e.url = String(count); });");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();
    f.scripts().run(event, {});
    f.scripts().run(event, {});
    REQUIRE(event.url == "2");

    REQUIRE(f.load());
    f.scripts().run(event, {});

    CHECK(event.url == "1");
}

TEST_CASE("Handlers under two names of one event run in the order of their calls") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('completed', e => { e.newFilename = '1'; });
        dwso.on('onCompleted', e => { e.newFilename += '2'; });
        dwso.on('completed', e => { e.newFilename += '3'; });
    )js");
    REQUIRE(f.load());
    CompletedEvent event{.url = "u"};

    f.scripts().run(event, {});

    CHECK(event.new_filename == "123");
}

TEST_CASE("What a script logs while it loads is written after the load, under its own name") {
    ScriptFixture f;
    f.write("a.js", "dwso.log('one');");
    f.write("b.js", "console.log('two'); Promise.resolve().then(() => console.log('three'));");

    REQUIRE(f.load());

    CHECK(f.said() == Lines{"a.js: one", "b.js: two", "b.js: three"});
}

TEST_CASE("A filter that is no string is reported, and the handler runs for every URL") {
    ScriptFixture f;
    f.write("a.js", R"js(dwso.on('beforeRequest', e => { e.url += 'a'; }, /twimg/);)js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    f.scripts().run(event, {});

    CHECK(event.url == "ua");
    CHECK(f.logged(LogLevel::Warn,
                   "a.js: the filter of a handler for beforeRequest is not a string and is ignored; it runs for every "
                   "URL"));
}

TEST_CASE("The rejection of an async handler is reported, and its changes before the await are kept") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('beforeRequest', async e => { e.url = 'before'; await null; throw new Error('late'); });
    )js");
    REQUIRE(f.load());
    BeforeRequestEvent event = request();

    const HandlerReport report = f.scripts().run(event, {});

    CHECK(event.url == "before");
    CHECK(report.ran == 1);
    REQUIRE(report.errors.size() == 1);
    CHECK(report.errors[0].starts_with("a.js: Error: late"));
}

TEST_CASE("A change of an event that cannot be changed is seen by nobody") {
    ScriptFixture f;
    f.write("a.js", R"js(
        dwso.on('headersReceived', e => { e.status = 999; });
        dwso.on('headersReceived', e => { dwso.log(e.status); });
    )js");
    REQUIRE(f.load());
    HeadersReceivedEvent event{.url = "u", .status = 200};

    f.scripts().run(event, {});

    CHECK(event.status == 200);
    CHECK(f.said() == Lines{"a.js: 200"});
}

TEST_CASE("loadOnly loads the named file alone") {
    ScriptFixture f;
    f.write("a.js", "dwso.on('beforeRequest', e => { e.url += 'a'; });");
    f.write("b.js", "dwso.on('beforeRequest', e => { e.url += 'b'; });");
    BeforeRequestEvent event = request();

    REQUIRE(f.scripts().loadOnly("b.js"));
    f.scripts().run(event, {});

    CHECK(event.url == "ub");
}

TEST_CASE("loadOnly gives the reason why its file failed to load") {
    ScriptFixture f;
    f.write("a.js", "dwso.on('noSuchEvent', () => {});");

    const auto loaded = f.scripts().loadOnly("a.js");

    REQUIRE_FALSE(loaded);
    CHECK(loaded.error().message == "Invalid event name: noSuchEvent");
}

}  // namespace
}  // namespace dwso
