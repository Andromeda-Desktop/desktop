#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

struct DesktopAction;
struct DesktopEntry;
struct LauncherResult;

// Capabilities the launcher panel asks of a provider beyond LauncherProvider.
class LauncherAppRole {
public:
  virtual ~LauncherAppRole() = default;
  [[nodiscard]] static std::string actionResultId(std::string_view desktopEntryPath, std::string_view desktopActionId);
  // Launches on the launcher's output with its input surface for the activation token; `fastGraphics` picks the dGPU once.
  virtual void launchEntry(const DesktopEntry& entry, const DesktopAction* action, bool fastGraphics = false) = 0;
};

class LauncherFilesRole {
public:
  static constexpr std::string_view kShowAllId = "files:show-all";

  virtual ~LauncherFilesRole() = default;
  // Daemon kind filter word (pdf, image, ...); empty lists all kinds.
  virtual void setScopeKind(std::string kind) = 0;
};

class LauncherClipboardRole {
public:
  virtual ~LauncherClipboardRole() = default;
  [[nodiscard]] virtual std::string text(const LauncherResult& result) const = 0;
  // Runs `use` with the full text once the entry payload is read.
  virtual void withText(const LauncherResult& result, std::function<void(const std::string&)> use) = 0;
  // Queues the image data URI next; results refresh when it lands.
  virtual void requestThumbnail(const LauncherResult& result) = 0;
  [[nodiscard]] virtual std::size_t byteSize(const LauncherResult& result) const = 0;
  // The path of a one-file copy; empty for any other entry.
  [[nodiscard]] virtual std::string onlyFile(const LauncherResult& result) const = 0;
};

class LauncherQuicklinkRole {
public:
  static constexpr std::string_view kId = "Quicklinks";
  static constexpr std::string_view kSaveAction = "quicklink";

  virtual ~LauncherQuicklinkRole() = default;
  // Splits "gh andromeda" into ("gh", "andromeda") when that name takes a query value.
  [[nodiscard]] virtual std::optional<std::pair<std::string, std::string>> splitValue(std::string_view text) const = 0;
  [[nodiscard]] virtual std::string site(std::string_view name) const = 0;
  // Empty when the quicklink still waits for its value.
  [[nodiscard]] virtual std::string url(const std::string& resultId) const = 0;
};

class LauncherSnippetRole {
public:
  static constexpr std::string_view kId = "Snippets";
  static constexpr std::string_view kSaveAction = "snippet";

  virtual ~LauncherSnippetRole() = default;
  // Existing snippet name that `name` would replace; empty for a new snippet.
  [[nodiscard]] virtual std::string taken(std::string_view name) const = 0;
  // Saves a user-only snippet file, replacing any with that name; false when name or text is invalid.
  virtual bool save(std::string_view name, std::string_view text) = 0;
};
