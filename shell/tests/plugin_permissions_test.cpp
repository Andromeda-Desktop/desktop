#include "async_file_wait.h"
#include "protocols/toml.h"
#include "scripting/plugin_permissions.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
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

  const auto textOf = [](const std::filesystem::path& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  {
    // A damaged file is no first start: plugins ask again, and the old file is kept when a grant is saved. A bad entry
    // beside a good one keeps the good one.
    const auto file = dir / "damaged" / "plugin-permissions.toml";
    std::filesystem::create_directories(file.parent_path());
    const std::string cut = "[\"someone/plugin\".permissions]\nprocess = tru";
    std::ofstream(file) << cut;
    {
      scripting::PluginGrants grants(file);
      TEST_CHECK(!grants.firstStart() && !grants.allows("someone/plugin", requested));
      grants.allow("other/plugin", requested);
      grants.save();
      TEST_CHECK(waitWritesLanded());
    }
    TEST_CHECK(textOf(file.string() + ".broken") == cut);
    TEST_CHECK(scripting::PluginGrants(file).allows("other/plugin", requested));

    const std::string mixed = "[\"good/plugin\".permissions]\nprocess = true\n\n[\"bad/plugin\".permissions]\n"
                              "process = \"yes\"\n";
    std::ofstream(file, std::ios::trunc) << mixed;
    {
      scripting::PluginGrants grants(file);
      scripting::PluginPermissions process;
      process.process = true;
      TEST_CHECK(grants.allows("good/plugin", process) && !grants.allows("bad/plugin", process));
      grants.forget("bad/plugin");
      TEST_CHECK(waitWritesLanded());
    }
    TEST_CHECK(textOf(file.string() + ".broken-2") == mixed);
  }
  {
    // What a newer version wrote beside the grants stays through a save.
    const auto file = dir / "newer" / "plugin-permissions.toml";
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file) << "policy = \"ask\"\n[\"old/plugin\".permissions]\nprocess = true\nmicrophone = true\n"
                           "[\"old/plugin\".history]\nasked = 3\n[\"later/plugin\"]\ndenied = true\n";
    {
      scripting::PluginGrants grants(file);
      grants.allow("old/plugin", requested);
      grants.save();
      TEST_CHECK(waitWritesLanded());
    }
    const auto kept = toml::parse(textOf(file));
    TEST_CHECK(kept["policy"].value_or(std::string()) == "ask");
    TEST_CHECK(kept["old/plugin"]["permissions"]["microphone"].value_or(false));
    TEST_CHECK(kept["old/plugin"]["history"]["asked"].value_or(0) == 3);
    TEST_CHECK(kept["later/plugin"]["denied"].value_or(false));
    TEST_CHECK(!std::filesystem::exists(file.string() + ".broken"));

    const std::string later = "version = 2\n[\"old/plugin\".permissions]\nprocess = true\n";
    std::ofstream(file, std::ios::trunc) << later;
    {
      scripting::PluginGrants grants(file);
      grants.allow("other/plugin", requested);
      grants.save();
      TEST_CHECK(waitWritesLanded());
    }
    TEST_CHECK(textOf(file.string() + ".broken") == later);
    TEST_CHECK(!toml::parse(textOf(file)).contains("version"));
  }
  {
    // A file that cannot be read is no first start either, and nothing replaces it.
    const auto file = dir / "unreadable" / "plugin-permissions.toml";
    std::filesystem::create_directories(file);
    scripting::PluginGrants grants(file);
    TEST_CHECK(!grants.firstStart());
    grants.allow("someone/plugin", requested);
    grants.save();
    TEST_CHECK(waitWritesLanded());
    TEST_CHECK(std::filesystem::is_directory(file) && std::filesystem::is_empty(file));
    TEST_CHECK(!std::filesystem::exists(file.string() + ".broken"));
  }

  std::filesystem::remove_all(dir);
  return EXIT_SUCCESS;
}
