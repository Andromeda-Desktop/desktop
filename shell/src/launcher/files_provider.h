#pragma once

#include "core/latest_request.h"
#include "core/poll_source.h"
#include "core/timer_manager.h"
#include "dbus/file_manager1.h"
#include "launcher/launcher_provider.h"
#include "system/index_client.h"

#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class ClipboardService;
class QuickLookClient;
class SessionBus;

// Files from the andromeda-index daemon ($XDG_RUNTIME_DIR/andromeda-index.sock). Queries go out on one socket that
// the main loop polls; answers arrive in request order, and only the answer to the newest query is shown.
class FilesProvider final : public LauncherProvider, public PollSource {
public:
  static constexpr std::size_t kMinQuery = 3;
  static constexpr int kLimit = 8;
  // The Files scope ("Show all files"): more rows, newest first.
  static constexpr int kScopedLimit = 50;
  using RecentEntry = std::pair<std::int64_t, std::string>;
  static std::shared_ptr<const std::vector<RecentEntry>> recentEntries();
  // Id of the "Show all files" row after the section's files.
  static constexpr std::string_view kShowAllId = "files:show-all";

  FilesProvider(ClipboardService* clipboard, SessionBus* bus);
  ~FilesProvider() override;
  FilesProvider(const FilesProvider&) = delete;
  FilesProvider& operator=(const FilesProvider&) = delete;

  [[nodiscard]] std::string_view defaultPrefix() const override { return "file"; }
  [[nodiscard]] std::string_view id() const override { return "Files"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "folder"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  // Files the user opens, reveals or copies rise in the section by frecency.
  [[nodiscard]] bool trackUsage() const override { return true; }
  [[nodiscard]] bool isLoading() const override { return m_loading; }
  [[nodiscard]] std::optional<std::string> answeredQuery() const override { return m_answered; }
  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }

  void reset() override;
  // The daemon drops what a search needs a while after the last one: loading it again starts before the text is long
  // enough to search for. Once in a launcher session.
  void prepare() const override;
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  // The Files scope: the launcher routes every query here while its scope token shows.
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  // "~/Doc" lists that folder (launcher/typed_path.h).
  [[nodiscard]] bool answersPlace(std::string_view text) const override;
  // The line of a file that has the typed words, for a file found by its text.
  [[nodiscard]] std::string previewText(const LauncherResult& result) const override;
  void setQueryRequestedCallback(std::function<void(std::string)> callback) override {
    m_onQueryRequested = std::move(callback);
  }
  // Kind filter of the Files scope: a daemon kind word (pdf, image, ...) or empty for all. With a kind, an empty
  // query lists the newest files of that kind.
  void setScopeKind(std::string kind) { m_scopeKind = std::move(kind); }
  // What the shell does for a file outside this provider. An unset one hides its actions.
  struct Hooks {
    std::function<void(const std::filesystem::path&)> trash;
    // Connected phones that take files, as (device id, name).
    std::function<std::vector<std::pair<std::string, std::string>>()> phones;
    std::function<void(const std::string& deviceId, const std::filesystem::path&)> send;
  };
  void setHooks(Hooks hooks) { m_hooks = std::move(hooks); }
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

  // Opens the folder of a result with the file selected.
  void reveal(const LauncherResult& result) const;
  void copyPath(const LauncherResult& result) const;
  // Toggles Quick Look for a result; no-op without a session bus.
  void quickLook(const LauncherResult& result) const;

  [[nodiscard]] int pollTimeoutMs() const override { return -1; }
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  // Reads recently-used.xbel and checks each path on a worker; the answer applies while its request is current.
  void loadRecentFiles() const;
  // Lists a typed path's folder on a worker; answers like the index does.
  void loadTypedPath(const std::string& text) const;
  void askPassage() const;
  void onPassage(std::string text) const;
  // Sets the freedesktop thumbnail on file rows that have one; unknown paths are looked up on the blocking pool and
  // the rows change when the answer arrives.
  void withThumbnails(std::vector<LauncherResult>& results) const;
  void disconnect() const;
  // A request is the asked text plus its scope: nullopt = the general search, else the Files scope's kind word.
  using Request = std::pair<std::string, std::optional<std::string>>;

  [[nodiscard]] std::vector<LauncherResult> request(std::string_view text, bool scoped) const;
  void onAnswer(const Request& request, const std::vector<std::string>& rows) const;
  void send(const Request& request, int limit, const std::string& kind) const;

  ClipboardService* m_clipboard = nullptr;
  SessionBus* m_bus = nullptr;
  mutable std::unique_ptr<QuickLookClient> m_quickLook;
  std::function<void()> m_onResultsChanged;
  std::function<void(std::string)> m_onQueryRequested;
  mutable IndexClient m_client;
  mutable std::deque<std::optional<Request>> m_pending; // queries sent, oldest first; nullopt = prepare()
  mutable bool m_indexLoaded = false; // prepare() ran in this session
  mutable std::optional<std::chrono::steady_clock::time_point> m_queriedAt;
  mutable std::optional<Request> m_requested;
  mutable std::optional<std::string> m_answered;
  mutable std::optional<std::string> m_answeredScope;
  std::string m_scopeKind;
  Hooks m_hooks;
  // The rows found by their text, and the lines read for them (path and query -> line, empty for none). One is read
  // at a time, on a connection of its own, for the row that is selected then.
  using PassageKey = std::pair<std::string, std::string>;
  mutable IndexClient m_passageClient;
  mutable std::unordered_set<std::string> m_textMatches;
  mutable std::map<PassageKey, std::string> m_passages;
  mutable std::optional<PassageKey> m_passageWanted;
  mutable std::optional<PassageKey> m_passageAsked;
  mutable std::vector<LauncherResult> m_results;
  // The recent files or the typed path's folder being read.
  mutable LatestRequest m_recentRequest;
  mutable bool m_loading = false;
  mutable Timer m_debounce;
  mutable FileManager1 m_fileManager;
  static constexpr int kThumbnailPx = 128;
  // path -> its thumbnail, empty when it has none; nullopt while the lookup runs. Cleared on reset.
  mutable std::unordered_map<std::string, std::optional<std::string>> m_thumbnails;
  std::shared_ptr<char> m_alive = std::make_shared<char>();
};
