#include "app_catalog/desktop_entry.h"

#include "core/freedesktop_key_file.h"
#include "core/files/directory_watcher.h"
#include "core/log.h"
#include "core/shared_worker.h"
#include "i18n/language_tag.h"
#include "protocols/xdg_dirs.h"
#include "util/executable_lookup.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gio/gio.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace {

  constexpr Logger kLog("desktop_entry");

  bool isUserDesktopEntry(const fs::path& filepath) {
    fs::path dataHome;
    if (const std::string configured = xdg::dataHome(); !configured.empty()) {
      dataHome = configured;
    } else {
      return false;
    }

    const fs::path applications = (dataHome / "applications").lexically_normal();
    const fs::path normalized = filepath.lexically_normal();
    const auto mismatch = std::ranges::mismatch(applications, normalized);
    return mismatch.in1 == applications.end();
  }

  fs::path resolveExecutable(std::string_view executable) {
    fs::path path(executable);
    if (path.has_parent_path()) {
      return path;
    }

    const char* pathEnv = std::getenv("PATH");
    if (pathEnv == nullptr || pathEnv[0] == '\0') {
      return {};
    }

    const std::string_view searchPath(pathEnv);
    std::size_t start = 0;
    while (start <= searchPath.size()) {
      const std::size_t end = searchPath.find(':', start);
      const std::string_view directory =
          end == std::string_view::npos ? searchPath.substr(start) : searchPath.substr(start, end - start);
      const fs::path candidate = directory.empty() ? path : fs::path(directory) / path;
      std::error_code ec;
      if (::access(candidate.c_str(), X_OK) == 0 && fs::is_regular_file(candidate, ec)) {
        return candidate;
      }
      if (end == std::string_view::npos) {
        break;
      }
      start = end + 1;
    }
    return {};
  }

  bool executableIsAppImage(std::string_view exec, bool resolveFromPath) {
    const auto start = exec.find_first_not_of(' ');
    if (start == std::string_view::npos) {
      return false;
    }

    const char quote = exec[start] == '"' ? '"' : '\0';
    const std::size_t executableStart = start + (quote == '\0' ? 0 : 1);
    const std::size_t executableEnd =
        quote == '\0' ? exec.find(' ', executableStart) : exec.find(quote, executableStart);
    const fs::path executable(exec.substr(
        executableStart,
        executableEnd == std::string_view::npos ? std::string_view::npos : executableEnd - executableStart
    ));
    if (StringUtils::toLower(executable.extension().string()) == ".appimage") {
      return true;
    }

    const fs::path resolved = executable.has_parent_path()
        ? executable
        : (resolveFromPath ? resolveExecutable(executable.string()) : fs::path{});
    std::ifstream file(resolved, std::ios::binary);
    std::array<char, 10> header{};
    if (!file.read(header.data(), static_cast<std::streamsize>(header.size()))) {
      return false;
    }
    // AppImage reserves these two ELF identification bytes for its format marker.
    return header[0] == '\x7F'
        && header[1] == 'E'
        && header[2] == 'L'
        && header[3] == 'F'
        && header[8] == 'A'
        && header[9] == 'I';
  }

  DesktopEntryOrigin detectOrigin(const fs::path& filepath, bool appImage) {
    const std::string path = filepath.lexically_normal().string();
    if (path.contains("/flatpak/") && path.contains("/exports/share/applications/")) {
      return DesktopEntryOrigin::Flatpak;
    }
    if (path.contains("/snap/") || path.contains("/snapd/desktop/applications/")) {
      return DesktopEntryOrigin::Snap;
    }
    if (path.contains("/nix/store/")) {
      return DesktopEntryOrigin::Nix;
    }
    if (appImage) {
      return DesktopEntryOrigin::AppImage;
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      const std::string userApplications = std::string(home) + "/.local/share/applications/";
      if (path.starts_with(userApplications)) {
        return DesktopEntryOrigin::User;
      }
    }
    return DesktopEntryOrigin::System;
  }

  bool parseDesktopBool(std::string_view value) {
    const std::string lower = StringUtils::toLower(value);
    return lower == "true" || lower == "1" || lower == "yes";
  }

  void splitMultipleDesktopStrings(std::vector<std::string>& parsedValues, std::string_view fullValue) {
    std::size_t start = 0;
    while (start < fullValue.size()) {
      const auto delimiter = fullValue.find(';', start);
      const auto token =
          (delimiter == std::string_view::npos) ? fullValue.substr(start) : fullValue.substr(start, delimiter - start);
      if (!token.empty()) {
        parsedValues.emplace_back(token);
      }
      if (delimiter == std::string_view::npos) {
        break;
      }
      start = delimiter + 1;
    }
  }

  bool
  shouldShowOnCurrentDesktop(const std::vector<std::string>& onlyShowIn, const std::vector<std::string>& notShowIn) {
    const auto visibleByDefault = onlyShowIn.empty();
    const char* currentDesktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (currentDesktop == nullptr || currentDesktop[0] == '\0') {
      return visibleByDefault;
    }
    std::string_view desktops(currentDesktop);
    std::size_t start = 0;
    while (start <= desktops.size()) {
      const auto delimiter = desktops.find(':', start);
      const auto token =
          (delimiter == std::string_view::npos) ? desktops.substr(start) : desktops.substr(start, delimiter - start);
      if (!token.empty()) {
        if (std::ranges::find(onlyShowIn, token) != onlyShowIn.end()) {
          return true;
        }

        if (std::ranges::find(notShowIn, token) != notShowIn.end()) {
          return false;
        }
      }
      if (delimiter == std::string_view::npos) {
        break;
      }
      start = delimiter + 1;
    }
    return visibleByDefault;
  }

  using LocalizedValues = std::unordered_map<std::string, std::string>;

  struct LocalizedAssignment {
    std::string_view key;
    std::string locale;
    std::string_view value;
  };

  std::string normalizeDesktopLocale(std::string_view rawLocale) {
    const auto modifierStart = rawLocale.find('@');
    const std::string_view base = rawLocale.substr(0, modifierStart);
    std::string locale = i18n::detail::normalizeLanguageTag(base);
    if (locale.empty() || modifierStart == std::string_view::npos) {
      return locale;
    }

    const std::string_view modifier = rawLocale.substr(modifierStart + 1);
    if (modifier.empty()) {
      return {};
    }
    locale += '@';
    for (const unsigned char character : modifier) {
      locale += static_cast<char>(std::tolower(character));
    }
    return locale;
  }

  std::optional<LocalizedAssignment> parseLocalizedAssignment(std::string_view fullKey, std::string_view value) {
    const auto bracket = fullKey.find('[');
    if (bracket == std::string_view::npos || bracket == 0 || fullKey.back() != ']') {
      return std::nullopt;
    }

    const std::string_view rawLocale = fullKey.substr(bracket + 1, fullKey.size() - bracket - 2);
    std::string locale = normalizeDesktopLocale(rawLocale);
    if (locale.empty()) {
      return std::nullopt;
    }

    return LocalizedAssignment{
        .key = fullKey.substr(0, bracket),
        .locale = std::move(locale),
        .value = value,
    };
  }

  std::string localizedValue(std::string_view language, const LocalizedValues& values, std::string_view defaultValue) {
    for (const std::string& candidate : i18n::detail::catalogLanguageCandidates(language)) {
      if (const auto it = values.find(candidate); it != values.end()) {
        return it->second;
      }
    }
    return std::string(defaultValue);
  }

  void parseDesktopFile(const fs::path& filepath, std::string_view language, std::vector<DesktopEntry>& entries) {
    const auto parsed = freedesktop::parseKeyFile(filepath);
    if (!parsed) {
      kLog.debug("failed to read desktop entry file '{}': {}", filepath.string(), parsed.error().message);
      return;
    }
    const freedesktop::KeyFile::Section* group = parsed->file.section("Desktop Entry");
    if (group == nullptr) {
      return;
    }

    DesktopEntry entry;
    entry.path = filepath.string();
    entry.id = filepath.stem().string();

    LocalizedValues localizedNames;
    LocalizedValues localizedGenericNames;
    LocalizedValues localizedComments;
    LocalizedValues localizedKeywords;
    std::string type;
    std::string tryExec;
    bool hasAppImageVersion = false;
    bool appImageIntegrationDisabled = false;
    std::vector<std::string> onlyShowIn;
    std::vector<std::string> notShowIn;
    std::vector<std::string> actionOrder;

    for (const auto& [keyString, valueString] : *group) {
      const std::string_view key = keyString;
      const std::string_view value = valueString;
      if (const auto localized = parseLocalizedAssignment(key, value)) {
        LocalizedValues* values = nullptr;
        if (localized->key == "Name") {
          values = &localizedNames;
        } else if (localized->key == "GenericName") {
          values = &localizedGenericNames;
        } else if (localized->key == "Comment") {
          values = &localizedComments;
        } else if (localized->key == "Keywords") {
          values = &localizedKeywords;
        }
        if (values != nullptr) {
          values->insert_or_assign(localized->locale, localized->value);
        }
        continue;
      }
      if (key == "Type") {
        type = std::string(value);
      } else if (key == "Name") {
        entry.name = std::string(value);
      } else if (key == "GenericName") {
        entry.genericName = std::string(value);
      } else if (key == "Comment") {
        entry.comment = std::string(value);
      } else if (key == "Exec") {
        entry.exec = std::string(value);
      } else if (key == "TryExec") {
        tryExec = std::string(value);
      } else if (key == "Icon") {
        entry.icon = std::string(value);
      } else if (key == "Categories") {
        entry.categories = std::string(value);
      } else if (key == "MimeType") {
        entry.mimeTypes = std::string(value);
      } else if (key == "Keywords") {
        entry.keywords = std::string(value);
      } else if (key == "StartupWMClass") {
        entry.startupWmClass = std::string(value);
      } else if (key == "NoDisplay") {
        entry.noDisplay = parseDesktopBool(value);
      } else if (key == "Hidden") {
        entry.hidden = parseDesktopBool(value);
      } else if (key == "Path") {
        entry.workingDir = std::string(value);
      } else if (key == "Terminal") {
        entry.terminal = parseDesktopBool(value);
      } else if (key == "DBusActivatable") {
        entry.dbusActivatable = parseDesktopBool(value);
      } else if (key == "PrefersNonDefaultGPU" || key == "X-KDE-RunOnDiscreteGpu") {
        entry.prefersFastGraphics = entry.prefersFastGraphics || parseDesktopBool(value);
      } else if (key == "OnlyShowIn") {
        splitMultipleDesktopStrings(onlyShowIn, value);
      } else if (key == "NotShowIn") {
        splitMultipleDesktopStrings(notShowIn, value);
      } else if (key == "Actions") {
        splitMultipleDesktopStrings(actionOrder, value);
      } else if (key == "X-AppImage-Integrate") {
        appImageIntegrationDisabled = !parseDesktopBool(value);
      } else if (key == "X-AppImage-Version") {
        hasAppImageVersion = !value.empty();
      }
    }

    if (type != "Application"
        || entry.hidden
        || entry.name.empty()
        || !shouldShowOnCurrentDesktop(onlyShowIn, notShowIn)
        // The entry stayed behind and its program is gone: opening it could only fail.
        || (!tryExec.empty() && !executableExists(tryExec))) {
      return;
    }

     entry.dbusActivatable = entry.dbusActivatable && g_application_id_is_valid(entry.id.c_str());
    const std::string defaultName = entry.name;
    entry.name = localizedValue(language, localizedNames, entry.name);
    entry.genericName = localizedValue(language, localizedGenericNames, entry.genericName);
    entry.comment = localizedValue(language, localizedComments, entry.comment);
    entry.keywords = localizedValue(language, localizedKeywords, entry.keywords);

    entry.localizedNamesLower.reserve(localizedNames.size() + 1);
    auto appendNameAlias = [&](std::string_view name) {
      const std::string lower = StringUtils::toLower(name);
      if (!lower.empty()
          && lower != StringUtils::toLower(entry.name)
          && !std::ranges::contains(entry.localizedNamesLower, lower)) {
        entry.localizedNamesLower.push_back(lower);
      }
    };
    appendNameAlias(defaultName);
    for (const auto& [_, name] : localizedNames) {
      appendNameAlias(name);
    }

    // Pre-lowercase for matching
    entry.nameLower = StringUtils::toLower(entry.name);
    entry.genericNameLower = StringUtils::toLower(entry.genericName);
    entry.keywordsLower = StringUtils::toLower(entry.keywords);
    entry.categoriesLower = StringUtils::toLower(entry.categories);
    entry.startupWmClassLower = StringUtils::toLower(entry.startupWmClass);
    entry.idLower = StringUtils::toLower(entry.id);
    entry.execLower = StringUtils::toLower(entry.exec);
    const bool appImage = !appImageIntegrationDisabled
        && (hasAppImageVersion || executableIsAppImage(entry.exec, isUserDesktopEntry(filepath)));
    entry.origin = detectOrigin(filepath, appImage);

    // D-Bus-activatable actions may omit Exec.
    for (const auto& id : actionOrder) {
      const freedesktop::KeyFile::Section* action = parsed->file.section("Desktop Action " + id);
      if (action == nullptr) {
        continue;
      }
      std::string name;
      std::string exec;
      LocalizedValues localizedActionNames;
      for (const auto& [key, value] : *action) {
        if (const auto localized = parseLocalizedAssignment(key, value); localized && localized->key == "Name") {
          localizedActionNames.insert_or_assign(localized->locale, localized->value);
        } else if (key == "Name") {
          name = value;
        } else if (key == "Exec") {
          exec = value;
        }
      }
      name = localizedValue(language, localizedActionNames, name);
      if (name.empty() || (exec.empty() && !entry.dbusActivatable)) {
        continue;
      }
      entry.actions.push_back(
          DesktopAction{
              .id = id,
              .name = name,
              .exec = exec,
              .nameLower = StringUtils::toLower(name),
              .execLower = StringUtils::toLower(exec),
          }
      );
    }

    entries.push_back(std::move(entry));
  }

  std::vector<std::string> xdgDataDirs() {
    std::vector<std::string> dirs;
    std::unordered_set<std::string> seen;

    auto appendDir = [&](std::string dir) {
      if (dir.empty()) {
        return;
      }
      if (seen.insert(dir).second) {
        dirs.push_back(std::move(dir));
      }
    };

    appendDir(xdg::dataHome());
    for (std::string dir : xdg::dataDirs()) {
      appendDir(std::move(dir));
    }

    // Keep canonical system directories as a safety net for partial env setups.
    appendDir("/usr/local/share");
    appendDir("/usr/share");

    return dirs;
  }

  // Scans every applications directory. When `visitedDirs` is set, it receives each real directory the scan walked and
  // each applications directory that does not exist yet, so the cache watches exactly what was scanned.
  std::vector<DesktopEntry> scanApplicationDirectories(std::string_view language, std::vector<fs::path>* visitedDirs) {
    std::vector<DesktopEntry> entries;

    // Track seen IDs to deduplicate (first occurrence wins per XDG spec).
    // Hidden/NoDisplay files still claim their ID so user-local overrides can
    // suppress lower-priority system entries.
    std::unordered_set<std::string> seenIds;

    for (const auto& dataDir : xdgDataDirs()) {
      const fs::path appDir = fs::path(dataDir) / "applications";
      if (visitedDirs != nullptr) {
        visitedDirs->push_back(appDir);
      }
      std::error_code ec;
      if (!fs::is_directory(appDir, ec)) {
        continue;
      }

      FileUtils::walkDirectoryTree(
          appDir,
          [visitedDirs](const fs::directory_entry& dir) {
            if (visitedDirs != nullptr) {
              visitedDirs->push_back(dir.path());
            }
            return true;
          },
          [&](const fs::directory_entry& file) {
            std::error_code typeEc;
            if (!file.is_regular_file(typeEc) || typeEc || file.path().extension() != ".desktop") {
              return;
            }
            if (!seenIds.insert(file.path().stem().string()).second) {
              return;
            }
            parseDesktopFile(file.path(), language, entries);
          }
      );
    }

    // A copy of an entry the desktop has renamed (one the user made or edited) would show the app twice and start it by a
    // command that may be gone.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kRenamed{{
        {"dev.noctalia.Noctalia", "dev.andromeda.Settings"},
        {"dev.noctalia.Noctalia.Annotator", "dev.andromeda.Annotator"},
    }};
    for (const auto& [old, current] : kRenamed) {
      if (seenIds.contains(std::string(current))) {
        std::erase_if(entries, [&](const DesktopEntry& entry) { return entry.id == old; });
      }
    }

    // Collate lowercased names so ordering follows LC_COLLATE and stays case-insensitive under the C locale.
    std::ranges::sort(entries, [](const DesktopEntry& a, const DesktopEntry& b) {
      return std::strcoll(a.nameLower.c_str(), b.nameLower.c_str()) < 0;
    });

    return entries;
  }

  class DesktopEntryCache {
  public:
    DesktopEntryCache() = default;

    ~DesktopEntryCache() { clearWatches(); }

    const std::vector<DesktopEntry>& entries() {
      refreshIfNeeded();
      return *m_entries;
    }

    const std::vector<DesktopEntry>& windowEntries() {
      refreshIfNeeded();
      return *m_windowEntries;
    }

    // Worker-thread-safe shared snapshot. Deliberately non-refreshing:
    // freshness stays driven by the main thread's poll/reload path; this only
    // synchronizes against the reload swap.
    std::shared_ptr<const std::vector<DesktopEntry>> entriesSnapshot() const {
      std::scoped_lock lock(m_entriesMutex);
      return m_entries;
    }

    std::uint64_t version() {
      refreshIfNeeded();
      return m_version;
    }

    // The cache follows changes only while it has a watcher; null drops every watch first.
    void setWatcher(DirectoryWatcher* dirs) {
      clearWatches();
      m_dirs = dirs;
      m_dirty = m_dirty || dirs != nullptr;
    }

    void checkSourcesChanged() {
      if (computeSourceSignature() != m_sourceSignature) {
        kLog.debug("desktop entry source signature changed; marking cache dirty");
        m_dirty = true;
      }
    }

    void onDirectoryEvent(const std::string& dir, DirectoryWatcher::Event event) {
      if (event == DirectoryWatcher::Event::Gone) {
        if (const auto it = m_watches.find(dir); it != m_watches.end()) {
          m_dirs->unwatch(it->second);
          m_watches.erase(it);
        }
      }
      kLog.debug("desktop entry directory {} changed; marking cache dirty", dir);
      m_dirty = true;
      // Rescan now, off the main thread, so the next keystroke already finds the new entries.
      refreshIfNeeded();
    }

    void setLanguage(std::string_view language) {
      const std::string normalized = i18n::detail::normalizeLanguageTag(language);
      if (normalized == m_language) {
        return;
      }
      m_language = normalized;
      m_dirty = true;
    }

  private:
    struct Scan {
      std::shared_ptr<const std::vector<DesktopEntry>> entries;
      std::shared_ptr<const std::vector<DesktopEntry>> windowEntries;
      std::vector<fs::path> dirs;
    };

    // The first load scans in place (callers need the list); later rescans run on the SharedWorker while callers keep
    // the previous list, which is swapped in on the main loop.
    void refreshIfNeeded() {
      if (!m_dirty || m_scanning) {
        return;
      }

      // Snapshot sources before scanning; a change during the scan keeps the cache dirty.
      m_sourceSignature = computeSourceSignature();
      m_dirty = false;
      const auto scan = [language = m_language] {
        Scan out;
        auto all = scanApplicationDirectories(language, &out.dirs);
        std::vector<DesktopEntry> listed;
        listed.reserve(all.size());
        std::ranges::copy_if(all, std::back_inserter(listed), [](const DesktopEntry& e) { return !e.noDisplay; });
        out.entries = std::make_shared<const std::vector<DesktopEntry>>(std::move(listed));
        out.windowEntries = std::make_shared<const std::vector<DesktopEntry>>(std::move(all));
        return out;
      };
      if (m_version == 0) {
        adopt(scan());
        return;
      }
      m_scanning = true;
      SharedWorker::instance().post<Scan>(m_alive, scan, [this](Scan result) {
        m_scanning = false;
        adopt(std::move(result));
        refreshIfNeeded();
      });
    }

    void adopt(Scan scan) {
      {
        std::scoped_lock lock(m_entriesMutex);
        m_entries = std::move(scan.entries);
      }
      m_windowEntries = std::move(scan.windowEntries);
      rebuildWatches(scan.dirs);
      m_dirty = m_dirty || computeSourceSignature() != m_sourceSignature;
      ++m_version;
      kLog.debug("refreshed desktop entries: {} apps (version {})", m_entries->size(), m_version);
    }

    // Signature of the resolved application source directories: canonical path
    // plus device/inode/mtime. The canonical path and inode change when a Nix
    // profile generation is swapped; the directory mtime changes when entries
    // are added or removed in place.
    std::string computeSourceSignature() const {
      std::string sig;
      const char* currentDesktop = std::getenv("XDG_CURRENT_DESKTOP");
      sig += "xdg_current_desktop=";
      sig += (currentDesktop != nullptr && currentDesktop[0] != '\0') ? currentDesktop : "<unset>";
      sig += '\n';

      for (const auto& dataDir : xdgDataDirs()) {
        const fs::path appDir = fs::path(dataDir) / "applications";
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(appDir, ec);
        const std::string path = ec ? appDir.string() : resolved.string();

        sig += path;
        struct ::stat st{};
        if (::stat(path.c_str(), &st) == 0) {
          sig += ':';
          sig += std::to_string(static_cast<unsigned long long>(st.st_dev));
          sig += ':';
          sig += std::to_string(static_cast<unsigned long long>(st.st_ino));
          sig += ':';
          sig += std::to_string(static_cast<long long>(st.st_mtim.tv_sec));
          sig += ':';
          sig += std::to_string(static_cast<long long>(st.st_mtim.tv_nsec));
        } else {
          sig += ":missing";
        }
        sig += '\n';
      }
      return sig;
    }

    void clearWatches() {
      for (const auto& [dir, id] : m_watches) {
        m_dirs->unwatch(id);
      }
      m_watches.clear();
    }

    // A directory still watched keeps its watch, so a refresh queues nothing for it; only directories the scan no
    // longer visited are unwatched.
    void rebuildWatches(const std::vector<fs::path>& dirs) {
      if (m_dirs == nullptr) {
        return;
      }
      std::unordered_map<std::string, DirectoryWatcher::WatchId> watches;
      for (const auto& path : dirs) {
        const std::string dir = path.string();
        if (const auto kept = m_watches.find(dir); kept != m_watches.end()) {
          watches.emplace(dir, kept->second);
          m_watches.erase(kept);
          continue;
        }
        // A new account has no applications directory of its own, and Flatpak makes one with the first app: wait for it.
        std::error_code ec;
        const auto follow = fs::is_directory(path, ec) ? DirectoryWatcher::Follow::Inode : DirectoryWatcher::Follow::Path;
        const auto id = m_dirs->watch(
            path,
            [this, dir](DirectoryWatcher::Event event, const std::string&, const std::string&) {
              onDirectoryEvent(dir, event);
            },
            follow
        );
        if (id < 0) {
          kLog.warn("failed to watch desktop entry directory '{}'", dir);
          continue;
        }
        watches.emplace(dir, id);
      }
      clearWatches();
      m_watches = std::move(watches);
    }

    std::shared_ptr<const std::vector<DesktopEntry>> m_entries = std::make_shared<std::vector<DesktopEntry>>();
    std::shared_ptr<const std::vector<DesktopEntry>> m_windowEntries = std::make_shared<std::vector<DesktopEntry>>();
    mutable std::mutex m_entriesMutex; // guards the m_entries swap against entriesSnapshot() readers
    std::uint64_t m_version = 0;
    DirectoryWatcher* m_dirs = nullptr;
    bool m_dirty = true;
    bool m_scanning = false;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
    std::unordered_map<std::string, DirectoryWatcher::WatchId> m_watches; // by directory
    std::string m_sourceSignature;
    std::string m_language;
  };

  DesktopEntryCache& cache() {
    static DesktopEntryCache instance;
    return instance;
  }

} // namespace

std::optional<DesktopEntry> loadDesktopFile(const std::filesystem::path& path, std::string_view language) {
  std::vector<DesktopEntry> entries;
  parseDesktopFile(path, language, entries);
  if (entries.empty()) {
    return std::nullopt;
  }
  return std::move(entries.front());
}

std::vector<DesktopEntry> scanDesktopEntries(std::string_view language) {
  return scanApplicationDirectories(language, nullptr);
}

const std::vector<DesktopEntry>& desktopEntries() { return cache().entries(); }

const std::vector<DesktopEntry>& windowDesktopEntries() { return cache().windowEntries(); }

std::shared_ptr<const std::vector<DesktopEntry>> desktopEntriesSnapshot() { return cache().entriesSnapshot(); }

std::uint64_t desktopEntriesVersion() { return cache().version(); }

void setDesktopEntryLanguage(std::string_view language) { cache().setLanguage(language); }

DesktopEntryWatch::DesktopEntryWatch(DirectoryWatcher& dirs) {
  cache().setWatcher(&dirs);
  cache().entries();
}

DesktopEntryWatch::~DesktopEntryWatch() { cache().setWatcher(nullptr); }

void refreshDesktopEntriesIfSourcesChanged() { cache().checkSourcesChanged(); }
