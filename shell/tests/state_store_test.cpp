#include "config/atomic_file.h"
#include "async_file_wait.h"
#include "config/state_store.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <print>
#include <string>
#include <string_view>
#include <vector>

namespace {
  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "state_store_test: {}", message);
    }
    return condition;
  }

  std::filesystem::path uniqueTestDir() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() / ("noctalia-state-store-test-" + std::to_string(now));
  }

  constexpr std::filesystem::perms fileModeMask() {
    using P = std::filesystem::perms;
    return P::owner_read
        | P::owner_write
        | P::owner_exec
        | P::group_read
        | P::group_write
        | P::group_exec
        | P::others_read
        | P::others_write
        | P::others_exec;
  }

  constexpr std::filesystem::perms ownerOnlyMode() {
    return std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
  }

  std::filesystem::perms fileMode(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::status(path, ec).permissions() & fileModeMask();
  }

  std::string readText(const std::filesystem::path& path) {
    (void)waitFileWritten(path);
    std::ifstream in(path, std::ios::binary);
    std::string out;
    char buffer[256]{};
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
      out.append(buffer, static_cast<std::size_t>(in.gcount()));
    }
    return out;
  }

  bool boolStateRoundTrips() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    std::filesystem::remove_all(dir);

    StateStore store(path);
    store.load();

    bool ok = true;
    ok = expect(!store.boolValue("wallpaper_panel", "flatten").has_value(), "missing bool should be empty") && ok;
    ok = expect(store.setBool("wallpaper_panel", "flatten", true), "failed to write bool") && ok;

    const std::string content = readText(path);
    ok = expect(content.contains("[wallpaper_panel]"), "owner table was not written") && ok;
    ok = expect(content.contains("flatten = true"), "bool value was not written") && ok;

    StateStore loaded(path);
    loaded.load();
    ok = expect(loaded.boolValue("wallpaper_panel", "flatten").value_or(false), "bool did not reload") && ok;
    ok = expect(loaded.setBool("wallpaper_panel", "flatten", false), "failed to update bool") && ok;

    (void)waitFileWritten(path);
    StateStore reloaded(path);
    reloaded.load();
    ok = expect(!reloaded.boolValue("wallpaper_panel", "flatten").value_or(true), "updated bool did not reload") && ok;
    ok = expect(!reloaded.setBool("wallpaper.panel", "flatten", true), "invalid owner was accepted") && ok;
    ok = expect(reloaded.clearOwner("wallpaper_panel"), "failed to clear owner table") && ok;
    ok = expect(!reloaded.boolValue("wallpaper_panel", "flatten").has_value(), "cleared owner remained visible") && ok;

    ok = waitFileWritten(path) && ok;
    std::filesystem::remove_all(dir);
    return ok;
  }

  void stringArraysRoundTripAndRejectInvalidState() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    const std::vector<std::string> keys = {"official:CaseAuthor/Plugin", "community:CaseAuthor/Plugin"};
    StateStore store(path);
    TEST_CHECK(!store.stringArrayValue("plugin_store", "recommended_plugin_keys").has_value());
    TEST_CHECK(store.setStringArray("plugin_store", "recommended_plugin_keys", keys));
    TEST_CHECK(waitFileWritten(path));
    TEST_CHECK(fileMode(path) == ownerOnlyMode());
    StateStore loaded(path);
    loaded.load();
    TEST_CHECK(loaded.stringArrayValue("plugin_store", "recommended_plugin_keys") == keys);
    TEST_CHECK(loaded.setStringArray("plugin_store", "recommended_plugin_keys", {}));
    TEST_CHECK(waitFileWritten(path));
    loaded.load();
    TEST_CHECK(loaded.stringArrayValue("plugin_store", "recommended_plugin_keys") == std::vector<std::string>{});
    {
      std::ofstream out(path, std::ios::trunc);
      out << "[plugin_store]\nrecommended_plugin_keys = [\"official:CaseAuthor/Plugin\", 1]\n";
    }
    loaded.load();
    TEST_CHECK(loaded.contains("plugin_store", "recommended_plugin_keys"));
    TEST_CHECK(!loaded.stringArrayValue("plugin_store", "recommended_plugin_keys").has_value());
    {
      std::ofstream out(path, std::ios::trunc);
      out << "plugin_store = 7\n";
    }
    loaded.load();
    TEST_CHECK(!loaded.ownerValid("plugin_store"));

    std::filesystem::remove_all(dir);
  }

  bool stateFileIsOwnerOnlyOnCreate() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    std::filesystem::remove_all(dir);

    StateStore store(path);
    store.load();

    bool ok = true;
    ok = expect(store.setString("calendar_credentials", "personal_password", "secret"), "failed to write string") && ok;
    ok = expect(waitFileWritten(path), "write did not finish") && ok;
    ok = expect(fileMode(path) == ownerOnlyMode(), "new state file mode was not 0600") && ok;

    std::filesystem::remove_all(dir);
    return ok;
  }

  bool stateLoadTightensExistingFile() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    {
      std::ofstream out(path, std::ios::trunc);
      out << "[calendar_credentials]\npersonal_password = \"secret\"\n";
    }
    std::error_code ec;
    std::filesystem::permissions(
        path, ownerOnlyMode() | std::filesystem::perms::group_read | std::filesystem::perms::others_read,
        std::filesystem::perm_options::replace, ec
    );

    StateStore store(path);
    store.load();

    bool ok = true;
    ok = expect(fileMode(path) == ownerOnlyMode(), "existing state file mode was not tightened to 0600") && ok;
    ok = expect(
             store.stringValue("calendar_credentials", "personal_password").value_or("") == "secret",
             "secured state file did not load"
         )
        && ok;

    std::filesystem::remove_all(dir);
    return ok;
  }

  bool wrongTypeIsNotReadAsBool() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    std::filesystem::create_directories(dir);
    {
      std::ofstream out(path, std::ios::trunc);
      out << "[wallpaper_panel]\nflatten = \"yes\"\n";
    }

    StateStore store(path);
    store.load();

    bool ok = true;
    ok = expect(!store.boolValue("wallpaper_panel", "flatten").has_value(), "wrong type was read as bool") && ok;
    ok = expect(store.setBool("wallpaper_panel", "flatten", true), "failed to replace wrong type") && ok;
    ok =
        expect(store.boolValue("wallpaper_panel", "flatten").value_or(false), "replacement bool was not visible") && ok;

    ok = waitFileWritten(path) && ok;
    std::filesystem::remove_all(dir);
    return ok;
  }

  bool atomicWritePreservesSymlink() {
    const auto dir = uniqueTestDir();
    const auto targetDir = dir / "dotfiles";
    const auto target = targetDir / "settings.toml";
    const auto link = dir / "settings.toml";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(targetDir);

    {
      std::ofstream out(target, std::ios::trunc);
      out << "[theme]\nmode = \"dark\"\n";
    }
    std::filesystem::create_symlink(target, link);

    bool ok = true;
    ok = expect(writeTextFileAtomic(link, "[theme]\nmode = \"light\"\n"), "failed to write symlinked file") && ok;
    ok = expect(std::filesystem::is_symlink(std::filesystem::symlink_status(link)), "settings symlink was replaced")
        && ok;
    ok = expect(readText(target).contains("mode = \"light\""), "settings target content was not updated") && ok;

    std::filesystem::remove_all(dir);
    return ok;
  }

  bool stateStorePreservesSymlink() {
    const auto dir = uniqueTestDir();
    const auto targetDir = dir / "dotfiles";
    const auto target = targetDir / "state.toml";
    const auto link = dir / "state.toml";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(targetDir);

    {
      std::ofstream out(target, std::ios::trunc);
      out << "[wallpaper_panel]\nflatten = false\n";
    }
    std::filesystem::create_symlink(target, link);

    StateStore store(link);
    store.load();

    bool ok = true;
    ok = expect(store.setBool("wallpaper_panel", "flatten", true), "failed to update symlinked state") && ok;
    ok = expect(std::filesystem::is_symlink(std::filesystem::symlink_status(link)), "state symlink was replaced") && ok;
    ok = expect(waitFileWritten(link), "write did not finish") && ok;
    ok = expect(readText(target).contains("flatten = true"), "state target content was not updated") && ok;
    ok = expect(fileMode(target) == ownerOnlyMode(), "state symlink target mode was not 0600") && ok;

    std::filesystem::remove_all(dir);
    return ok;
  }
  void writeText(const std::filesystem::path& path, std::string_view content) {
    std::ofstream out(path, std::ios::trunc);
    out << content;
  }

  void damagedFileIsKeptBesideTheNewOne() {
    const auto dir = uniqueTestDir();
    const auto path = dir / "state.toml";
    const auto kept = dir / "state.toml.broken";
    std::filesystem::create_directories(dir);
    const std::string first = "[alarm]\nsaved = \"07:00\"\n[focus\n";
    const std::string second = "[alarm]\nsaved = \n";

    writeText(path, first);
    StateStore store(path);
    store.load();
    TEST_CHECK(!store.parseError().empty());
    TEST_CHECK(readText(path) == first); // reading alone moves nothing
    TEST_CHECK(!std::filesystem::exists(kept));

    TEST_CHECK(store.setBool("wallpaper_panel", "flatten", true));
    TEST_CHECK(store.parseError().empty());
    TEST_CHECK(store.setString("wallpaper_panel", "sort", "name"));
    TEST_CHECK(readText(path).contains("flatten = true"));
    TEST_CHECK(readText(kept) == first);
    TEST_CHECK(fileMode(kept) == ownerOnlyMode());
    TEST_CHECK(!std::filesystem::exists(dir / "state.toml.broken-2")); // once per damaged file, not per write

    writeText(path, second);
    store.load();
    TEST_CHECK(store.setBool("wallpaper_panel", "flatten", false));
    TEST_CHECK(readText(path).contains("flatten = false"));
    TEST_CHECK(readText(kept) == first);
    TEST_CHECK(readText(dir / "state.toml.broken-2") == second);

    std::filesystem::remove_all(dir);
  }

  void damagedFileBehindALinkIsKept() {
    const auto dir = uniqueTestDir();
    const auto target = dir / "dotfiles" / "state.toml";
    const auto link = dir / "state.toml";
    std::filesystem::create_directories(target.parent_path());
    writeText(target, "[focus\n");
    std::filesystem::create_symlink(target, link);

    StateStore store(link);
    store.load();
    TEST_CHECK(store.setBool("wallpaper_panel", "flatten", true));
    TEST_CHECK(waitFileWritten(link));
    TEST_CHECK(std::filesystem::is_symlink(std::filesystem::symlink_status(link)));
    TEST_CHECK(readText(target).contains("flatten = true"));
    TEST_CHECK(readText(target.string() + ".broken") == "[focus\n");

    std::filesystem::remove_all(dir);
  }

  void failedWriteIsReported() {
    const auto dir = uniqueTestDir();
    const auto stateDir = dir / "shell";
    std::filesystem::create_directories(dir);
    writeText(stateDir, "in the way");
    std::vector<bool> saved;
    // Runs each result on the writer thread; waitWritesLanded() orders it before the checks.
    andromeda::setFileWriteDonePoster([](const std::function<void()>& done) { done(); });

    StateStore store(stateDir / "state.toml");
    store.setSavedCallback([&saved](bool ok) { saved.push_back(ok); });
    TEST_CHECK(store.setBool("wallpaper_panel", "flatten", true));
    TEST_CHECK(waitWritesLanded());
    TEST_CHECK(saved == std::vector<bool>{false});

    std::filesystem::remove(stateDir);
    TEST_CHECK(store.setBool("wallpaper_panel", "flatten", false));
    TEST_CHECK(waitWritesLanded());
    TEST_CHECK((saved == std::vector<bool>{false, true}));

    andromeda::setFileWriteDonePoster({});
    std::filesystem::remove_all(dir);
  }
} // namespace

TEST_MAIN(state_store) {
  stringArraysRoundTripAndRejectInvalidState();
  damagedFileIsKeptBesideTheNewOne();
  damagedFileBehindALinkIsKept();
  failedWriteIsReported();
  bool ok = true;
  ok = boolStateRoundTrips() && ok;
  ok = stateFileIsOwnerOnlyOnCreate() && ok;
  ok = stateLoadTightensExistingFile() && ok;
  ok = wrongTypeIsNotReadAsBool() && ok;
  ok = atomicWritePreservesSymlink() && ok;
  ok = stateStorePreservesSymlink() && ok;
  return ok ? 0 : 1;
}
