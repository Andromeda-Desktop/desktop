// Each list Files keeps: a damaged file, then a change. The old file is kept as it was, the new one holds the good
// entries and the change, with the keys of a newer version.
#include "core/deferred_call.h"
#include "drives.h"
#include "network_page.h"
#include "phone_imports.h"
#include "protocols/async_file_writer.h"
#include "smart_folders.h"
#include "vaults.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <glib.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <sstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "stores_test: {}", what);
      ++failures;
    }
  }

  void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
  }

  std::string textOf(const fs::path& path) {
    std::ifstream in(path);
    std::ostringstream text;
    text << in.rdbuf();
    return std::move(text).str();
  }

  void written() {
    std::promise<void> done;
    andromeda::runFileOpAsync([&done] {
      done.set_value();
      return true;
    });
    done.get_future().wait();
  }

  bool kept(const fs::path& file, const std::string& old) { return textOf(file.string() + ".broken") == old; }

  // Creates a vault and runs both loops until it answers, at most 10 s.
  std::string createVault(Vaults& vaults, const std::string& name) {
    std::optional<std::string> answer;
    vaults.create(name, "password", [&answer](const std::string& error) { answer = error; });
    const gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    while (!answer && g_get_monotonic_time() < end) {
      g_main_context_iteration(nullptr, FALSE);
      for (auto& call : DeferredCall::takePending()) {
        call();
      }
      g_thread_yield();
    }
    return answer.value_or("no answer");
  }
} // namespace

int main() {
  char tmpl[] = "/tmp/files-stores-XXXXXX";
  const fs::path root = ::mkdtemp(tmpl);
  ::setenv("HOME", (root / "home").c_str(), 1);
  ::setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  ::setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("RCLONE_CONFIG", (root / "no-rclone.conf").c_str(), 1);

  {
    const fs::path file = NetworkPage::serversPath();
    const std::string old = R"([{"uri":"smb://host/share","name":"A","note":"newer"},{"uri":7}])";
    put(file, old);
    NetworkPage::saveServer({.name = "B", .uri = "smb://other/share"});
    expect(NetworkPage::loadServers().size() == 2, "a saved server is not read while it is written");
    NetworkPage::saveServer({.name = "A again", .uri = "smb://host/share"});
    written();
    expect(kept(file, old), "a server list with a bad entry is lost");
    expect(textOf(file).contains("\"note\": \"newer\""), "a server loses a key of a newer version");
  }
  {
    const fs::path file = smart_folders::configPath();
    const std::string old = R"([{"name":"Mine","days":7,"color":"newer"},{"name":"Bad","days":"all"}])";
    put(file, old);
    auto folders = smart_folders::load();
    expect(folders.size() == 1 && folders.front().days == 7, "a good smart folder beside a bad one is lost");
    folders.push_back({.name = "New", .text = "", .kind = "", .days = 0, .folder = {}});
    smart_folders::save(folders);
    written();
    expect(kept(file, old), "smart folders with a bad entry are lost");
    expect(textOf(file).contains("\"color\": \"newer\""), "a smart folder loses a key of a newer version");
  }
  {
    const fs::path file = root / "state/andromeda/files/phone-imports.json";
    const std::string old = R"({"a":["DCIM/1.jpg"],"b":"not a list"})";
    put(file, old);
    phone_imports::remember("a", "DCIM/2.jpg");
    written();
    expect(kept(file, old), "an import log with a bad entry is lost");
    expect(phone_imports::load("a").photos.size() == 2, "an import is not remembered");
  }
  {
    const fs::path file = root / "data/andromeda/files/imports.json";
    const std::string old = R"(["DCIM/1.jpg|1|1",)";
    put(file, old);
    const fs::path photo = root / "card/DCIM/2.jpg";
    put(photo, "photo");
    PhotoImport import;
    import.remember({photo});
    written();
    expect(kept(file, old), "a damaged list of imported photos is lost");
    expect(PhotoImport().pending(root / "card/DCIM").empty(), "an imported photo is offered again");

    // A newer version's entries of both logs, and a list at its limit.
    fs::remove(file.string() + ".broken");
    auto many = nlohmann::json::array({{{"album", "newer"}}});
    for (std::size_t i = 0; i < PhotoImport::kMostImported; ++i) {
      many.push_back("old" + std::to_string(i));
    }
    put(file, many.dump());
    put(root / "card/DCIM/3.jpg", "photo");
    PhotoImport full;
    full.remember({root / "card/DCIM/3.jpg"});
    written();
    const auto after = nlohmann::json::parse(textOf(file));
    expect(after.size() == PhotoImport::kMostImported + 1 && after.front() == "old1" && after.back() == many.front(),
           "the imported photos keep no newer entry, or not the newest");
    expect(!fs::exists(file.string() + ".broken"), "a log of a newer version is taken for damaged");
  }
  {
    // Two windows that opened the list before either added, the second while the first's copy waits to be written.
    put(root / "card2/DCIM/a.jpg", "photo");
    put(root / "card2/DCIM/b.jpg", "other photo");
    PhotoImport first("shared.json");
    PhotoImport second("shared.json");
    std::promise<void> release;
    andromeda::runFileOpAsync([held = release.get_future().share()] {
      held.wait();
      return true;
    });
    first.remember({root / "card2/DCIM/a.jpg"});
    second.remember({root / "card2/DCIM/b.jpg"});
    release.set_value();
    written();
    expect(PhotoImport("shared.json").pending(root / "card2/DCIM").empty(), "two windows overwrite each other's imports");
    expect(first.pending(root / "card2/DCIM").empty(), "a window offers what another imported");
  }
  {
    const fs::path file = root / "state/andromeda/files/phone-imports.json";
    fs::remove(file.string() + ".broken");
    nlohmann::json log{{"album:a", "newer"}, {"a", nlohmann::json::array({{{"tag", 1}}})}};
    for (std::size_t i = 1; i < phone_imports::kMostImported; ++i) {
      log["a"].push_back("old" + std::to_string(i));
    }
    put(file, log.dump());
    phone_imports::remember("a", "new");
    written();
    const auto after = nlohmann::json::parse(textOf(file));
    expect(after.value("album:a", "") == "newer" && after.at("a").size() == phone_imports::kMostImported
               && after.at("a").front() == "old1" && after.at("a").back() == "new",
           "the phone log loses a newer key, or not its oldest photo");
    expect(!fs::exists(file.string() + ".broken"), "a phone log of a newer version is taken for damaged");
  }
  {
    // gocryptfs that makes a vault and then refuses the password, so nothing is mounted.
    put(root / "bin/gocryptfs", "#!/bin/sh\ncat >/dev/null\n[ \"$1\" = -init ] && exit 0\nexit 12\n");
    fs::permissions(root / "bin/gocryptfs", fs::perms::owner_all);
    ::setenv("PATH", ((root / "bin").string() + ":" + ::getenv("PATH")).c_str(), 1);
    const fs::path file = root / "data/andromeda/files/vaults.json";
    const std::string old = R"([{"name":"a","cipher":"/c","mount":"/m","icon":"newer"},{"cipher":"/x"}])";
    put(file, old);
    Vaults vaults;
    (void)createVault(vaults, "b");
    written();
    expect(vaults.list().size() == 2 && kept(file, old), "vaults with a bad entry are lost");
    expect(textOf(file).contains("\"icon\": \"newer\""), "a vault loses a key of a newer version");
    if (::geteuid() != 0) {
      // A list that cannot be written: the new vault and its folder are taken back.
      fs::permissions(file.parent_path(), fs::perms::owner_read | fs::perms::owner_exec);
      (void)createVault(vaults, "c");
      fs::permissions(file.parent_path(), fs::perms::owner_all);
      expect(vaults.list().size() == 2 && !fs::exists(root / "data/andromeda/vaults/c"), "an unlisted vault stays");
    }
  }

  written();
  fs::remove_all(root);
  if (failures == 0) {
    std::println("stores_test: all passed");
  }
  return failures == 0 ? 0 : 1;
}
