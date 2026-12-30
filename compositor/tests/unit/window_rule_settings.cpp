#include "config/window_rule_settings.h"

#include "check.h"
#include "config/generated_file.h"
#include "config/loader.h"
#include "config/managed_settings.h"
#include "config/store.h"
#include "protocols/async_file_writer.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using andromeda::appIdPattern;
using andromeda::exactAppId;
using andromeda::saveManagedWindowRule;
using andromeda::windowRuleEntries;
using andromeda::WindowRuleEntry;
using andromeda::WindowRuleSettings;
using andromeda::windowRuleToml;

namespace {
  class TempConfig {
  public:
    TempConfig()
        : m_dir(std::filesystem::temp_directory_path() / ("andromeda-window-rules-" + std::to_string(getpid()))) {
      std::filesystem::remove_all(m_dir);
      std::filesystem::create_directories(m_dir);
    }
    ~TempConfig() { std::filesystem::remove_all(m_dir); }
    TempConfig(const TempConfig&) = delete;
    TempConfig& operator=(const TempConfig&) = delete;

    [[nodiscard]] std::filesystem::path root() const { return m_dir / "config.toml"; }
    [[nodiscard]] std::filesystem::path settings() const { return m_dir / "settings.toml"; }

    static void write(const std::filesystem::path& file, const std::string& text) { std::ofstream(file) << text; }

    [[nodiscard]] std::vector<WindowRuleEntry> entries() const {
      andromeda::ConfigStore& store = andromeda::configStore();
      andromeda::configLoader().load(root().c_str());
      CHECK(store.diagnostics().empty());
      return windowRuleEntries(store.config(), root());
    }

    void save(const char* app, const WindowRuleSettings& settings) const {
      const auto rule = windowRuleToml(settings);
      CHECK(rule.rule.has_value());
      saveManagedWindowRule(this->settings(), app, *rule.rule);
      for (int i = 0; i < 200 && andromeda::pendingFileText(this->settings()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }

  private:
    std::filesystem::path m_dir;
  };
} // namespace

ANDROMEDA_TEST(anExactPatternNamesItsApp) {
  CHECK_EQ(appIdPattern("org.gnome.Maps"), std::string("^org\\.gnome\\.Maps$"));
  for (const char* id : {"firefox", "org.gnome.Maps", "a+b (c)", "back\\slash", "steam_app_42"}) {
    CHECK(exactAppId(appIdPattern(id)) == std::string(id));
  }
  // As people write them by hand.
  CHECK(exactAppId("^org[.]gnome[.]Maps$") == std::string("org.gnome.Maps"));
  CHECK(exactAppId("^org.gnome.Maps$") == std::string("org.gnome.Maps"));
  for (const char* pattern :
       {"firefox", "^firefox", "^steam_app_.*$", "^steam_app_[0-9]+$", "^(a|b)$", "^a\\d$", "^$", "^a\\$"}) {
    CHECK(!exactAppId(pattern).has_value());
  }
}

ANDROMEDA_TEST(settingsAreCheckedByNameTypeAndRange) {
  const auto rejects = [](const WindowRuleSettings& settings) { return !windowRuleToml(settings).rule.has_value(); };
  CHECK(rejects({{"workspace", int64_t{0}}}));
  CHECK(rejects({{"workspace", int64_t{65}}}));
  CHECK(rejects({{"workspace", std::string()}}));
  CHECK(rejects({{"floating", std::string("yes")}}));
  CHECK(rejects({{"width", int64_t{0}}}));
  CHECK(rejects({{"opacity", 1.5}}));
  CHECK(rejects({{"x", int64_t{10}}}));
  CHECK(rejects({{"x", int64_t{10}}, {"y", int64_t{10}}, {"anchor", std::string("middle")}}));
  CHECK(rejects({{"qos", std::string("normal")}}));
  CHECK_EQ(windowRuleToml({{"width", int64_t{0}}}).error, std::string("width needs pixels from 1 to 100000"));
  const auto nothing = windowRuleToml({});
  CHECK(nothing.rule.has_value() && nothing.rule->empty());
}

ANDROMEDA_TEST(anAppsRuleComesBackAsItWasSet) {
  const TempConfig files;
  const WindowRuleSettings chat{{"workspace", int64_t{3}}, {"output", std::string("DP-1")},
                                {"floating", true},        {"pinned", true},
                                {"width", int64_t{380}},   {"height", int64_t{560}},
                                {"x", int64_t{20}},        {"y", int64_t{-4}},
                                {"opacity", 0.9},          {"anchor", std::string("top_right")}};
  const WindowRuleSettings notes{
      {"workspace", std::string("Notes")}, {"maximize", true}, {"fullscreen", false}, {"game", true},
      {"tearing", false},                  {"show_fps", true}
  };
  files.save("org.example.Chat", chat);
  files.save("Notes (beta)", notes);
  std::vector<WindowRuleEntry> entries = files.entries();
  CHECK_EQ(entries.size(), 2U);
  CHECK(entries[0].apps == std::vector<std::string>{"org.example.Chat"});
  CHECK(entries[0].settings == chat);
  CHECK(entries[1].apps == std::vector<std::string>{"Notes (beta)"});
  CHECK(entries[1].settings == notes);
  for (const WindowRuleEntry& entry : entries) {
    CHECK(entry.file.empty() && entry.pattern.empty() && !entry.conditional && !entry.more);
  }

  // A new choice replaces the app's rule, and nothing left to say removes it.
  files.save("org.example.Chat", {{"floating", false}});
  entries = files.entries();
  CHECK_EQ(entries.size(), 2U);
  CHECK((entries[1].settings == WindowRuleSettings{{"floating", false}}));
  files.save("org.example.Chat", {});
  files.save("Notes (beta)", {});
  CHECK(files.entries().empty());
  CHECK(!andromeda::readGeneratedFile(files.settings()).contains("window_rule"));
}

ANDROMEDA_TEST(rulesByHandAreListedAndStay) {
  const TempConfig files;
  const std::string byHand = "[[window_rule]]\n"
                             "match.app_id = \"^org[.]example[.]Chat$\"\n"
                             "default_floating = true\n"
                             "\n"
                             "[[window_rule]]\n"
                             "match.app_id = [\"^mpv$\", \"^celluloid$\"]\n"
                             "match.is_dialog = false\n"
                             "opacity = 1.0\n"
                             "shadow = false\n"
                             "\n"
                             "[[window_rule]]\n"
                             "match.app_id = \"^steam_app_.*$\"\n"
                             "default_fullscreen = true\n";
  TempConfig::write(files.root(), byHand);
  files.save("org.example.Chat", {{"workspace", int64_t{2}}});
  const std::vector<WindowRuleEntry> entries = files.entries();
  CHECK_EQ(entries.size(), 4U);
  CHECK(entries[0].apps == std::vector<std::string>{"org.example.Chat"});
  CHECK((entries[0].settings == WindowRuleSettings{{"floating", true}}));
  CHECK_EQ(entries[0].file, files.root().string());
  CHECK_EQ(entries[0].line, 1);
  CHECK(entries[1].apps == (std::vector<std::string>{"mpv", "celluloid"}));
  CHECK(entries[1].conditional && entries[1].more);
  CHECK_EQ(entries[1].line, 5);
  CHECK(entries[2].apps.empty());
  CHECK_EQ(entries[2].pattern, std::string("^steam_app_.*$"));
  // The app's rule from Settings comes last, so it wins.
  CHECK((entries[3].file.empty() && entries[3].settings == WindowRuleSettings{{"workspace", int64_t{2}}}));

  files.save("org.example.Chat", {});
  CHECK_EQ(files.entries().size(), 3U);
  CHECK_EQ(andromeda::readGeneratedFile(files.root()), byHand);
}

ANDROMEDA_TEST(theCpuRulesOfAnAppStayApart) {
  const TempConfig files;
  andromeda::saveManagedAppQos(files.settings(), "org.example.Chat", "never_throttle");
  files.save("org.example.Chat", {{"floating", true}});
  std::vector<WindowRuleEntry> entries = files.entries();
  CHECK_EQ(entries.size(), 1U);
  CHECK((entries[0].settings == WindowRuleSettings{{"floating", true}}));
  files.save("org.example.Chat", {});
  CHECK(files.entries().empty());
  CHECK_EQ(andromeda::documentAppQos(andromeda::readGeneratedFile(files.settings())).size(), 1U);
}

// Something written into the settings file by hand that Settings cannot say is listed, not taken over.
ANDROMEDA_TEST(aRuleBeyondSettingsIsNotReplaced) {
  const TempConfig files;
  TempConfig::write(
      files.settings(),
      "[[window_rule]]\nmatch.app_id = \"^org\\\\.example\\\\.Chat$\"\ndefault_floating = true\nshadow = false\n"
  );
  files.save("org.example.Chat", {{"pinned", true}});
  const std::vector<WindowRuleEntry> entries = files.entries();
  CHECK_EQ(entries.size(), 2U);
  CHECK(entries[0].more && entries[0].file == files.settings().string());
  CHECK(entries[1].file.empty());
}

int main() { return RUN_TESTS(); }
