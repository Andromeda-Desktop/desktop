// The service host starts modules after their needs, stops them in reverse, and reloads only affected modules.

#include "app/service_host.h"
#include "auth/sign_in_settings.h"
#include "bar/panel_anchor_settings.h"
#include "config/config_types.h"
#include "config/locale_settings.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <initializer_list>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {

  // A setting a fake module reads; any string of [shell] serves.
  struct Setting {
    const std::string& (*read)(const Config& config);
    std::string& (*write)(Config& config);
  };

  template <typename Settings, std::string Settings::* Member>
  constexpr Setting kSettingOf{
      .read = [](const Config& config) -> const std::string& { return config.shell.features.get<Settings>().*Member; },
      .write = [](Config& config) -> std::string& { return config.shell.features.get<Settings>().*Member; },
  };

  constexpr Setting kFirst = kSettingOf<LocaleSettings, &LocaleSettings::lang>;
  constexpr Setting kSecond = kSettingOf<LocaleSettings, &LocaleSettings::timeFormat>;
  constexpr Setting kThird = kSettingOf<LocaleSettings, &LocaleSettings::dateFormat>;
  constexpr Setting kFourth = kSettingOf<SignInSettings, &SignInSettings::avatarPath>;
  constexpr Setting kUnchanged = kSettingOf<PanelAnchorSettings, &PanelAnchorSettings::bar>;

  class FakeModule : public ServiceModule {
  public:
    FakeModule(std::string name, std::vector<std::string_view> needs, Setting setting, std::vector<std::string>& log)
        : m_name(std::move(name)), m_needs(std::move(needs)), m_setting(setting), m_log(log) {}

    [[nodiscard]] std::string_view name() const override { return m_name; }
    [[nodiscard]] std::vector<std::string_view> needs() const override { return m_needs; }
    [[nodiscard]] bool reads(const ConfigChangeSet& change) const override {
      return change.changed([this](const Config& config) { return std::tie(m_setting.read(config)); });
    }
    void start(const Config& /*config*/) override { m_log.push_back("start " + m_name); }
    void stop() override { m_log.push_back("stop " + m_name); }
    void reload(const Config& /*config*/) override { m_log.push_back("reload " + m_name); }

  private:
    std::string m_name;
    std::vector<std::string_view> m_needs;
    Setting m_setting;
    std::vector<std::string>& m_log;
  };

  // A reload after which only `settings` differ from before.
  ConfigChangeSet only(const Config& after, std::initializer_list<Setting> settings) {
    auto before = std::make_shared<Config>(after);
    for (const Setting& setting : settings) {
      setting.write(*before) = "before";
    }
    ConfigChangeSet change;
    change.before = std::move(before);
    change.after = &after;
    return change;
  }

} // namespace

TEST_MAIN(service_host) {
  const Config config;
  std::vector<std::string> log;
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("panels", std::vector<std::string_view>{"audio", "bluetooth"}, kFirst, log));
    host.add(std::make_unique<FakeModule>("audio", std::vector<std::string_view>{"theme"}, kSecond, log));
    host.add(std::make_unique<FakeModule>("bluetooth", std::vector<std::string_view>{}, kThird, log));
    host.add(std::make_unique<FakeModule>("theme", std::vector<std::string_view>{}, kFourth, log));
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start bluetooth", "start theme", "start audio", "start panels"}));

    log.clear();
    host.add(std::make_unique<FakeModule>("mpris", std::vector<std::string_view>{"session"}, kFirst, log));
    host.add(std::make_unique<FakeModule>("session", std::vector<std::string_view>{"theme"}, kFirst, log));
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start session", "start mpris"}));

    log.clear();
    host.reload(config, only(config, {kSecond}));
    TEST_CHECK((log == std::vector<std::string>{"reload audio"}));

    log.clear();
    host.reload(config, only(config, {kFirst, kFourth}));
    TEST_CHECK((log == std::vector<std::string>{"reload theme", "reload panels", "reload session", "reload mpris"}));
    log.clear();
  }
  TEST_CHECK((log == std::vector<std::string>{"stop mpris", "stop session", "stop panels", "stop audio", "stop theme",
                                              "stop bluetooth"}));

  log.clear();
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("a", std::vector<std::string_view>{"b"}, kFirst, log));
    host.add(std::make_unique<FakeModule>("b", std::vector<std::string_view>{"a"}, kFirst, log));
    host.add(std::make_unique<FakeModule>("c", std::vector<std::string_view>{}, kFirst, log));
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error().find("cycle") != std::string::npos);
  }
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("a", std::vector<std::string_view>{"gone"}, kFirst, log));
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error().find("gone") != std::string::npos);
  }
  TEST_CHECK(log.empty());

  {
    ServiceHost host;
    ServiceModule* late = host.addWaiting<FakeModule>("late", std::vector<std::string_view>{"theme"}, kFirst, log);
    host.addWaiting<FakeModule>("never", std::vector<std::string_view>{}, kUnchanged, log);
    host.add<FakeModule>("theme", std::vector<std::string_view>{}, kFourth, log);
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start theme"}));
    TEST_CHECK(!host.reads(only(config, {kFirst})));
    log.clear();
    host.reload(config, only(config, {kFirst}));
    TEST_CHECK(log.empty());

    host.add<FakeModule>("mpris", std::vector<std::string_view>{}, kFirst, log);
    TEST_CHECK(host.start(config));
    TEST_CHECK(host.start(config, *late));
    TEST_CHECK((log == std::vector<std::string>{"start mpris", "start late"}));
    log.clear();
    host.reload(config, only(config, {kFirst}));
    TEST_CHECK((log == std::vector<std::string>{"reload mpris", "reload late"}));
    log.clear();
  }
  TEST_CHECK((log == std::vector<std::string>{"stop late", "stop mpris", "stop theme"}));

  log.clear();
  {
    ServiceHost host;
    ServiceModule* base = host.addWaiting<FakeModule>("base", std::vector<std::string_view>{}, kFirst, log);
    host.add<FakeModule>("user", std::vector<std::string_view>{"base"}, kFirst, log);
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error() == "user needs module base, which has not started");
    TEST_CHECK(log.empty());
    TEST_CHECK(host.start(config, *base));
    TEST_CHECK((log == std::vector<std::string>{"start base", "start user"}));
  }
  return 0;
}
