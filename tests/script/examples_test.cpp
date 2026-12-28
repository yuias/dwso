// The example scripts in examples/scripts, and those in the documentation of scripts.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "script/engine.h"
#include "script/engine_fixture.h"
#include "script/events.h"

namespace dwso {
namespace {

using testing::ScriptFixture;
using Lines = std::vector<std::string>;

// Loads this one example.
void loadExample(ScriptFixture& f, const std::string& name) {
    f.options.directory = std::filesystem::path(DWSO_EXAMPLES_DIR) / "scripts";
    REQUIRE(f.scripts().loadOnly(name));
}

TEST_CASE("The four examples load together") {
    ScriptFixture f;
    f.options.directory = std::filesystem::path(DWSO_EXAMPLES_DIR) / "scripts";

    REQUIRE(f.load());

    for (const char* name : {"error_notifier.js", "filename_cleanup.js", "pixiv.js", "progress_logger.js"}) {
        CHECK(f.logged(LogLevel::Info, std::string("Loaded script: ") + name));
    }
}

TEST_CASE("pixiv.js sets the Referer and no User-Agent for a page of www.pixiv.net") {
    ScriptFixture f;
    loadExample(f, "pixiv.js");
    BeforeRequestEvent event{.url = "https://www.pixiv.net/artworks/123456"};

    f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"Referer", "https://www.pixiv.net/"}});
    CHECK_FALSE(event.user_agent);
}

TEST_CASE("pixiv.js sets the Referer and no User-Agent for an image of i.pximg.net") {
    ScriptFixture f;
    loadExample(f, "pixiv.js");
    BeforeRequestEvent event{.url = "https://i.pximg.net/img-original/img/2026/01/01/00/00/00/123456_p0.jpg"};

    f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"Referer", "https://www.pixiv.net/"}});
    CHECK_FALSE(event.user_agent);
}

TEST_CASE("pixiv.js leaves a URL alone that has the name elsewhere than as the domain of its host") {
    ScriptFixture f;
    loadExample(f, "pixiv.js");

    for (const char* url : {"https://notpixiv.net/a.jpg", "https://example.com/?from=https://i.pximg.net/a.jpg",
                            "https://www.pixiv.net@example.com/a.jpg"}) {
        INFO(url);
        BeforeRequestEvent event{.url = url};
        f.scripts().run(event, {});
        CHECK(event.headers.empty());
    }
}

TEST_CASE("filename_cleanup.js decodes a name, joins its spaces and removes the parentheses at its end") {
    ScriptFixture f;
    loadExample(f, "filename_cleanup.js");
    CompletedEvent event{.url = "u", .filename = "My%20File%20%20(1).zip"};

    f.scripts().run(event, {});

    CHECK(event.new_filename == "My File.zip");
}

TEST_CASE("progress_logger.js logs one line for each milestone that is passed") {
    ScriptFixture f;
    loadExample(f, "progress_logger.js");

    for (const double percentage : {30.0, 40.0, 60.0}) {
        ProgressEvent event{.url = "u", .filename = "f", .speed = 1024.0 * 1024.0, .percentage = percentage};
        f.scripts().run(event, {});
    }

    CHECK(f.said() == Lines{"progress_logger.js: Progress: 25% - 1.00 MB/s - u",
                            "progress_logger.js: Progress: 50% - 1.00 MB/s - u"});
}

TEST_CASE("error_notifier.js logs the URL, the error and the number of failures") {
    ScriptFixture f;
    loadExample(f, "error_notifier.js");
    ErrorEvent event{.url = "u", .error = "HTTP 503", .retry_count = 4};

    f.scripts().run(event, {});

    CHECK(f.said() == Lines{"error_notifier.js: Download failed: u", "error_notifier.js: Error: HTTP 503",
                            "error_notifier.js: Retry count: 4"});
}

// The code of docs/Script.md: all of its blocks as the file has them, and one case for what each of them does.

// The `javascript` blocks that register a handler.
std::vector<std::string> documentedScripts() {
    std::ifstream file(std::filesystem::path(DWSO_DOCS_DIR) / "Script.md");
    std::vector<std::string> blocks;
    std::string block;
    bool inside = false;
    for (std::string line; std::getline(file, line);) {
        if (!inside) {
            inside = line == "```javascript";
            block.clear();
        } else if (line != "```") {
            block += line + '\n';
        } else {
            inside = false;
            if (block.contains("dwso.on(")) blocks.push_back(block);
        }
    }
    return blocks;
}

TEST_CASE("Every block of the documentation that registers a handler loads") {
    const std::vector<std::string> blocks = documentedScripts();
    REQUIRE_FALSE(blocks.empty());

    for (const std::string& block : blocks) {
        INFO(block);
        // Alone, because all files of a directory share one global scope.
        ScriptFixture f;
        f.write("a.js", block);
        CHECK(f.load());
    }
}

TEST_CASE("The script of the quick start of the documentation adds a Referer for twimg.com") {
    ScriptFixture f;
    f.write("a.js", R"js(
dwso.on('beforeRequest', function (e) {
    e.headers['Referer'] = 'https://twitter.com/';
    dwso.log('Added Referer for ' + e.url);
    return true;
}, 'twimg.com');
)js");
    REQUIRE(f.load());
    BeforeRequestEvent event{.url = "https://pbs.twimg.com/media/a.jpg"};

    f.scripts().run(event, {});

    CHECK(event.headers == std::map<std::string, std::string>{{"Referer", "https://twitter.com/"}});
    CHECK(f.said() == Lines{"a.js: Added Referer for https://pbs.twimg.com/media/a.jpg"});
}

// The script of the beforeRequest example.
constexpr const char* kTokenExample = R"js(
dwso.on('beforeRequest', function (e) {
    e.url = e.url.replace('old-domain.com', 'new-domain.com');
    e.headers['Authorization'] = 'Bearer YOUR_TOKEN';
    return true;
}, String.raw`(?i)^https://old-domain\.com(:\d+)?/`);
)js";

TEST_CASE("The beforeRequest example of the documentation changes the domain and adds a token") {
    ScriptFixture f;
    f.write("a.js", kTokenExample);
    REQUIRE(f.load());
    BeforeRequestEvent event{.url = "https://old-domain.com/f.zip"};

    f.scripts().run(event, {});

    CHECK(event.url == "https://new-domain.com/f.zip");
    CHECK(event.headers == std::map<std::string, std::string>{{"Authorization", "Bearer YOUR_TOKEN"}});
}

TEST_CASE("The beforeRequest example of the documentation gives no token to a URL that only names its host elsewhere") {
    ScriptFixture f;
    f.write("a.js", kTokenExample);
    REQUIRE(f.load());
    BeforeRequestEvent event{.url = "https://other.example/?https://old-domain.com/f.zip"};

    f.scripts().run(event, {});

    CHECK(event.url == "https://other.example/?https://old-domain.com/f.zip");
    CHECK(event.headers.empty());
}

TEST_CASE("The headersReceived example of the documentation logs the status and the type") {
    ScriptFixture f;
    f.write("a.js", R"js(
dwso.on('headersReceived', function (e) {
    dwso.log(e.url + ': ' + e.status + ' ' + e.contentType);
});
)js");
    REQUIRE(f.load());
    HeadersReceivedEvent event{.url = "u", .status = 200, .content_type = "application/zip"};

    f.scripts().run(event, {});

    CHECK(f.said() == Lines{"a.js: u: 200 application/zip"});
}

// The script of the authRequired example.
constexpr const char* kLoginExample = R"js(
dwso.on('authRequired', function (e) {
    e.username = 'user';
    e.password = 'secret';
    return true;
}, String.raw`(?i)^https://files\.example\.com(:\d+)?/`);
)js";

TEST_CASE("The authRequired example of the documentation gives a name and a password") {
    ScriptFixture f;
    f.write("a.js", kLoginExample);
    REQUIRE(f.load());
    AuthRequiredEvent event{.url = "https://files.example.com/a.zip"};

    f.scripts().run(event, {});

    CHECK(event.username == "user");
    CHECK(event.password == "secret");
}

TEST_CASE("The authRequired example of the documentation gives no login to a URL that only names its host elsewhere") {
    ScriptFixture f;
    f.write("a.js", kLoginExample);
    REQUIRE(f.load());
    AuthRequiredEvent event{.url = "https://other.example/?https://files.example.com/a.zip"};

    f.scripts().run(event, {});

    CHECK_FALSE(event.username);
    CHECK_FALSE(event.password);
}

TEST_CASE("The completed example of the documentation moves an image to images") {
    ScriptFixture f;
    f.write("a.js", R"js(
dwso.on('completed', function (e) {
    if (/\.(jpg|png|gif)$/i.test(e.filename)) {
        e.moveToPath = 'images';                          // <savePath>/images
    } else if (/\.pdf$/i.test(e.filename)) {
        e.moveToPath = '\\\\server\\share\\documents';    // absolute (network) path
    }
    return true;
});
)js");
    REQUIRE(f.load());
    CompletedEvent event{.url = "u", .filename = "Photo.JPG"};

    f.scripts().run(event, {});

    CHECK(event.move_to_path == "images");
}

TEST_CASE("The error example of the documentation logs the URL and the error") {
    ScriptFixture f;
    f.write("a.js", R"js(
dwso.on('error', function (e) {
    dwso.log('Failed: ' + e.url + ' (' + e.error + ')');
});
)js");
    REQUIRE(f.load());
    ErrorEvent event{.url = "u", .error = "HTTP 503"};

    f.scripts().run(event, {});

    CHECK(f.said() == Lines{"a.js: Failed: u (HTTP 503)"});
}

TEST_CASE("The progress example of the documentation logs the percentage") {
    ScriptFixture f;
    f.write("a.js", R"js(
dwso.on('progress', function (e) {
    if (e.percentage !== null) {
        dwso.log(e.filename + ': ' + e.percentage.toFixed(0) + '%');
    }
});
)js");
    REQUIRE(f.load());
    ProgressEvent event{.url = "u", .filename = "f.zip", .percentage = 42.4};

    f.scripts().run(event, {});

    CHECK(f.said() == Lines{"a.js: f.zip: 42%"});
}

TEST_CASE("The user agent example of the documentation, with a const at its top level, is reloaded and works") {
    ScriptFixture f;
    f.write("a.js", R"js(
const agents = {
    'example.com': 'MyCustomBot/1.0',
    'test.org': 'TestClient/2.0'
};

dwso.on('beforeRequest', function (e) {
    for (const domain in agents) {
        if (e.url.includes(domain)) {
            e.userAgent = agents[domain];
            break;
        }
    }
    return true;
});
)js");
    REQUIRE(f.load());

    REQUIRE(f.load());
    BeforeRequestEvent event{.url = "https://test.org/f.zip"};
    f.scripts().run(event, {});

    CHECK(event.user_agent == "TestClient/2.0");
}

}  // namespace
}  // namespace dwso
