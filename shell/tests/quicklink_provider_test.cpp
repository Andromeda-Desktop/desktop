// Quicklinks and typed addresses as launcher results, over a real config: which rows a text gets, what each opens, and
// removing a built-in name.
#include "async_file_wait.h"
#include "config/config_service.h"
#include "i18n/i18n_service.h"
#include "launcher/quicklink_provider.h"
#include "tests/async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <unistd.h>

TEST_MAIN(quicklink_provider) {
  i18n::Service::instance().init("en");
  const auto dir = std::filesystem::temp_directory_path() / std::format("quicklinks-{}", getpid());
  std::filesystem::create_directories(dir / "config");
  setenv("XDG_CONFIG_HOME", (dir / "config").c_str(), 1);
  setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);
  setenv("XDG_CACHE_HOME", (dir / "cache").c_str(), 1);
  {
    ConfigService config;
    QuicklinkProvider links(&config, {});
    TEST_CHECK(config.setOverride({"shell", "launcher", "quicklinks", "docs"}, std::string("https://docs.example.com/team")));
    TEST_CHECK(config.setOverride({"shell", "launcher", "quicklinks", "bad"}, std::string("file:///etc/passwd")));
    TEST_CHECK(config.setOverride({"shell", "launcher", "quicklinks", "mdn"},
                                  std::string("https://developer.mozilla.org/search?q={query}&again={query}")));

    // A name with its value searches the site, with the value encoded in every place.
    auto rows = links.query("GH andromeda dock & co");
    TEST_CHECK(rows.size() == 1 && rows.front().title == "Search github.com for “andromeda dock & co”");
    TEST_CHECK(links.url(rows.front().id) == "https://github.com/search?q=andromeda%20dock%20%26%20co");
    TEST_CHECK(links.url(links.query("mdn a b").front().id) == "https://developer.mozilla.org/search?q=a%20b&again=a%20b");
    // No value yet: the site itself.
    rows = links.query("gh ");
    TEST_CHECK(rows.size() == 1 && rows.front().title == "Open github.com" && links.url(rows.front().id) == "https://github.com/");
    // The name alone asks for the value; the launcher gets the name and a space.
    std::string asked;
    links.setQueryRequestedCallback([&asked](const std::string& text) { asked = text; });
    rows = links.query("gh");
    TEST_CHECK(rows.front().title == "Search github.com" && rows.front().subtitle == "gh");
    TEST_CHECK(!links.activate(rows.front()) && asked == "gh " && !links.resultById(rows.front().id).has_value());
    TEST_CHECK(links.splitValue("gh x") == std::pair(std::string("gh"), std::string("x")) && links.site("gh") == "github.com");
    // One without a value opens as it is, and what follows it is an ordinary search.
    rows = links.query("docs");
    TEST_CHECK(rows.front().title == "Open docs.example.com/team" && links.url(rows.front().id) == "https://docs.example.com/team");
    TEST_CHECK(links.query("docs x").empty() && !links.splitValue("docs x").has_value());
    // By the start of a name or a part of the site, under what the text names in full.
    TEST_CHECK(std::ranges::contains(links.query("github"), "ask:gh", &LauncherResult::id));
    TEST_CHECK(links.query("github").front().score < 2000.0 && links.query("gh").front().score > 10'000.0);
    TEST_CHECK(links.query("bad").empty() && links.query("firefox").empty());

    // Addresses.
    rows = links.query("example.com/a");
    TEST_CHECK(rows.size() == 1 && rows.front().title == "Open example.com/a");
    TEST_CHECK(links.url(rows.front().id) == "https://example.com/a" && links.resultById(rows.front().id).has_value());
    TEST_CHECK(links.url("url:file:///etc/passwd").empty() && links.url("url:javascript:x").empty());

    // The list, and a built-in name taken off it.
    const std::size_t all = links.queryPrefixed("").size();
    TEST_CHECK(all == 6); // aw, gh, wiki, yt, docs, mdn
    TEST_CHECK(links.runAction(links.query("gh").front(), "remove") == LauncherActionOutcome::Refresh);
    TEST_CHECK(links.query("gh x").empty() && links.queryPrefixed("").size() == all - 1);
    TEST_CHECK(links.runAction(links.query("docs").front(), "remove") == LauncherActionOutcome::Refresh);
    TEST_CHECK(links.query("docs").empty() && !config.hasOverride({"shell", "launcher", "quicklinks", "docs"}));
  }
  removeTree(dir);
  return 0;
}
