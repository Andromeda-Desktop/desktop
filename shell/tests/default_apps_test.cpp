#include "async_file_wait.h"
#include "launcher/app_provider.h"
#include "system/default_apps.h"
#include "system/desktop_entry.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  void writeEntry(const fs::path& dir, std::string_view id, std::string_view name, std::string_view mimeTypes) {
    std::ofstream entry(dir / (std::string(id) + ".desktop"));
    entry << "[Desktop Entry]\nType=Application\nName=" << name << "\nExec=" << id << "\nMimeType=" << mimeTypes << "\n";
  }

  std::string readFile(const fs::path& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  }

  std::string firstId(const std::vector<LauncherResult>& results) {
    return results.empty() ? std::string() : fs::path(results.front().desktopEntryPath).filename().string();
  }

} // namespace

int main() {
  using default_apps::Category;
  const fs::path root = fs::temp_directory_path() / ("andromeda-default-apps-" + std::to_string(getpid()));
  const fs::path applications = root / "data/applications";
  fs::create_directories(applications);
  fs::create_directories(root / "config");
  fs::create_directories(root / "data/mime");
  std::ofstream(root / "data/mime/aliases") << "video/x-matroska video/matroska\n";
  writeEntry(applications, "probe-pad-a", "Probe Twinpad", "text/plain;text/markdown;text/html;image/png;");
  writeEntry(applications, "probe-pad-b", "Probe Twinpad", "text/plain;");
  writeEntry(applications, "probe-clip", "Probe Clip", "video/mp4;video/x-matroska;audio/mpeg;");
  setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (root / "empty").c_str(), 1);
  setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
  setenv("XDG_CONFIG_DIRS", (root / "empty").c_str(), 1);
  unsetenv("XDG_CURRENT_DESKTOP");

  // A pick takes every type of its kind the app declares; a type another category names stays with it.
  TEST_CHECK(default_apps::pickedTypes(Category::TextEditor, "text/plain;text/markdown;text/html;image/png;")
             == std::vector<std::string>({"text/plain", "text/markdown"}));
  TEST_CHECK(default_apps::pickedTypes(Category::VideoPlayer, "video/mp4;video/x-matroska;audio/mpeg;")
             == std::vector<std::string>({"video/mp4", "video/x-matroska"}));
  // An app found through Categories= alone still takes the category's key.
  TEST_CHECK(default_apps::pickedTypes(Category::Terminal, "") == std::vector<std::string>({"x-scheme-handler/terminal"}));

  AppProvider provider(nullptr, nullptr);
  provider.initialize();

  // An older pick under the type's other name (the app declares video/x-matroska, the list says video/matroska)
  // moves to the new app too: GIO reads both names as one type.
  const fs::path list = root / "config/mimeapps.list";
  std::ofstream(list) << "[Default Applications]\nvideo/matroska=probe-old.desktop;\naudio/mpeg=probe-old.desktop;\n";
  default_apps::setUserDefault(Category::VideoPlayer, "probe-clip.desktop");
  TEST_CHECK(waitFileWritten(list));
  const std::string video = readFile(list);
  TEST_CHECK(video.contains("video/mp4=probe-clip.desktop;"));
  TEST_CHECK(video.contains("video/matroska=probe-clip.desktop;"));
  TEST_CHECK(!video.contains("video/x-matroska="));
  // Music is another category: the video pick leaves it.
  TEST_CHECK(video.contains("audio/mpeg=probe-old.desktop;"));

  // Two apps with the same name: the default one comes first, and follows a new pick.
  default_apps::setUserDefault(Category::TextEditor, "probe-pad-a.desktop");
  TEST_CHECK(waitFileWritten(list));
  TEST_CHECK(readFile(list).contains("text/markdown=probe-pad-a.desktop;"));
  TEST_CHECK(!readFile(list).contains("text/html="));
  TEST_CHECK(default_apps::effectiveDefault(Category::TextEditor) == "probe-pad-a.desktop");
  provider.onLauncherOpened();
  TEST_CHECK(firstId(provider.query("probe twinpad")) == "probe-pad-a.desktop");

  default_apps::setUserDefault(Category::TextEditor, "probe-pad-b.desktop");
  TEST_CHECK(waitFileWritten(list));
  TEST_CHECK(default_apps::effectiveDefault(Category::TextEditor) == "probe-pad-b.desktop");
  provider.onLauncherOpened();
  TEST_CHECK(firstId(provider.query("probe twinpad")) == "probe-pad-b.desktop");
  // The video pick is untouched by the editor picks.
  TEST_CHECK(readFile(list).contains("video/matroska=probe-clip.desktop;"));

  fs::remove_all(root);
  return 0;
}
