#include "system/default_apps.h"

#include "protocols/xdg_dirs.h"
#include "util/string_utils.h"

#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>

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

    struct GObjectUnref {
      void operator()(gpointer object) const { g_object_unref(object); }
    };
    template <typename T> using GObjectPtr = std::unique_ptr<T, GObjectUnref>;

    std::filesystem::path configHome() {
      const std::string config = xdg::configHome();
      return config.empty() ? std::filesystem::path("/tmp") : std::filesystem::path(config);
    }

    // Equal, or one an alias of the other in the shared MIME database, as GIO reads mimeapps.list.
    bool sameType(std::string_view a, std::string_view b) {
      const std::string left(a);
      const std::string right(b);
      return left == right || g_content_type_equals(left.c_str(), right.c_str()) == TRUE;
    }

    std::vector<std::string> splitMimeList(std::string_view value) {
      std::vector<std::string> parts;
      for (const std::string_view part : StringUtils::split(value, ';')) {
        if (!part.empty()) {
          parts.emplace_back(part);
        }
      }
      return parts;
    }

    std::string declaredTypesOf(const std::string& desktopId) {
      const GObjectPtr<GDesktopAppInfo> info(g_desktop_app_info_new(desktopId.c_str()));
      if (!info) {
        // GIO skips an entry whose program is not on this process's PATH (a ~/bin wrapper); its file still names
        // the types it opens.
        GKeyFile* file = g_key_file_new();
        std::string declared;
        if (g_key_file_load_from_data_dirs(file, ("applications/" + desktopId).c_str(), nullptr, G_KEY_FILE_NONE,
                                           nullptr) == TRUE) {
          if (gchar* types = g_key_file_get_string(file, "Desktop Entry", "MimeType", nullptr); types != nullptr) {
            declared = types;
            g_free(types);
          }
        }
        g_key_file_free(file);
        return declared;
      }
      std::string declared;
      const char* const* types = g_app_info_get_supported_types(G_APP_INFO(info.get()));
      for (; types != nullptr && *types != nullptr; ++types) {
        declared += *types;
        declared += ';';
      }
      return declared;
    }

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
        if (eq == std::string::npos || !sameType(std::string_view(line).substr(0, eq), mimeType)) {
          continue;
        }
        return splitMimeList(std::string_view(line).substr(eq + 1));
      }
      return {};
    }

    std::vector<std::string> defaultIds(const std::filesystem::path& path, Category category) {
      const auto it = std::ranges::find(kCategories, category, &CategorySpec::category);
      return it == kCategories.end() ? std::vector<std::string>{} : defaultIdsForType(path, it->mimeType);
    }

    // A mimeapps.list that is a link (a dotfiles checkout) keeps its link: the write goes to the file it points at.
    bool writeThroughSymlink(const std::filesystem::path& path, const std::string& text) {
      std::error_code ec;
      std::filesystem::path target = path;
      if (std::filesystem::is_symlink(path, ec)) {
        target = std::filesystem::canonical(path, ec);
        if (ec) {
          ec.clear();
          const std::filesystem::path link = std::filesystem::read_symlink(path, ec);
          if (ec) {
            return false;
          }
          target = (link.is_relative() ? path.parent_path() / link : link).lexically_normal();
        }
      }
      return andromeda::writeFileReplacing(target, text);
    }

    // Each of `types` to desktopId in the user's mimeapps.list and in each <desktop>-mimeapps.list that sets one of
    // them, since those are read first.
    void writeUserDefaults(const std::vector<std::string>& types, const std::string& desktopId, SetDefaultDone done) {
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

    bool isWildcard(std::string_view member) { return member.ends_with("/*"); }

    bool inWildcard(std::string_view member, std::string_view type) {
      return type.starts_with(member.substr(0, member.size() - 1));
    }

    // The category that names `type` or whose wildcard covers it, in the order a type of two kinds resolves:
    // an exact name beats a wildcard (text/html is the browser's although text/* is the editor's).
    std::optional<Category> kindByName(std::string_view type) {
      for (const CategorySpec& spec : kCategories) {
        if (spec.mimeType == type || std::ranges::contains(splitMimeList(spec.family), type)) {
          return spec.category;
        }
      }
      for (const CategorySpec& spec : kCategories) {
        for (const std::string& member : splitMimeList(spec.family)) {
          if (isWildcard(member) && inWildcard(member, type)) {
            return spec.category;
          }
        }
      }
      return std::nullopt;
    }

    std::vector<std::string> mimeDataDirs() {
      std::vector<std::string> dirs;
      if (const std::string home = xdg::dataHome(); !home.empty()) {
        dirs.push_back(home);
      }
      for (std::string& dir : xdg::dataDirs()) {
        if (!std::ranges::contains(dirs, dir)) {
          dirs.push_back(std::move(dir));
        }
      }
      return dirs;
    }

    struct Glob {
      int weight = 0;
      std::string extension;
    };

    // `*.ext` with nothing special after the dot: the glob a file name shows as its type.
    std::optional<std::string> simpleExtension(std::string_view glob) {
      if (!glob.starts_with("*.") || glob.size() == 2 || glob.find_first_of("*?[]\\", 2) != std::string_view::npos) {
        return std::nullopt;
      }
      std::string extension(glob.substr(2));
      std::ranges::transform(extension, extension.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
      return extension;
    }

    // The shared MIME database's text files (GIO has no call for the canonical name or the globs), read once.
    struct MimeFiles {
      std::unordered_map<std::string, Glob> extensions; // per type: its best simple glob
      std::unordered_map<std::string, std::string> canonical; // alias -> type
    };

    void loadAliases(std::unordered_map<std::string, std::string>& canonical) {
      for (const std::string& dir : mimeDataDirs()) {
        std::ifstream in(std::filesystem::path(dir) / "mime/aliases");
        std::string alias;
        std::string type;
        while (in >> alias >> type) {
          canonical.try_emplace(std::move(alias), std::move(type));
        }
      }
    }

    void loadExtensions(std::unordered_map<std::string, Glob>& best) {
      for (const std::string& dir : mimeDataDirs()) {
        std::ifstream in(std::filesystem::path(dir) / "mime/globs2");
        std::string line;
        while (std::getline(in, line)) {
          if (line.empty() || line.front() == '#') {
            continue;
          }
          const std::size_t weightEnd = line.find(':');
          const std::size_t typeEnd = weightEnd == std::string::npos ? weightEnd : line.find(':', weightEnd + 1);
          if (typeEnd == std::string::npos) {
            continue;
          }
          const std::size_t globEnd = line.find(':', typeEnd + 1);
          int weight = 0;
          const char* weightText = line.data();
          if (std::from_chars(weightText, weightText + weightEnd, weight).ec != std::errc()) {
            continue;
          }
          const std::optional<std::string> extension =
              simpleExtension(std::string_view(line).substr(typeEnd + 1, globEnd == std::string::npos ? globEnd : globEnd - typeEnd - 1));
          if (!extension) {
            continue;
          }
          const auto [it, inserted] = best.try_emplace(line.substr(weightEnd + 1, typeEnd - weightEnd - 1), Glob{weight, *extension});
          if (!inserted && weight > it->second.weight) {
            it->second = Glob{weight, *extension};
          }
        }
      }
    }

    // The type's own file lists its globs in the order its maintainers wrote them, the usual one first (mp4 before
    // lrf); globs2 weights only settle clashes between types.
    std::string firstXmlExtension(const std::string& type) {
      for (const std::string& dir : mimeDataDirs()) {
        std::ifstream in(std::filesystem::path(dir) / "mime" / (type + ".xml"));
        if (!in) {
          continue;
        }
        constexpr std::string_view kGlob = "glob pattern=\"";
        std::string line;
        while (std::getline(in, line)) {
          for (std::size_t at = line.find(kGlob); at != std::string::npos; at = line.find(kGlob, at + 1)) {
            const std::size_t start = at + kGlob.size();
            const std::size_t end = line.find('"', start);
            if (end == std::string::npos) {
              break;
            }
            if (std::optional<std::string> extension = simpleExtension(std::string_view(line).substr(start, end - start))) {
              return *extension;
            }
          }
        }
        return {};
      }
      return {};
    }

    const MimeFiles& mimeFiles() {
      static const MimeFiles files = [] {
        MimeFiles loaded;
        loadExtensions(loaded.extensions);
        loadAliases(loaded.canonical);
        return loaded;
      }();
      return files;
    }

    std::string unalias(std::string_view type) {
      const auto& canonical = mimeFiles().canonical;
      const auto it = canonical.find(std::string(type));
      return it != canonical.end() ? it->second : std::string(type);
    }

    // The label the pick menu shows for a handler: GenericName=, else Comment=.
    std::string genericNameOf(GAppInfo* info) {
      if (G_IS_DESKTOP_APP_INFO(info)) {
        if (const char* generic = g_desktop_app_info_get_generic_name(G_DESKTOP_APP_INFO(info)); generic != nullptr && *generic != '\0') {
          return generic;
        }
      }
      const char* description = g_app_info_get_description(info);
      return description != nullptr ? description : "";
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
      return std::ranges::any_of(splitMimeList(it->family), [&](const std::string& member) {
        return member == type || (isWildcard(member) && inWildcard(member, type));
      });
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

  void setUserDefault(Category category, const std::string& desktopId, SetDefaultDone done) {
    writeUserDefaults(pickedTypes(category, declaredTypesOf(desktopId)), desktopId, std::move(done));
  }

  std::optional<Category> kindOf(std::string_view contentType) {
    if (contentType.empty()) {
      return std::nullopt;
    }
    if (const std::optional<Category> kind = kindByName(contentType)) {
      return kind;
    }
    const std::string canonical = unalias(contentType);
    if (const std::optional<Category> kind = kindByName(canonical)) {
      return kind;
    }
    // A family type that is an alias of the clicked one (application/yaml for application/x-yaml).
    for (const CategorySpec& spec : kCategories) {
      for (const std::string& member : splitMimeList(spec.family)) {
        if (!isWildcard(member) && sameType(member, canonical)) {
          return spec.category;
        }
      }
    }
    // A subclass of a family type (text/x-python is a text/plain).
    for (const CategorySpec& spec : kCategories) {
      for (const std::string& member : splitMimeList(spec.family)) {
        if (!isWildcard(member) && g_content_type_is_a(canonical.c_str(), member.c_str()) == TRUE) {
          return spec.category;
        }
      }
    }
    return std::nullopt;
  }

  std::vector<std::string> scopeTypes(std::string_view contentType, const std::string& desktopId) {
    const std::optional<Category> kind = kindOf(contentType);
    if (!kind) {
      return {std::string(contentType)};
    }
    // Unlike a Settings pick, a file's pick skips the kind's key the app does not declare: a page opened in an
    // editor must not make the editor the web browser.
    const std::string declared = declaredTypesOf(desktopId);
    const std::vector<std::string> declaredList = splitMimeList(declared);
    std::vector<std::string> types{std::string(contentType)};
    for (std::string& type : pickedTypes(*kind, declared)) {
      const bool declares = std::ranges::any_of(declaredList, [&](const std::string& d) { return sameType(d, type); });
      if (declares && !std::ranges::any_of(types, [&](const std::string& have) { return sameType(have, type); })) {
        types.push_back(std::move(type));
      }
    }
    return types;
  }

  void setDefaultFor(std::string_view contentType, const std::string& desktopId, SetDefaultDone done) {
    writeUserDefaults(scopeTypes(contentType, desktopId), desktopId, std::move(done));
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

  std::string currentDefault(const std::filesystem::path& path, Category category) {
    const std::vector<std::string> ids = defaultIds(path, category);
    return ids.empty() ? std::string() : ids.front();
  }

  std::string defaultFor(std::string_view contentType) {
    if (contentType.empty()) {
      return {};
    }
    // The user's lists rank first in GIO too (<desktop>-mimeapps.list, then mimeapps.list), but GIO reads them
    // again only after its file monitor fires: a pick just written (or still queued) must show at once.
    std::vector<std::string> prefixes = currentDesktopPrefixes();
    prefixes.emplace_back();
    for (const std::string& prefix : prefixes) {
      for (const std::string& id : defaultIdsForType(configHome() / (prefix + "mimeapps.list"), contentType)) {
        if (const GObjectPtr<GDesktopAppInfo> installed(g_desktop_app_info_new(id.c_str())); installed) {
          return id;
        }
      }
    }
    const GObjectPtr<GAppInfo> info(g_app_info_get_default_for_type(std::string(contentType).c_str(), FALSE));
    const char* id = info ? g_app_info_get_id(info.get()) : nullptr;
    return id != nullptr ? id : "";
  }

  std::vector<Handler> handlersFor(std::string_view contentType) {
    std::vector<Handler> handlers;
    if (contentType.empty()) {
      return handlers;
    }
    const std::string type(contentType);
    const std::string defaultId = defaultFor(contentType);

    std::vector<GObjectPtr<GAppInfo>> infos;
    if (!defaultId.empty()) {
      if (GDesktopAppInfo* info = g_desktop_app_info_new(defaultId.c_str())) {
        infos.emplace_back(G_APP_INFO(info));
      }
    }
    for (GList* (*list)(const gchar*) : {g_app_info_get_recommended_for_type, g_app_info_get_fallback_for_type}) {
      GList* apps = list(type.c_str());
      for (GList* node = apps; node != nullptr; node = node->next) {
        infos.emplace_back(G_APP_INFO(node->data));
      }
      g_list_free(apps);
    }

    std::vector<std::string> seenNames;
    for (const GObjectPtr<GAppInfo>& info : infos) {
      const char* id = g_app_info_get_id(info.get());
      const char* name = g_app_info_get_display_name(info.get());
      if (id == nullptr || name == nullptr || !g_app_info_should_show(info.get())) {
        continue;
      }
      std::string folded = StringUtils::foldForSearch(name);
      if (std::ranges::contains(seenNames, folded)) {
        continue;
      }
      seenNames.push_back(std::move(folded));
      handlers.push_back(Handler{id, name, genericNameOf(info.get()), id == defaultId});
    }
    return handlers;
  }

  std::string extensionOf(std::string_view mimeType) {
    const std::string canonical = unalias(mimeType);
    {
      static std::mutex mutex;
      static std::unordered_map<std::string, std::string> fromXml;
      const std::scoped_lock lock(mutex);
      auto [it, inserted] = fromXml.try_emplace(canonical);
      if (inserted) {
        it->second = firstXmlExtension(canonical);
      }
      if (!it->second.empty()) {
        return it->second;
      }
    }
    const auto& extensions = mimeFiles().extensions;
    if (const auto it = extensions.find(std::string(mimeType)); it != extensions.end()) {
      return it->second.extension;
    }
    if (const auto it = extensions.find(unalias(mimeType)); it != extensions.end()) {
      return it->second.extension;
    }
    return {};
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
    andromeda::writeFileAsync(path, std::move(text), writeThroughSymlink, std::move(done));
    return true;
  }

} // namespace default_apps
