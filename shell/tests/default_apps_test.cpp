#include "async_file_wait.h"
#include "launcher/app_provider.h"
#include "system/default_apps.h"
#include "app_catalog/desktop_entry.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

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
    // GIO only loads an entry whose program exists.
    entry << "[Desktop Entry]\nType=Application\nName=" << name << "\nExec=true\nMimeType=" << mimeTypes << "\n";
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

TEST_MAIN(default_apps) {
  using default_apps::Category;
  const fs::path root = fs::temp_directory_path() / ("andromeda-default-apps-" + std::to_string(getpid()));
  const fs::path applications = root / "data/applications";
  fs::create_directories(applications);
  fs::create_directories(root / "config");
  fs::create_directories(root / "data/mime");
  std::ofstream(root / "data/mime/aliases") << "video/x-matroska video/matroska\napplication/yaml application/x-yaml\n";
  std::ofstream(root / "data/mime/globs2") << "# comment\n50:video/matroska:*.mkv\n50:video/matroska:*.mks\n"
                                              "50:audio/mpeg:*.mp2\n60:audio/mpeg:*.mp3:cs\n50:text/x-makefile:Makefile\n"
                                              "50:application/x-compressed-tar:*.tar.gz\n50:image/x-foo:*.f[o]o\n"
                                              "60:video/mp4:*.lrf\n50:video/mp4:*.mp4\n";
  fs::create_directories(root / "data/mime/video");
  std::ofstream(root / "data/mime/video/mp4.xml") << "<mime-type type=\"video/mp4\">\n  <glob pattern=\"*.mp4\"/>\n"
                                                     "  <glob pattern=\"*.lrf\"/>\n</mime-type>\n";
  writeEntry(applications, "probe-pad-a", "Probe Twinpad", "text/plain;text/markdown;text/html;image/png;");
  writeEntry(applications, "probe-pad-b", "Probe Twinpad", "text/plain;");
  writeEntry(applications, "probe-clip", "Probe Clip", "video/mp4;video/x-matroska;audio/mpeg;");
  writeEntry(applications, "probe-reel", "Probe Reel", "video/mp4;");
  writeEntry(applications, "probe-web", "Probe Web", "text/html;x-scheme-handler/http;");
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

  // The kind of a type: the family that holds it, an exact name over a wildcard, an alias of a family type.
  TEST_CHECK(default_apps::kindOf("video/x-matroska") == Category::VideoPlayer);
  TEST_CHECK(default_apps::kindOf("video/matroska") == Category::VideoPlayer);
  TEST_CHECK(default_apps::kindOf("text/html") == Category::WebBrowser);
  TEST_CHECK(default_apps::kindOf("text/x-python") == Category::TextEditor);
  TEST_CHECK(default_apps::kindOf("application/yaml") == Category::TextEditor);
  TEST_CHECK(default_apps::kindOf("application/pdf") == Category::PdfViewer);
  TEST_CHECK(default_apps::kindOf("audio/flac") == Category::MusicPlayer);
  TEST_CHECK(!default_apps::kindOf("application/zip").has_value());
  // The scope of "Always open with": the clicked type first, then the kind's types the app declares.
  TEST_CHECK(default_apps::scopeTypes("video/x-matroska", "probe-clip.desktop")
             == std::vector<std::string>({"video/x-matroska", "video/mp4"}));
  TEST_CHECK(default_apps::scopeTypes("video/matroska", "probe-clip.desktop")
             == std::vector<std::string>({"video/matroska", "video/mp4"}));
  TEST_CHECK(default_apps::scopeTypes("video/mp4", "probe-clip.desktop")
             == std::vector<std::string>({"video/mp4", "video/x-matroska"}));
  // The kind's key only when the app declares it: an editor for a page is not the web browser.
  TEST_CHECK(default_apps::scopeTypes("text/html", "probe-pad-a.desktop") == std::vector<std::string>({"text/html"}));
  TEST_CHECK(default_apps::scopeTypes("text/html", "probe-web.desktop")
             == std::vector<std::string>({"text/html", "x-scheme-handler/http"}));
  TEST_CHECK(default_apps::scopeTypes("application/zip", "probe-clip.desktop")
             == std::vector<std::string>({"application/zip"}));
  // The preferred extension: the highest weight, the first on a tie, through an alias, none for a pattern glob.
  TEST_CHECK(default_apps::extensionOf("video/matroska") == "MKV");
  TEST_CHECK(default_apps::extensionOf("video/x-matroska") == "MKV");
  TEST_CHECK(default_apps::extensionOf("audio/mpeg") == "MP3");
  // The type's own file names the usual one first; a globs2 weight only settles clashes between types.
  TEST_CHECK(default_apps::extensionOf("video/mp4") == "MP4");
  TEST_CHECK(default_apps::extensionOf("application/x-compressed-tar") == "TAR.GZ");
  TEST_CHECK(default_apps::extensionOf("text/x-makefile").empty());
  TEST_CHECK(default_apps::extensionOf("image/x-foo").empty());
  TEST_CHECK(default_apps::extensionOf("application/zip").empty());

  AppProvider provider(nullptr, nullptr, {});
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

  // An app whose program is not on this PATH (GIO will not load it) still takes every type it declares.
  std::ofstream(applications / "probe-wrapper.desktop")
      << "[Desktop Entry]\nType=Application\nName=Probe Wrapper\nExec=probe-not-on-path\nMimeType=audio/flac;\n";
  default_apps::setUserDefault(Category::MusicPlayer, "probe-wrapper.desktop");
  TEST_CHECK(waitFileWritten(list));
  TEST_CHECK(readFile(list).contains("audio/flac=probe-wrapper.desktop;"));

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

  // A pick shows at once, before GIO has read the file again: Files redraws its menu and details from it.
  TEST_CHECK(default_apps::defaultFor("video/mp4") == "probe-clip.desktop");
  default_apps::setDefaultFor("video/mp4", "probe-reel.desktop");
  TEST_CHECK(default_apps::defaultFor("video/mp4") == "probe-reel.desktop");
  const std::vector<default_apps::Handler> handlers = default_apps::handlersFor("video/mp4");
  TEST_CHECK(!handlers.empty() && handlers.front().id == "probe-reel.desktop" && handlers.front().isDefault);
  TEST_CHECK(waitFileWritten(list));

  // The desktop's own list is read before mimeapps.list, as GIO reads them.
  setenv("XDG_CURRENT_DESKTOP", "Probe", 1);
  std::ofstream(root / "config/probe-mimeapps.list") << "[Default Applications]\nvideo/mp4=probe-clip.desktop;\n";
  TEST_CHECK(default_apps::defaultFor("video/mp4") == "probe-clip.desktop");
  unsetenv("XDG_CURRENT_DESKTOP");

  fs::remove_all(root);
  return 0;
}
