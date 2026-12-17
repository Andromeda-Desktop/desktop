#include "system/default_apps.h"

#include "config/atomic_file.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "system/desktop_entry.h"

#include <gio/gio.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cctype>
#include <fstream>
#include <optional>
#include <sstream>

namespace default_apps {

  namespace {


    constexpr std::array<CategorySpec, 9> kCategories{{
        {Category::WebBrowser, "x-scheme-handler/http", "WebBrowser",
         "x-scheme-handler/http;x-scheme-handler/https;text/html;application/xhtml+xml"},
        {Category::Mail, "x-scheme-handler/mailto", "Email", "x-scheme-handler/mailto"},
        {Category::FileManager, "inode/directory", "FileManager", "inode/directory"},
        {Category::Terminal, "x-scheme-handler/terminal", "TerminalEmulator", "x-scheme-handler/terminal"},
        {Category::TextEditor, "text/plain", "TextEditor",
         "text/*;application/json;application/xml;application/x-shellscript;application/toml;application/x-yaml"},
        {Category::ImageViewer, "image/png", "Viewer", "image/*"},
        {Category::VideoPlayer, "video/mp4", "Player", "video/*"},
        {Category::MusicPlayer, "audio/mpeg", "Player", "audio/*"},
        {Category::PdfViewer, "application/pdf", "Viewer", "application/pdf"},
    }};

    std::filesystem::path configHome() {
      const std::string config = xdg::configHome();
      return config.empty() ? std::filesystem::path("/tmp") : std::filesystem::path(config);
    }

    // Equal, or one an alias of the other in the shared MIME database, as GIO reads mimeapps.list.
    bool sameType(const std::string& a, std::string_view b) {
      const std::string other(b);
      return a == other || g_content_type_equals(a.c_str(), other.c_str()) == TRUE;
    }

    std::vector<std::string> splitMimeList(std::string_view value) {
      std::vector<std::string> parts;
      for (std::size_t start = 0; start <= value.size();) {
        const std::size_t sep = value.find(';', start);
        std::string_view part = value.substr(start, sep - start);
        if (!part.empty()) {
          parts.emplace_back(part);
        }
        if (sep == std::string_view::npos) {
          break;
        }
        start = sep + 1;
      }
      return parts;
    }

  } // namespace

  std::span<const CategorySpec> categories() { return kCategories; }

  std::vector<std::string> pickedTypes(Category category, std::string_view declaredMimeTypes) {
    const auto it = std::ranges::find(kCategories, category, &CategorySpec::category);
    if (it == kCategories.end()) {
      return {};
    }
    const auto named = [](const CategorySpec& spec, std::string_view type) {
      return std::ranges::contains(splitMimeList(spec.family), type);
    };
    const auto inFamily = [&](std::string_view type) {
      for (const std::string& member : splitMimeList(it->family)) {
        if (member == type || (member.ends_with("/*") && type.starts_with(std::string_view(member).substr(0, member.size() - 1)))) {
          return true;
        }
      }
      return false;
    };
    std::vector<std::string> types{std::string(it->mimeType)};
    for (std::string& type : splitMimeList(declaredMimeTypes)) {
      const bool otherOwns = std::ranges::any_of(kCategories, [&](const CategorySpec& spec) {
        return spec.category != category && named(spec, type);
      });
      if (inFamily(type) && !otherOwns && !std::ranges::contains(types, type)) {
        types.push_back(std::move(type));
      }
    }
    return types;
  }

  std::filesystem::path mimeAppsListPath() { return configHome() / "mimeapps.list"; }

  std::vector<std::string> defaultIds(const std::filesystem::path& path, Category category);
  std::vector<std::string> defaultIdsForType(const std::filesystem::path& path, std::string_view mimeType);

  namespace {
    std::vector<std::string> currentDesktopPrefixes() {
      std::vector<std::string> prefixes;
      const char* value = std::getenv("XDG_CURRENT_DESKTOP");
      std::string_view list = value != nullptr ? value : "";
      while (!list.empty()) {
        const std::size_t sep = list.find(':');
        std::string desktop(list.substr(0, sep));
        list = sep == std::string_view::npos ? std::string_view() : list.substr(sep + 1);
        if (!desktop.empty()) {
          std::ranges::transform(desktop, desktop.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
          prefixes.push_back(desktop + "-");
        }
      }
      return prefixes;
    }
  } // namespace

  void setUserDefault(Category category, const std::string& desktopId, SetDefaultDone done) {
    std::string declared;
    if (const auto entries = desktopEntriesSnapshot()) {
      const auto entry = std::ranges::find_if(*entries, [&](const DesktopEntry& e) { return e.id + ".desktop" == desktopId; });
      if (entry != entries->end()) {
        declared = entry->mimeTypes;
      }
    }
    const std::vector<std::string> types = pickedTypes(category, declared);
    std::vector<std::filesystem::path> lists{mimeAppsListPath()};
    for (const std::string& prefix : currentDesktopPrefixes()) {
      std::filesystem::path list = configHome() / (prefix + "mimeapps.list");
      if (std::ranges::any_of(types, [&](const std::string& type) { return !defaultIdsForType(list, type).empty(); })) {
        lists.push_back(std::move(list));
      }
    }
    struct Pending {
      std::size_t remaining = 0;
      std::filesystem::path failedPath;
      SetDefaultDone done;
    };
    auto pending = std::make_shared<Pending>(Pending{lists.size(), {}, std::move(done)});
    for (const auto& list : lists) {
      const bool queued = setDefault(list, types, desktopId, [pending, list](bool ok) {
        if (!ok && pending->failedPath.empty()) {
          pending->failedPath = list;
        }
        if (--pending->remaining == 0 && pending->done) {
          pending->done(pending->failedPath.empty(), pending->failedPath);
        }
      });
      if (!queued) {
        return;
      }
    }
  }

  std::string effectiveDefault(Category category) {
    std::vector<std::filesystem::path> appDirs{std::filesystem::path(xdg::dataHome()) / "applications"};
    for (const std::string& dir : xdg::dataDirs()) {
      appDirs.push_back(std::filesystem::path(dir) / "applications");
    }
    std::vector<std::filesystem::path> dirs{configHome()};
    for (const std::string& dir : xdg::configDirs()) {
      dirs.emplace_back(dir);
    }
    dirs.insert(dirs.end(), appDirs.begin(), appDirs.end());
    std::vector<std::string> prefixes = currentDesktopPrefixes();
    prefixes.emplace_back();
    // An id whose desktop file is not installed is skipped, as xdg-mime and GIO skip it.
    const auto installed = [&appDirs](const std::string& id) {
      std::error_code ec;
      return std::ranges::any_of(appDirs, [&](const auto& dir) { return std::filesystem::is_regular_file(dir / id, ec); });
    };
    for (const auto& dir : dirs) {
      for (const std::string& prefix : prefixes) {
        for (const std::string& id : defaultIds(dir / (prefix + "mimeapps.list"), category)) {
          if (installed(id)) {
            return id;
          }
        }
      }
    }
    return {};
  }

  std::vector<std::string> effectiveDefaults() {
    std::vector<std::string> ids;
    for (const CategorySpec& spec : kCategories) {
      std::string id = effectiveDefault(spec.category);
      if (!id.empty() && !std::ranges::contains(ids, id)) {
        ids.push_back(std::move(id));
      }
    }
    return ids;
  }

  // The file as the next read must see it: a queued write wins over the disk.
  std::istringstream readList(const std::filesystem::path& path) {
    if (std::optional<std::string> pending = andromeda::pendingFileText(path)) {
      return std::istringstream(std::move(*pending));
    }
    std::ifstream in(path);
    std::ostringstream text;
    text << in.rdbuf();
    return std::istringstream(std::move(text).str());
  }

  std::vector<std::string> defaultIds(const std::filesystem::path& path, Category category) {
    const auto it = std::ranges::find(kCategories, category, &CategorySpec::category);
    return it == kCategories.end() ? std::vector<std::string>{} : defaultIdsForType(path, it->mimeType);
  }

  std::vector<std::string> defaultIdsForType(const std::filesystem::path& path, std::string_view mimeType) {
    std::istringstream in = readList(path);
    std::string line;
    bool inSection = false;
    while (std::getline(in, line)) {
      if (!line.empty() && line.front() == '[') {
        inSection = line == "[Default Applications]";
        continue;
      }
      if (!inSection) {
        continue;
      }
      const std::size_t eq = line.find('=');
      if (eq == std::string::npos || !sameType(line.substr(0, eq), mimeType)) {
        continue;
      }
      return splitMimeList(std::string_view(line).substr(eq + 1));
    }
    return {};
  }

  std::string currentDefault(const std::filesystem::path& path, Category category) {
    const std::vector<std::string> ids = defaultIds(path, category);
    return ids.empty() ? std::string() : ids.front();
  }

  std::vector<const DesktopEntry*> candidatesForCategory(std::span<const DesktopEntry> entries, Category category) {
    const auto it = std::ranges::find(kCategories, category, &CategorySpec::category);
    if (it == kCategories.end()) {
      return {};
    }
    std::vector<const DesktopEntry*> byMime;
    std::vector<const DesktopEntry*> byCategory;
    for (const DesktopEntry& entry : entries) {
      if (entry.exec.empty()) {
        continue;
      }
      if (!entry.mimeTypes.empty()) {
        for (const std::string& mime : splitMimeList(entry.mimeTypes)) {
          if (mime == it->mimeType) {
            byMime.push_back(&entry);
            break;
          }
        }
      } else if (entry.categories.find(std::string(it->mainCategory)) != std::string::npos) {
        byCategory.push_back(&entry);
      }
    }
    return byMime.empty() ? byCategory : byMime;
  }

  bool setDefault(
      const std::filesystem::path& path, std::span<const std::string> mimeTypes, const std::string& desktopId,
      andromeda::WriteDone done
  ) {
    if (mimeTypes.empty()) {
      return false;
    }
    std::vector<std::string> lines;
    {
      std::istringstream in = readList(path);
      std::string line;
      while (std::getline(in, line)) {
        lines.push_back(line);
      }
    }

    std::optional<std::size_t> sectionStart;
    std::optional<std::size_t> sectionEnd; // exclusive
    std::vector<std::string> missing(mimeTypes.begin(), mimeTypes.end());
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (!lines[i].empty() && lines[i].front() == '[') {
        if (sectionStart.has_value() && !sectionEnd.has_value()) {
          sectionEnd = i;
        }
        if (lines[i] == "[Default Applications]") {
          sectionStart = i;
        }
        continue;
      }
      if (sectionStart.has_value() && !sectionEnd.has_value()) {
        const std::size_t eq = lines[i].find('=');
        if (eq == std::string::npos) {
          continue;
        }
        // Every line of the type is rewritten, under an alias too (video/matroska for video/x-matroska): GIO takes
        // the first one, so a line left behind would keep the old app.
        const std::string key = lines[i].substr(0, eq);
        if (std::ranges::any_of(mimeTypes, [&](const std::string& type) { return sameType(key, type); })) {
          lines[i] = key + "=" + desktopId + ";";
          std::erase_if(missing, [&](const std::string& type) { return sameType(key, type); });
        }
      }
    }
    if (sectionStart.has_value() && !sectionEnd.has_value()) {
      sectionEnd = lines.size();
    }

    std::vector<std::string> added;
    for (const std::string& type : missing) {
      added.push_back(type + "=" + desktopId + ";");
    }
    if (sectionStart.has_value()) {
      lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(*sectionEnd), added.begin(), added.end());
    } else if (!added.empty()) {
      if (!lines.empty()) {
        lines.emplace_back();
      }
      lines.emplace_back("[Default Applications]");
      lines.insert(lines.end(), added.begin(), added.end());
    }

    std::string text;
    for (const std::string& line : lines) {
      text += line + '\n';
    }
    writeTextFileAtomicAsync(path, std::move(text), std::nullopt, std::move(done));
    return true;
  }

} // namespace default_apps
