#include "launcher/launcher_provider.h"
#include "launcher/search_broker.h"
#include "launcher/search_ranker.h"
#include "launcher/usage_tracker.h"
#include "async_file_wait.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "util/file_utils.h"

#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  using namespace std::chrono_literals;

  std::chrono::steady_clock::time_point g_now;

  class FakeProvider : public LauncherProvider {
  public:
    FakeProvider(std::string id, std::string prefix, double score) : m_id(std::move(id)), m_prefix(std::move(prefix)), m_score(score) {}

    std::string_view defaultPrefix() const override { return m_prefix; }
    std::string_view id() const override { return m_id; }
    std::optional<std::string> answeredQuery() const override { return answered; }
    bool answersPlace(std::string_view text) const override { return !place.empty() && text.starts_with(place); }

    std::vector<LauncherResult> query(std::string_view text) const override {
      lastText = std::string(text);
      g_now += cost;
      LauncherResult r;
      r.id = m_id + ":" + std::string(text);
      r.score = m_score;
      return {r};
    }
    std::optional<LauncherResult> resultById(const std::string& id) const override {
      return id == "kept" ? std::optional(LauncherResult{.id = id}) : std::nullopt;
    }
    bool activate(const LauncherResult& /*result*/) override { return true; }
    void prepare() const override { ++prepared; }

    mutable int prepared = 0;
    std::optional<std::string> answered;
    std::string place;
    std::chrono::steady_clock::duration cost = 0ms;
    mutable std::string lastText;

  private:
    std::string m_id;
    std::string m_prefix;
    double m_score;
  };

  std::vector<std::string> providerOrder(const SearchBroker::Outcome& outcome) {
    std::vector<std::string> order;
    for (const auto& r : outcome.results) {
      order.push_back(r.providerId);
    }
    return order;
  }

} // namespace

TEST_MAIN(search_broker) {
  // Keep the usage files out of the real state directory.
  const auto state = std::filesystem::temp_directory_path() / ("andromeda-search-broker-" + std::to_string(getpid()));
  setenv("ANDROMEDA_STATE_HOME", state.c_str(), 1);

  std::vector<std::unique_ptr<LauncherProvider>> providers;
  auto* apps = new FakeProvider("Apps", "", 1.0);
  auto* plugin = new FakeProvider("Plugin", "", 2.0);
  auto* emoji = new FakeProvider("Emoji", ":", 1.0);
  providers.emplace_back(apps);
  providers.emplace_back(plugin);
  providers.emplace_back(emoji);
  UsageTracker usage;
  SearchBroker broker(providers, usage, "/", [] { return g_now; });

  // A cached async answer to an earlier query stays shown until the fresh one lands, so the rows do not blink out on
  // each keystroke; its callback starts no new search.
  plugin->answered = "ab";
  auto outcome = broker.search({.text = "abc"});
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Plugin", "Apps"}));
  // The fresh answer is on its way: the launcher shows loading, not "no results".
  TEST_CHECK(outcome.loading);
  TEST_CHECK(!broker.acceptsAnswer(*plugin));
  plugin->answered = "abc";
  TEST_CHECK(broker.acceptsAnswer(*plugin));
  outcome = broker.search({.text = "abc"});
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Plugin", "Apps"}));
  TEST_CHECK(!outcome.loading);
  // A new query makes the earlier answer stale.
  const auto before = broker.generation();
  (void)broker.search({.text = "abcd"});
  TEST_CHECK(broker.generation() > before);
  TEST_CHECK(!broker.acceptsAnswer(*plugin));
  plugin->answered = std::nullopt;

  // On a slow computer a match stays before an offer: Enter runs the first row.
  std::vector<std::unique_ptr<LauncherProvider>> slowProviders;
  auto* commands = new FakeProvider("Commands", "", 2500.0);
  slowProviders.emplace_back(new FakeProvider("Store", "", -100.0));
  slowProviders.emplace_back(commands);
  SearchBroker slowBroker(slowProviders, usage, "/", [] { return g_now; });
  commands->cost = 10 * SearchBroker::kBudget;
  for (int i = 0; i < 2 * SearchBroker::kReportAfterMisses; ++i) {
    outcome = slowBroker.search({.text = "volume 40"});
    TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Commands", "Store"}));
  }

  // A provider that joins the global search from two letters on gets ready at the first one, unless it is turned off.
  (void)broker.search({.text = "z"});
  emoji->setCustomIncludeInGlobalSearch(true);
  (void)broker.search({.text = " "});
  TEST_CHECK(emoji->prepared == 0);
  TEST_CHECK((providerOrder(broker.search({.text = "z"})) == std::vector<std::string>{"Plugin", "Apps"}));
  TEST_CHECK(emoji->prepared == 1);
  TEST_CHECK(broker.search({.text = "zo"}).results.size() == 3 && emoji->prepared == 1);
  emoji->setCustomIncludeInGlobalSearch(std::nullopt);

  // A nickname in full leads and brings its result in; its start lifts it; a target that is gone or empty is nothing.
  const std::unordered_map<std::string, std::string> nicknames{
      {"Zoom", "Emoji:kept"}, {"gone", "Emoji:old"}, {"off", ""}, {"nobody", "Nobody:kept"}
  };
  SearchBroker::Request named{.text = " zoom ", .nicknames = &nicknames};
  outcome = broker.search(named);
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Emoji", "Plugin", "Apps"}));
  TEST_CHECK(outcome.results.front().id == "kept" && outcome.results.front().score == search_ranker::kNicknameScore);
  named.text = "zo";
  outcome = broker.search(named);
  TEST_CHECK(outcome.results.front().id == "kept" && outcome.results.front().score == search_ranker::kNicknameStartScore);
  for (const char* text : {"gone", "off", "nobody", "zooms", "oom"}) {
    named.text = text;
    TEST_CHECK(broker.search(named).results.size() == 2);
  }

  // What the user opened for a text rises for that text only: one pick over near results, a second one to the top.
  SearchBroker::Request learned{.text = "PS ", .sortByUsage = true};
  usage.recordPick("ps", "Apps", "Apps:PS ");
  outcome = broker.search(learned);
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Apps", "Plugin"}));
  TEST_CHECK(outcome.results.front().score < 1000.0);
  usage.recordPick("ps", "Apps", "Apps:PS ");
  outcome = broker.search(learned);
  TEST_CHECK(outcome.results.front().score > 4000.0 && outcome.results.front().score < 10'000.0);
  TEST_CHECK(providerOrder(broker.search({.text = "p", .sortByUsage = true})).front() == "Plugin");
  // Not without usage tracking, and gone with the usage history.
  TEST_CHECK(providerOrder(broker.search({.text = "PS ", .trackUsage = false, .sortByUsage = true})).front() == "Plugin");
  // The writer runs behind: the file can still hold the first pick alone.
  const auto written = [] {
    const auto pick = UsageTracker().pick("ps", "Apps", "Apps:PS ");
    return pick.has_value() && pick->count == 2;
  };
  for (int i = 0; i < 200 && !written(); ++i) {
    std::this_thread::sleep_for(10ms);
  }
  UsageTracker again;
  TEST_CHECK(again.pick("ps", "Apps", "Apps:PS ").has_value() && again.pick("ps", "Apps", "Apps:PS ")->count == 2);
  for (std::size_t i = 0; i < UsageTracker::kMaxPickTexts + 5; ++i) {
    again.recordPick("text " + std::to_string(i), "Apps", "a");
  }
  TEST_CHECK(again.hasPicks("text " + std::to_string(UsageTracker::kMaxPickTexts + 4)));
  // Past searches keep each text once, newest first; a forgotten result is as never used.
  for (std::size_t i = 0; i < UsageTracker::kMaxSearches + 5; ++i) {
    again.recordSearch("search " + std::to_string(i));
  }
  again.recordSearch("search 10");
  TEST_CHECK(again.searches().size() == UsageTracker::kMaxSearches && again.searches().front() == "search 10");
  TEST_CHECK(std::ranges::count(again.searches(), "search 10") == 1);
  again.record("Apps", "a");
  TEST_CHECK(!again.recent().empty() && again.getCount("Apps", "a") == 1);
  again.forget("Apps", "a");
  TEST_CHECK(again.getCount("Apps", "a") == 0 && !again.hasPicks("text 300"));
  TEST_CHECK(std::ranges::none_of(again.recent(), [](const UsageTracker::Use& use) { return use.resultId == "a"; }));
  // A file name need not be UTF-8; such a result counts, and the rest is still saved.
  again.record("Files", "/tmp/caf\xE9.txt");
  again.recordPick("cafe", "Files", "/tmp/caf\xE9.txt");
  again.recordSearch("caf\xE9");
  TEST_CHECK(again.getCount("Files", "/tmp/caf\xE9.txt") == 1);
  again.clear();
  TEST_CHECK(again.searches().empty() && again.recent().empty());

  usage.clear();
  TEST_CHECK(providerOrder(broker.search(learned)).front() == "Plugin");

  // A place one provider opens by itself goes to it alone, though it starts like the command overview.
  plugin->place = "/etc/";
  outcome = broker.search({.text = "/etc/ho"});
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Plugin"}) && plugin->lastText == "/etc/ho");
  TEST_CHECK(!outcome.providerOverview);
  TEST_CHECK(broker.search({.text = "/etc"}).providerOverview);
  plugin->place.clear();

  // A typed prefix routes to that provider only, without the prefix and its space.
  outcome = broker.search({.text = ": smile"});
  TEST_CHECK(outcome.resultProviderId == "Emoji");
  TEST_CHECK(emoji->lastText == "smile");
  TEST_CHECK((providerOrder(outcome) == std::vector<std::string>{"Emoji"}));
  // The overview prefix names no provider: the panel shows the overview.
  TEST_CHECK(broker.search({.text = "/"}).providerOverview);

  // Damaged history: the good entries stay, and the next change keeps each old file as it was.
  TEST_CHECK(waitWritesLanded());
  const auto counts = std::filesystem::path(FileUtils::stateDir()) / "usage_counts.json";
  const auto searches = std::filesystem::path(FileUtils::stateDir()) / "past_searches.json";
  const std::string mixed = R"({"Apps":{"good":3,"bad":"often"},"Files":7})";
  const std::string cut = R"(["earlier",)";
  std::ofstream(counts, std::ios::trunc) << mixed;
  std::ofstream(searches, std::ios::trunc) << cut;
  {
    UsageTracker damaged;
    TEST_CHECK(damaged.getCount("Apps", "good") == 3 && damaged.searches().empty());
    damaged.recordSearch("later");
  }
  TEST_CHECK(waitWritesLanded());
  const auto textOf = [](const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  TEST_CHECK(textOf(counts.string() + ".broken") == mixed);
  TEST_CHECK(textOf(searches.string() + ".broken") == cut);
  UsageTracker kept;
  TEST_CHECK(kept.getCount("Apps", "good") == 3 && kept.searches() == std::deque<std::string>{"later"});

  // Clear launcher history leaves no old text: not in the files, their copies or a damaged one.
  std::ofstream(searches, std::ios::trunc) << cut;
  std::ofstream(searches.string() + ".bad") << "earlier";
  UsageTracker().clear();
  TEST_CHECK(waitWritesLanded());
  for (const auto& entry : std::filesystem::directory_iterator(counts.parent_path())) {
    const std::string name = entry.path().filename().string();
    TEST_CHECK(!name.contains(".broken") && !name.contains(".bad"));
    if (entry.is_regular_file()) {
      const std::string text = textOf(entry.path());
      TEST_CHECK(!text.contains("earlier") && !text.contains("later") && !text.contains("good"));
    }
  }

  // A provider's history over the limit keeps the results used last.
  auto numbers = nlohmann::json::object();
  auto times = nlohmann::json::object();
  for (std::size_t i = 0; i <= UsageTracker::kMaxUsedPerProvider; ++i) {
    numbers["Apps"]["r" + std::to_string(i)] = 1;
    times["Apps"]["r" + std::to_string(i)] = 100 + i;
  }
  std::ofstream(counts, std::ios::trunc) << numbers.dump();
  std::ofstream(std::filesystem::path(FileUtils::stateDir()) / "usage_times.json", std::ios::trunc) << times.dump();
  UsageTracker().record("Apps", "new");
  TEST_CHECK(waitWritesLanded());
  UsageTracker trimmed;
  TEST_CHECK(trimmed.getCount("Apps", "new") == 1 && trimmed.getCount("Apps", "r2") == 1);
  TEST_CHECK(trimmed.getCount("Apps", "r0") == 0 && trimmed.getCount("Apps", "r1") == 0);
  TEST_CHECK(trimmed.recent().size() == UsageTracker::kMaxUsedPerProvider);

  removeTree(state);
  return 0;
}
