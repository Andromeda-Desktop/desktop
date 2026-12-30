#include "config/config_service.h"
#include "i18n/i18n_service.h"
#include "net/http_client.h"
#include "system/location_service.h"
#include "tests/async_file_wait.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  int g_failures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "location_service_test: FAIL: {}", message);
      ++g_failures;
    }
  }

  void writeConfig(const std::filesystem::path& path, std::string_view locationConfig) {
    std::ofstream file(path);
    file << "[location]\n" << locationConfig;
  }

} // namespace

TEST_MAIN(location_service) {
  const auto root =
      std::filesystem::temp_directory_path() / ("noctalia-location-service-test-" + std::to_string(::getpid()));
  const auto configHome = root / "config";
  const auto stateHome = root / "state";
  const auto cacheHome = root / "cache";
  const auto configDir = configHome / "andromeda" / "shell";
  const auto configPath = configDir / "config.toml";

  removeTree(root);
  std::filesystem::create_directories(configDir);
  std::filesystem::create_directories(stateHome);
  std::filesystem::create_directories(cacheHome);
  ::setenv("ANDROMEDA_CONFIG_HOME", configHome.c_str(), 1);
  ::setenv("ANDROMEDA_STATE_HOME", stateHome.c_str(), 1);
  ::setenv("XDG_CACHE_HOME", cacheHome.c_str(), 1);

  writeConfig(configPath, "auto_locate = false\naddress = \"\"\n");
  i18n::Service::instance().init("en");

  {
    ConfigService config;
    HttpClient http;
    http.setOfflineMode(true);
    LocationService location(config, http);
    location.initialize();

    expect(!location.resolvedLocation().has_value(), "no location source should provide no location");
    expect(!location.resolving(), "no location source should not start resolution");

    int changes = 0;
    location.addChangeCallback([&changes]() { ++changes; });

    writeConfig(configPath, "auto_locate = true\naddress = \"\"\n");
    config.forceReload();
    expect(changes == 1, "enabling automatic location should publish a location change");
    expect(location.resolving(), "automatic location should be resolving");
    expect(!location.resolvedLocation().has_value(), "an unresolved location should not be published");

    writeConfig(configPath, "auto_locate = false\naddress = \"\"\n");
    config.forceReload();
    expect(changes == 2, "disabling automatic location should publish a location change");
    expect(!location.resolving(), "disabling automatic location should stop resolving");
  }

  removeTree(root);
  return g_failures == 0 ? 0 : 1;
}
