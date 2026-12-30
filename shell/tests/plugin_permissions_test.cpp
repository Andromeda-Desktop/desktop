#include "protocols/toml.h"
#include "scripting/plugin_permissions.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <thread>

using scripting::PluginPermissions;

TEST_MAIN(plugin_permissions) {
  const auto dir = std::filesystem::temp_directory_path() / "plugin_permissions_test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "allowed" / "sub");
  std::filesystem::create_directories(dir / "secret");
  std::filesystem::create_symlink(dir / "secret", dir / "allowed" / "escape");
  const std::vector<std::filesystem::path> roots{dir / "allowed"};

  TEST_CHECK(scripting::pathWithin(dir / "allowed" / "sub" / "new.txt", roots));
  TEST_CHECK(scripting::pathWithin(dir / "allowed", roots));
  TEST_CHECK(!scripting::pathWithin(dir / "allowed" / ".." / "secret" / "key", roots));
  TEST_CHECK(!scripting::pathWithin(dir / "allowed" / "escape" / "key", roots));
  TEST_CHECK(!scripting::pathWithin(dir / "allowedx" / "file", roots));
  TEST_CHECK(!scripting::pathWithin("relative/file", roots));

  const auto parsed = toml::parse(R"(
[permissions]
process = true
files_read = ["~/Pictures"]
)");
  const PluginPermissions requested = scripting::parsePluginPermissions(parsed);
  TEST_CHECK(requested.process && !requested.network && requested.filesRead.size() == 1);
  TEST_CHECK(scripting::parsePluginPermissions(toml::parse("name = \"x\"")).empty());

  PluginPermissions granted;
  TEST_CHECK(!granted.covers(requested));
  granted.process = true;
  granted.filesRead = {"~"};
  TEST_CHECK(granted.covers(requested));
  granted.filesRead = {"~/Documents"};
  TEST_CHECK(!granted.covers(requested));

  {
    // A plugin gets only what was allowed, whoever switched it on, and an update that asks for more gets no more.
    const auto file = dir / "state" / "plugin-permissions.toml";
    scripting::PluginGrants grants(file);
    TEST_CHECK(grants.firstStart());
    TEST_CHECK(!grants.allows("someone/plugin", requested));
    TEST_CHECK(grants.effective("someone/plugin", requested).empty());
    TEST_CHECK(grants.allows("someone/plugin", {})); // asks for nothing: nothing to allow
    grants.allow("someone/plugin", requested);
    grants.save();
    TEST_CHECK(grants.effective("someone/plugin", requested) == requested);
    PluginPermissions more = requested;
    more.network = true;
    TEST_CHECK(!grants.allows("someone/plugin", more));
    TEST_CHECK(grants.effective("someone/plugin", more) == requested);

    for (int i = 0; i < 200 && !std::filesystem::exists(file); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20)); // written on another thread
    }
    scripting::PluginGrants later(file);
    TEST_CHECK(!later.firstStart());
    TEST_CHECK(later.allows("someone/plugin", requested) && !later.allows("other/plugin", requested));
  }

  std::filesystem::remove_all(dir);
  return EXIT_SUCCESS;
}
