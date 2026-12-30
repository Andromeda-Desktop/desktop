#include "launcher/emoji_provider.h"

#include "tests/test_check.h"
#include "tests/test_main.h"
#include "test_deferred.h"

#include <cstdlib>
#include <print>
#include <string_view>

namespace {

  int failures = 0;

  void expectFirst(const EmojiProvider& provider, std::string_view query, std::string_view badge) {
    const auto results = provider.query(query);
    if (results.empty() || results.front().badge != badge) {
      std::println(stderr, "emoji_provider_test: '{}' gave '{}', want '{}'", query,
                   results.empty() ? "nothing" : results.front().badge, badge);
      ++failures;
    }
  }

} // namespace

TEST_MAIN(emoji_provider) {
  if (argc < 2) {
    return 2;
  }
  setenv("ANDROMEDA_ASSETS_DIR", argv[1], 1);
  EmojiProvider provider(nullptr, nullptr);
  int changes = 0;
  provider.setResultsChangedCallback([&] { ++changes; });

  // Typing goes on while the list loads; it answers the text of the moment, once.
  TEST_CHECK(!provider.isLoading());
  TEST_CHECK(provider.query("em").empty() && provider.isLoading());
  TEST_CHECK(provider.query("em dash").empty() && provider.isLoading());
  TEST_CHECK(runDeferredUntil([&] { return changes > 0; }));
  TEST_CHECK(changes == 1 && !provider.isLoading());

  expectFirst(provider, "em dash", "—");
  expectFirst(provider, "U+2014", "—");
  expectFirst(provider, "2014", "—");
  expectFirst(provider, "greek small letter omega", "ω");
  expectFirst(provider, "grinning face", "\U0001F600");

  // A close during a load drops that load; the next open's own load still answers.
  provider.reset();
  TEST_CHECK(provider.query("em dash").empty() && provider.isLoading());
  provider.reset();
  TEST_CHECK(!provider.isLoading());
  TEST_CHECK(provider.query("grinning face").empty());
  TEST_CHECK(runDeferredUntil([&] { return changes > 1; }));
  TEST_CHECK(changes == 2 && !provider.isLoading());
  expectFirst(provider, "grinning face", "\U0001F600");

  // A launcher that opens on emoji has its list at once, in the session's first open only.
  EmojiProvider opened(nullptr, nullptr);
  opened.loadBeforeFirstResults();
  TEST_CHECK(!opened.isLoading());
  expectFirst(opened, "grinning face", "\U0001F600");
  opened.reset();
  opened.loadBeforeFirstResults();
  TEST_CHECK(opened.query("grinning face").empty() && opened.isLoading());
  return failures == 0 ? 0 : 1;
}
