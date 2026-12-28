// The service host starts modules after their needs, stops them in reverse, and reloads only affected modules.

#include "app/service_host.h"
#include "config/config_types.h"
#include "tests/test_check.h"

#include <memory>
#include <string>
#include <vector>

namespace {

  class FakeModule : public ServiceModule {
  public:
    FakeModule(std::string name, std::vector<std::string_view> needs, bool ConfigChangeSet::*section,
               std::vector<std::string>& log)
        : m_name(std::move(name)), m_needs(std::move(needs)), m_section(section), m_log(log) {}

    [[nodiscard]] std::string_view name() const override { return m_name; }
    [[nodiscard]] std::vector<std::string_view> needs() const override { return m_needs; }
    [[nodiscard]] bool reads(const ConfigChangeSet& change) const override { return change.*m_section; }
    void start(const Config& /*config*/) override { m_log.push_back("start " + m_name); }
    void stop() override { m_log.push_back("stop " + m_name); }
    void reload(const Config& /*config*/) override { m_log.push_back("reload " + m_name); }

  private:
    std::string m_name;
    std::vector<std::string_view> m_needs;
    bool ConfigChangeSet::*m_section;
    std::vector<std::string>& m_log;
  };

  ConfigChangeSet only(bool ConfigChangeSet::*section) {
    ConfigChangeSet change;
    for (bool* flag : {&change.hooks, &change.brightness, &change.nightlight, &change.theme}) {
      *flag = false;
    }
    change.*section = true;
    return change;
  }

} // namespace

int main() {
  const Config config;
  std::vector<std::string> log;
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("panels", std::vector<std::string_view>{"audio", "bluetooth"},
                                          &ConfigChangeSet::hooks, log));
    host.add(std::make_unique<FakeModule>("audio", std::vector<std::string_view>{"theme"}, &ConfigChangeSet::brightness,
                                          log));
    host.add(std::make_unique<FakeModule>("bluetooth", std::vector<std::string_view>{}, &ConfigChangeSet::nightlight,
                                          log));
    host.add(std::make_unique<FakeModule>("theme", std::vector<std::string_view>{}, &ConfigChangeSet::theme, log));
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start bluetooth", "start theme", "start audio", "start panels"}));

    log.clear();
    host.add(std::make_unique<FakeModule>("mpris", std::vector<std::string_view>{"session"}, &ConfigChangeSet::hooks,
                                          log));
    host.add(std::make_unique<FakeModule>("session", std::vector<std::string_view>{"theme"}, &ConfigChangeSet::hooks,
                                          log));
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start session", "start mpris"}));

    log.clear();
    host.reload(config, only(&ConfigChangeSet::brightness));
    TEST_CHECK((log == std::vector<std::string>{"reload audio"}));

    log.clear();
    ConfigChangeSet two = only(&ConfigChangeSet::hooks);
    two.theme = true;
    host.reload(config, two);
    TEST_CHECK((log == std::vector<std::string>{"reload theme", "reload panels", "reload session", "reload mpris"}));
    log.clear();
  }
  TEST_CHECK((log == std::vector<std::string>{"stop mpris", "stop session", "stop panels", "stop audio", "stop theme",
                                              "stop bluetooth"}));

  log.clear();
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("a", std::vector<std::string_view>{"b"}, &ConfigChangeSet::hooks, log));
    host.add(std::make_unique<FakeModule>("b", std::vector<std::string_view>{"a"}, &ConfigChangeSet::hooks, log));
    host.add(std::make_unique<FakeModule>("c", std::vector<std::string_view>{}, &ConfigChangeSet::hooks, log));
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error().find("cycle") != std::string::npos);
  }
  {
    ServiceHost host;
    host.add(std::make_unique<FakeModule>("a", std::vector<std::string_view>{"gone"}, &ConfigChangeSet::hooks, log));
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error().find("gone") != std::string::npos);
  }
  TEST_CHECK(log.empty());

  {
    ServiceHost host;
    ServiceModule* late = host.addWaiting<FakeModule>("late", std::vector<std::string_view>{"theme"},
                                                      &ConfigChangeSet::hooks, log);
    host.addWaiting<FakeModule>("never", std::vector<std::string_view>{}, &ConfigChangeSet::brightness, log);
    host.add<FakeModule>("theme", std::vector<std::string_view>{}, &ConfigChangeSet::theme, log);
    TEST_CHECK(host.start(config));
    TEST_CHECK((log == std::vector<std::string>{"start theme"}));
    TEST_CHECK(!host.reads(only(&ConfigChangeSet::hooks)));
    log.clear();
    host.reload(config, only(&ConfigChangeSet::hooks));
    TEST_CHECK(log.empty());

    host.add<FakeModule>("mpris", std::vector<std::string_view>{}, &ConfigChangeSet::hooks, log);
    TEST_CHECK(host.start(config));
    TEST_CHECK(host.start(config, *late));
    TEST_CHECK((log == std::vector<std::string>{"start mpris", "start late"}));
    log.clear();
    host.reload(config, only(&ConfigChangeSet::hooks));
    TEST_CHECK((log == std::vector<std::string>{"reload mpris", "reload late"}));
    log.clear();
  }
  TEST_CHECK((log == std::vector<std::string>{"stop late", "stop mpris", "stop theme"}));

  log.clear();
  {
    ServiceHost host;
    ServiceModule* base = host.addWaiting<FakeModule>("base", std::vector<std::string_view>{},
                                                      &ConfigChangeSet::hooks, log);
    host.add<FakeModule>("user", std::vector<std::string_view>{"base"}, &ConfigChangeSet::hooks, log);
    TEST_CHECK(!host.start(config));
    TEST_CHECK(host.error() == "user needs module base, which has not started");
    TEST_CHECK(log.empty());
    TEST_CHECK(host.start(config, *base));
    TEST_CHECK((log == std::vector<std::string>{"start base", "start user"}));
  }
  return 0;
}
