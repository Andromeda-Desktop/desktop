#include "launcher/files_provider.h"

#include "clipboard/clipboard_service.h"
#include "core/blocking_pool.h"
#include "core/freedesktop_thumbnails.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "launcher/typed_path.h"
#include "dbus/preview/quick_look_client.h"
#include "net/uri.h"
#include "net/url_open.h"
#include "shell/panel/panel_manager.h"
#include "system/default_apps.h"
#include "system/launch_context.h"
#include "system/open_terminal_here.h"
#include "util/string_utils.h"

#include <mutex>
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <glib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <functional>
#include <limits>

namespace {

  constexpr Logger kLog("files");
  // docs/search.md debounce for async providers: longer than key repeat (25/s = 40 ms), short enough to feel instant.
  constexpr auto kTypingDebounce = std::chrono::milliseconds(60);

  bool isImage(std::string_view path) {
    constexpr std::array<std::string_view, 9> kImages = {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".svg", ".jxl", ".avif"};
    std::string lower(path.substr(path.size() > 6 ? path.size() - 6 : 0));
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::ranges::any_of(kImages, [&](std::string_view ext) { return lower.ends_with(ext); });
  }

  // A folder as the user reads it: the home folder as "~".
  std::string displayPath(std::string folder) {
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
      const std::string_view h(home);
      if (folder == h) {
        return "~";
      }
      if (folder.starts_with(h) && folder.size() > h.size() && folder[h.size()] == '/') {
        return "~" + folder.substr(h.size());
      }
    }
    return folder;
  }

  std::string displayFolder(const std::string& path) {
    return displayPath(std::filesystem::path(path).parent_path().string());
  }

  enum class PathKind : std::uint8_t { File, Folder, Repo };

  // A repo row opens a terminal there; the others open with their default app.
  constexpr std::string_view kRepoPresentation = "repo";

  // The kind letter of an index row (indexer/src/query_server.h); an unknown letter is a file.
  PathKind pathKindOf(char letter) {
    switch (letter) {
      case 'd':
        return PathKind::Folder;
      case 'r':
        return PathKind::Repo;
      default:
        return PathKind::File;
    }
  }

  // One row for a path: name, "~/folder", its glyph, and the picture when it is one (thumbnails come later).
  LauncherResult fileResult(const std::string& path, PathKind kind) {
    LauncherResult r;
    r.id = path;
    r.title = path == "/" ? path : std::filesystem::path(path).filename().string();
    r.subtitle = displayFolder(path);
    switch (kind) {
      case PathKind::File:
        r.glyphName = "file";
        r.presentation = "file";
        if (isImage(path)) {
          r.iconPath = path;
          r.presentation = "file-image";
        }
        break;
      case PathKind::Folder:
        r.glyphName = "folder";
        r.presentation = "folder";
        break;
      case PathKind::Repo:
        r.glyphName = "git-branch";
        r.presentation = kRepoPresentation;
        break;
    }
    return r;
  }

  bool isFolder(const LauncherResult& r) { return r.presentation == "folder" || r.presentation == kRepoPresentation; }

  // The type by name only: a menu must not wait for a slow disk.
  std::string contentTypeOf(const LauncherResult& r) {
    if (isFolder(r)) {
      return "inode/directory";
    }
    gchar* type = g_content_type_guess(r.title.c_str(), nullptr, 0, nullptr);
    std::string out = type != nullptr ? type : "";
    g_free(type);
    return out;
  }

  // True when the mount that holds the path is a network or user-space filesystem, read without touching the path.
  bool onNetwork(std::string_view path) {
    std::ifstream mounts("/proc/self/mountinfo");
    std::size_t longest = 0;
    bool network = false;
    for (std::string line; std::getline(mounts, line);) {
      // "36 35 98:0 /root /mount/point options ... - type source options", with a space in a name as \040.
      std::istringstream fields(line);
      std::string skip;
      std::string point;
      fields >> skip >> skip >> skip >> skip >> point;
      for (std::size_t at = 0; (at = point.find("\\040", at)) != std::string::npos; ++at) {
        point.replace(at, 4, " ");
      }
      const std::size_t dash = line.find(" - ");
      const bool holds = path.starts_with(point) && (point == "/" || path.size() == point.size() || path[point.size()] == '/');
      if (point.empty() || dash == std::string::npos || !holds || point.size() < longest) {
        continue;
      }
      longest = point.size();
      const std::string_view type = std::string_view(line).substr(dash + 3);
      network = std::ranges::any_of(std::array{"nfs", "cifs", "smb", "fuse", "9p", "afs", "ceph"},
                                    [&](std::string_view t) { return type.starts_with(t) && !type.starts_with("fuseblk"); });
    }
    return network;
  }

  void openWith(const std::string& desktopId, const std::string& path, const std::string& token) {
    GDesktopAppInfo* app = g_desktop_app_info_new(desktopId.c_str());
    if (app == nullptr) {
      return;
    }
    GList* files = g_list_append(nullptr, g_file_new_for_path(path.c_str()));
    GError* error = nullptr;
    const app_launch::Context context = app_launch::context(token);
    if (!g_app_info_launch(G_APP_INFO(app), files, context.get(), &error)) {
      kLog.warn("open with {} failed: {}", desktopId, error != nullptr ? error->message : "");
      g_clear_error(&error);
    }
    g_list_free_full(files, g_object_unref);
    g_object_unref(app);
  }

  // The shared GTK/Qt recent-files list (Files > Recents), local paths, newest use (else change) first.
  std::vector<FilesProvider::RecentEntry> readRecentPaths(const std::string& file) {
    std::vector<FilesProvider::RecentEntry> byUse;
    GBookmarkFile* bookmarks = g_bookmark_file_new();
    if (g_bookmark_file_load_from_file(bookmarks, file.c_str(), nullptr)) {
      gsize count = 0;
      gchar** uris = g_bookmark_file_get_uris(bookmarks, &count);
      for (gsize i = 0; i < count; ++i) {
        GDateTime* when = g_bookmark_file_get_visited_date_time(bookmarks, uris[i], nullptr);
        if (when == nullptr) {
          when = g_bookmark_file_get_modified_date_time(bookmarks, uris[i], nullptr);
        }
        if (auto path = uri::pathFromFileUri(uris[i])) {
          byUse.emplace_back(when != nullptr ? g_date_time_to_unix(when) : 0, std::move(*path));
        }
      }
      g_strfreev(uris);
      std::ranges::stable_sort(byUse, std::greater<>{}, &std::pair<gint64, std::string>::first);
    }
    g_bookmark_file_free(bookmarks);
    return byUse;
  }

} // namespace

std::shared_ptr<const std::vector<FilesProvider::RecentEntry>> FilesProvider::recentEntries() {
  namespace fs = std::filesystem;
  static std::mutex mutex;
  static fs::path cachedPath;
  static fs::file_time_type modified;
  static std::shared_ptr<const std::vector<RecentEntry>> rows;
  const auto path = fs::path(g_get_user_data_dir()) / "recently-used.xbel";
  const std::lock_guard lock(mutex);
  std::error_code ec;
  const auto current = fs::last_write_time(path, ec);
  if (ec) return std::make_shared<const std::vector<RecentEntry>>();
  if (!rows || current != modified || cachedPath != path) {
    rows = std::make_shared<const std::vector<RecentEntry>>(readRecentPaths(path.string()));
    cachedPath = path;
    modified = current;
  }
  return rows;
}

FilesProvider::FilesProvider(ClipboardService* clipboard, SessionBus* bus)
    : m_clipboard(clipboard), m_bus(bus), m_fileManager(bus) {}

FilesProvider::~FilesProvider() { disconnect(); }

std::string FilesProvider::displayName() const { return i18n::tr("launcher.files.title"); }

void FilesProvider::disconnect() const {
  m_client.close();
  m_queries.clear();
  m_requested.reset();
  m_loading = false;
  m_debounce.stop();
}

void FilesProvider::withThumbnails(std::vector<LauncherResult>& results) const {
  std::vector<std::string> missing;
  for (LauncherResult& r : results) {
    if (r.presentation != "file") {
      continue;
    }
    const auto [it, added] = m_thumbnails.try_emplace(r.id);
    if (added) {
      missing.push_back(r.id);
    } else if (it->second.has_value() && !it->second->empty()) {
      r.iconPath = *it->second;
      r.presentation = "file-image";
    }
  }
  if (missing.empty()) {
    return;
  }
  using Found = std::vector<std::pair<std::string, std::string>>;
  BlockingPool::instance().run<Found>(
      m_alive,
      [missing = std::move(missing)] {
        Found found;
        for (const std::string& path : missing) {
          const auto thumb = freedesktop_thumbnails::lookup(path, kThumbnailPx);
          found.emplace_back(path, thumb ? thumb->string() : std::string());
        }
        return found;
      },
      [this](Found found) {
        kLog.debug("thumbnails: {} of {} files have one", std::ranges::count_if(found, [](const auto& f) {
          return !f.second.empty();
        }), found.size());
        for (auto& [path, thumb] : found) {
          m_thumbnails[path] = std::move(thumb);
        }
        withThumbnails(m_results);
        if (m_onResultsChanged) {
          const auto changed = m_onResultsChanged;
          changed();
        }
      }
  );
}

void FilesProvider::reset() {
  m_debounce.stop();
  m_queries.cancelDesired();
  m_thumbnails.clear();
  m_requested.reset();
  m_answered.reset();
  m_results.clear();
  m_loading = false;
  m_recentRequest.cancel();
  m_textMatches.clear();
  m_passages.clear();
  m_passageWanted.reset();
}

std::optional<LauncherResult> FilesProvider::resultById(const std::string& id) const {
  if (id.starts_with('/') && onNetwork(id)) {
    // Not looked at: a server that is gone would hold up the shell.
    return fileResult(id, std::filesystem::path(id).has_extension() ? PathKind::File : PathKind::Folder);
  }
  std::error_code ec;
  const auto status = id.starts_with('/') ? std::filesystem::status(id, ec) : std::filesystem::file_status();
  if (!std::filesystem::exists(status)) {
    return std::nullopt;
  }
  const bool folder = std::filesystem::is_directory(status);
  const bool repo = folder && std::filesystem::exists(std::filesystem::path(id) / ".git", ec);
  return fileResult(id, repo ? PathKind::Repo : folder ? PathKind::Folder : PathKind::File);
}

bool FilesProvider::answersPlace(std::string_view text) const { return launcher::typedPath(text).has_value(); }

std::vector<LauncherResult> FilesProvider::query(std::string_view text) const { return request(text, false); }

std::vector<LauncherResult> FilesProvider::queryPrefixed(std::string_view text) const { return request(text, true); }

std::vector<LauncherResult> FilesProvider::request(std::string_view text, bool scoped) const {
  // The broker matches answers to the text it asked, so the raw text is the key; the daemon gets it trimmed.
  const Request key{std::string(text), scoped ? std::optional(m_scopeKind) : std::nullopt};
  std::string needle = StringUtils::trim(text);
  std::erase(needle, '\n');
  if (answersPlace(text)) {
    const bool answered = m_answered == key.first && m_answeredScope == key.second;
    m_queries.cancelDesired();
    if (answered) {
      m_recentRequest.cancel();
      m_requested.reset();
      m_loading = false;
      m_debounce.stop();
    } else if (m_requested != key) {
      m_requested = key;
      m_loading = true;
      m_debounce.stop();
      loadTypedPath(key.first);
    }
    return m_results;
  }
  m_recentRequest.cancel();
  if (scoped && needle.empty() && m_scopeKind.empty()) {
    m_queries.cancelDesired();
    m_answered = key.first;
    m_answeredScope = key.second;
    m_requested.reset();
    m_debounce.stop();
    loadRecentFiles();
    return m_results;
  }
  if (needle.size() < kMinQuery && (!scoped || m_scopeKind.empty() || !needle.empty())) {
    m_queries.cancelDesired();
    m_answered = key.first;
    m_answeredScope = key.second;
    m_requested.reset();
    m_results.clear();
    m_loading = false;
    m_debounce.stop();
    return {};
  }
  if (m_answered == key.first && m_answeredScope == key.second) {
    // Back to an answered query: an answer still on its way is for another text now.
    m_queries.cancelDesired();
    m_requested.reset();
    m_loading = false;
    m_debounce.stop();
    return m_results;
  }
  // Until the new answer arrives, the last one stays, so the section does not blink out on each keystroke.
  if (m_requested == key) {
    return m_results;
  }
  const std::string kind = scoped ? m_scopeKind : std::string();
  const int limit = scoped ? kScopedLimit : kLimit;
  m_requested = key;
  m_loading = true;
  m_debounce.start(needle.empty() ? std::chrono::milliseconds(0) : kTypingDebounce, [this, query = m_queries.begin(key, limit, kind)] {
    send(query);
  });
  return m_results;
}

void FilesProvider::loadRecentFiles() const {
  m_loading = true;
  using Recent = std::vector<std::pair<std::string, bool>>;
  BlockingPool::instance().run<Recent>(
      m_alive,
      [] {
        Recent recent;
        std::error_code ec;
        const auto entries = recentEntries();
        for (const auto& [when, path] : *entries) {
          if (recent.size() >= static_cast<std::size_t>(kScopedLimit)) {
            break;
          }
          const auto status = std::filesystem::status(path, ec);
          if (!ec && std::filesystem::exists(status)) {
            recent.emplace_back(path, std::filesystem::is_directory(status));
          }
        }
        return recent;
      },
      [this, ticket = m_recentRequest.begin()](Recent recent) {
        if (!m_recentRequest.current(ticket)) {
          return;
        }
        m_results.clear();
        for (const auto& [path, folder] : recent) {
          LauncherResult r = fileResult(path, folder ? PathKind::Folder : PathKind::File);
          r.category = i18n::tr("launcher.pill.recent");
          m_results.push_back(std::move(r));
        }
        m_loading = false;
        withThumbnails(m_results);
        if (m_onResultsChanged) {
          const auto changed = m_onResultsChanged;
          changed();
        }
      }
  );
}

void FilesProvider::loadTypedPath(const std::string& text) const {
  using Entries = std::vector<launcher::FolderEntry>;
  BlockingPool::instance().run<Entries>(
      m_alive, [typed = *launcher::typedPath(text)] { return launcher::folderEntries(typed, kScopedLimit); },
      [this, text, ticket = m_recentRequest.begin()](Entries entries) {
        if (!m_recentRequest.current(ticket) || !m_requested.has_value()) {
          return;
        }
        m_results.clear();
        m_textMatches.clear();
        // The order of the folder stands; use only moves rows that are close.
        double score = 1000.0;
        for (const auto& [path, folder, repo] : entries) {
          LauncherResult r = fileResult(path.string(), repo ? PathKind::Repo : folder ? PathKind::Folder : PathKind::File);
          r.category = displayName();
          r.score = m_results.empty() ? 1.0e6 : score--;
          m_results.push_back(std::move(r));
        }
        kLog.debug("{} rows for the path \"{}\"", m_results.size(), text);
        withThumbnails(m_results);
        m_answered = m_requested->first;
        m_answeredScope = m_requested->second;
        m_requested.reset();
        m_loading = false;
        if (m_onResultsChanged) {
          const auto changed = m_onResultsChanged;
          changed();
        }
      }
  );
}

std::string FilesProvider::previewText(const LauncherResult& result) const {
  if (!m_answered.has_value() || !m_textMatches.contains(result.id)) {
    return {};
  }
  PassageKey key{result.id, *m_answered};
  if (const auto it = m_passages.find(key); it != m_passages.end()) {
    return it->second;
  }
  m_passageWanted = std::move(key);
  askPassage();
  return {};
}

void FilesProvider::askPassage() const {
  if (m_passageAsked.has_value() || !m_passageWanted.has_value()) {
    return;
  }
  m_passageAsked = std::exchange(m_passageWanted, std::nullopt);
  if (!m_passageClient.passage(m_passageAsked->second, m_passageAsked->first)) {
    m_passageClient.close();
    m_passages.emplace(*std::exchange(m_passageAsked, std::nullopt), std::string());
  }
}

void FilesProvider::onPassage(std::string text) const {
  if (!m_passageAsked.has_value()) {
    return;
  }
  kLog.debug("the line of {}: {} bytes", std::filesystem::path(m_passageAsked->first).filename().string(), text.size());
  const bool found = !text.empty();
  m_passages.insert_or_assign(*std::exchange(m_passageAsked, std::nullopt), std::move(text));
  if (m_passageWanted.has_value() && m_passages.contains(*m_passageWanted)) {
    m_passageWanted.reset();
  }
  askPassage();
  if (found && m_onResultsChanged) {
    const auto changed = m_onResultsChanged;
    changed();
  }
}

void FilesProvider::send(FilesQueryQueue::Query query) const {
  m_queries.ready(std::move(query));
  pumpQueries();
}

void FilesProvider::pumpQueries() const {
  const auto query = m_queries.take();
  if (!query) {
    return;
  }
  // Mark active before sending; a failed write finishes exactly that generation.
  if (!m_client.query(query->limit, query->key.first, query->kind)) {
    m_client.close();
    finishQuery({});
  }
}

void FilesProvider::finishQuery(const std::vector<std::string>& rows) const {
  const auto query = m_queries.finish();
  if (query && m_queries.current(*query) && m_requested == query->key) {
    m_queries.cancelDesired();
    const std::weak_ptr<char> alive = m_alive;
    onAnswer(query->key, rows);
    if (alive.expired()) {
      return;
    }
  }
  pumpQueries();
}

void FilesProvider::doAddPollFds(std::vector<pollfd>& fds) {
  m_polledQueryFd = m_client.fd();
  m_polledQueryGeneration = m_queries.activeGeneration();
  m_polledPassageFd = m_passageClient.fd();
  if (m_polledQueryFd >= 0) {
    fds.push_back({.fd = m_polledQueryFd, .events = m_client.pollEvents(), .revents = 0});
  }
  if (m_polledPassageFd >= 0) {
    fds.push_back({.fd = m_polledPassageFd, .events = m_passageClient.pollEvents(), .revents = 0});
  }
}

void FilesProvider::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  // Use precisely this source's prepared entries. A callback can run another poll
  // pass or replace the active request before we reach the query connection.
  const auto eventsAt = [&](std::size_t i, int fd) -> short {
    return fd >= 0 && i < fds.size() && fds[i].fd == fd ? fds[i].revents : 0;
  };
  const auto queryFd = m_polledQueryFd;
  const auto queryGeneration = m_polledQueryGeneration;
  const auto passageFd = m_polledPassageFd;
  const std::weak_ptr<char> alive = m_alive;
  const short passageEvents = passageFd == m_passageClient.fd()
      ? eventsAt(startIdx + (queryFd >= 0 ? 1 : 0), passageFd) : 0;
  const short queryEvents = eventsAt(startIdx, queryFd);
  if (passageEvents != 0) {
    std::optional<std::string> line;
    const bool open = m_passageClient.dispatch(passageEvents, [&line](std::vector<std::string> rows) {
      line = rows.empty() ? std::string() : std::move(rows.front());
    });
    if (!open) {
      m_passageClient.close();
      line = line.value_or(std::string());
    }
    if (line.has_value()) {
      onPassage(std::move(*line));
      if (alive.expired()) {
        return;
      }
    }
  }
  if (queryEvents == 0 || m_client.fd() != queryFd || m_queries.activeGeneration() != queryGeneration) {
    return;
  }
  // Do not pump (or invoke the launcher callback) inside IndexClient::dispatch:
  // that call may close its socket after delivering a final complete reply.
  std::optional<std::vector<std::string>> answer;
  bool extra = false;
  const bool open = m_client.dispatch(queryEvents, [&](std::vector<std::string> rows) {
    if (answer) {
      extra = true;
    } else {
      answer = std::move(rows);
    }
  });
  if (!open || extra || (answer && !queryGeneration)) {
    m_client.close();
  }
  if (extra) {
    finishQuery({});
  } else if (answer) {
    finishQuery(*answer);
  } else if (!open) {
    // An obsolete failure must not erase a ready, debouncing or local-path query.
    finishQuery({});
  }
}

void FilesProvider::onAnswer(const Request& request, const std::vector<std::string>& rows) const {
  const auto& [text, scope] = request;
  const bool scoped = scope.has_value();
  m_results.clear();
  m_textMatches.clear();
  std::vector<std::int64_t> mtimes;
  for (const std::string_view row : rows) {
    // path \t mtime_ns \t size \t f|d|r \t n|c (name or text match)
    const std::size_t tab = row.find('\t');
    if (tab == std::string_view::npos || row.size() < 4 || row[row.size() - 2] != '\t' || row[row.size() - 4] != '\t') {
      continue;
    }
    const std::string path(row.substr(0, tab));
    if (row.back() == 'c') {
      m_textMatches.insert(path);
    }
    mtimes.push_back(std::atoll(std::string(row.substr(tab + 1)).c_str()));
    LauncherResult r = fileResult(path, pathKindOf(row[row.size() - 3]));
    r.category = displayName();
    m_results.push_back(std::move(r));
  }
  kLog.debug("{} files for \"{}\"{}{}", m_results.size(), text, scoped ? " in the Files scope" : "",
             scoped && !scope->empty() ? " kind " + *scope : std::string());
  if (scoped) {
    std::vector<std::size_t> order(m_results.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
      order[i] = i;
    }
    std::ranges::stable_sort(order, std::greater{}, [&](std::size_t i) { return mtimes[i]; });
    std::vector<LauncherResult> sorted;
    sorted.reserve(order.size());
    for (const std::size_t i : order) {
      sorted.push_back(std::move(m_results[i]));
    }
    m_results = std::move(sorted);
  } else if (!m_results.empty()) {
    LauncherResult all;
    all.id = std::string(kShowAllId);
    all.title = i18n::tr("launcher.files.show-all");
    all.glyphName = "list";
    all.presentation = "action";
    all.category = displayName();
    // Last row of the Files section, whatever the other rows score.
    all.score = std::numeric_limits<double>::lowest();
    m_results.push_back(std::move(all));
  }
  withThumbnails(m_results);
  m_answered = text;
  m_answeredScope = scope;
  m_requested.reset();
  m_loading = false;
  if (m_onResultsChanged) {
    const auto changed = m_onResultsChanged;
    changed();
  }
}

bool FilesProvider::activate(const LauncherResult& result) {
  PanelManager::instance().requestActivationToken("launcher", [id = result.id, repo = result.presentation == kRepoPresentation](const std::string& token) {
    // Without a terminal a repo opens as the folder it is.
    if (repo && openTerminalIn(id, token)) {
      return;
    }
    if (!net::openInBrowser(uri::fileUri(id), token)) {
      kLog.warn("opening {} failed", id);
    }
  });
  return true;
}

void FilesProvider::reveal(const LauncherResult& result) const {
  PanelManager::instance().requestActivationToken("launcher", [this, id = result.id, alive = std::weak_ptr<char>(m_alive)](const std::string& token) {
    if (!alive.expired()) {
      m_fileManager.showItem(id, token);
    }
  });
}

void FilesProvider::quickLook(const LauncherResult& result) const {
  if (m_bus == nullptr) {
    return;
  }
  if (!m_quickLook) {
    m_quickLook = std::make_unique<QuickLookClient>(*m_bus);
  }
  // The launcher is a layer surface with no exported handle: the preview opens unparented.
  m_quickLook->show(uri::fileUri(result.id), "", true);
}

void FilesProvider::copyPath(const LauncherResult& result) const {
  if (m_clipboard != nullptr) {
    (void)m_clipboard->copyText(result.id);
  }
}

std::vector<LauncherAction> FilesProvider::actions(const LauncherResult& result) const {
  if (result.id == kShowAllId) {
    return {};
  }
  constexpr std::size_t kMaxApps = 8;
  std::vector<LauncherAction> out{
      {.id = "open", .title = i18n::tr("launcher.pill.open"), .glyph = "file"},
      {.id = "reveal", .title = i18n::tr("launcher.actions.reveal"), .glyph = "folder-open"},
  };
  if (m_bus != nullptr) {
    out.push_back({.id = "quick-look", .title = i18n::tr("launcher.actions.quick-look"), .glyph = "eye",
                   .key = LauncherActionKey::QuickLook});
  }
  if (isFolder(result)) {
    out.push_back({.id = "look-inside", .title = i18n::tr("launcher.actions.look-inside"), .glyph = "folders"});
  }
  LauncherAction apps{.id = "open-with", .title = i18n::tr("desktop-icons.open-with"), .glyph = "apps"};
  if (const std::string type = contentTypeOf(result); !type.empty()) {
    for (const auto& app : default_apps::handlersFor(type)) {
      if (apps.children.size() == kMaxApps) {
        break;
      }
      apps.children.push_back({.id = "open-with:" + app.id, .title = app.name});
    }
  }
  if (!apps.children.empty()) {
    out.push_back(std::move(apps));
  }
  out.push_back({.id = "copy-path", .title = i18n::tr("launcher.files.copy-path"), .glyph = "copy",
                 .key = LauncherActionKey::Copy});
  if (m_hooks.phones && m_hooks.send && !isFolder(result)) {
    for (const auto& [device, name] : m_hooks.phones()) {
      out.push_back({.id = "send:" + device, .title = i18n::tr("launcher.actions.send-to", "name", name),
                     .glyph = "device-mobile"});
    }
  }
  out.push_back({.id = "terminal", .title = i18n::tr("launcher.actions.open-terminal"), .glyph = "terminal-2"});
  if (m_hooks.trash) {
    out.push_back({.id = "trash", .title = i18n::tr("desktop-icons.move-to-trash"), .glyph = "trash",
                   .key = LauncherActionKey::Delete, .danger = true});
  }
  return out;
}

LauncherActionOutcome FilesProvider::runAction(const LauncherResult& result, std::string_view actionId) {
  if (actionId == "reveal") {
    reveal(result);
    return LauncherActionOutcome::Close;
  }
  if (actionId == "quick-look") {
    quickLook(result);
    return LauncherActionOutcome::Stay;
  }
  if (actionId == "copy-path") {
    copyPath(result);
    return LauncherActionOutcome::Close;
  }
  if (actionId == "look-inside" && isFolder(result) && m_onQueryRequested) {
    const std::string path = displayPath(result.id);
    m_onQueryRequested(path.ends_with('/') ? path : path + "/");
    return LauncherActionOutcome::Stay;
  }
  if (actionId == "terminal") {
    // A folder opens itself, a file the folder it is in.
    const std::filesystem::path path(result.id);
    PanelManager::instance().requestActivationToken(
        "launcher", [dir = isFolder(result) ? path : path.parent_path()](const std::string& token) {
          if (!openTerminalIn(dir, token)) {
            kLog.warn("no terminal opened in {}", dir.string());
          }
        }
    );
    return LauncherActionOutcome::Close;
  }
  if (constexpr std::string_view kWith = "open-with:"; actionId.starts_with(kWith)) {
    PanelManager::instance().requestActivationToken(
        "launcher", [app = std::string(actionId.substr(kWith.size())), path = result.id](const std::string& token) {
          openWith(app, path, token);
        }
    );
    return LauncherActionOutcome::Close;
  }
  if (constexpr std::string_view kSend = "send:"; actionId.starts_with(kSend) && m_hooks.send) {
    m_hooks.send(std::string(actionId.substr(kSend.size())), result.id);
    return LauncherActionOutcome::Close;
  }
  if (actionId == "trash" && m_hooks.trash) {
    m_hooks.trash(result.id);
    return LauncherActionOutcome::Close;
  }
  return LauncherActionOutcome::Ignored;
}
