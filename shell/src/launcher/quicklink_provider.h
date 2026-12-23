#pragma once

#include "launcher/launcher_provider.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ClipboardService;
class CompositorPlatform;
class ConfigService;

// Web addresses typed in full, and quicklinks: a short name for an address ("docs"), or for a search on a site when the
// address holds {query} ("gh andromeda dock"). The user's are shell.launcher.quicklinks; a few common ones are built in.
class QuicklinkProvider : public LauncherProvider {
public:
  explicit QuicklinkProvider(ConfigService* config = nullptr, CompositorPlatform* platform = nullptr,
                             ClipboardService* clipboard = nullptr)
      : m_config(config), m_platform(platform), m_clipboard(clipboard) {}

  static constexpr std::string_view kId = "Quicklinks";
  static constexpr std::string_view kSaveAction = "quicklink"; // the panel asks for the name

  [[nodiscard]] std::string_view defaultPrefix() const override { return "link"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }
  [[nodiscard]] std::string_view id() const override { return kId; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "link"; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  // "gh" of "gh andromeda" and what follows it, when that name takes a value.
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> splitValue(std::string_view text) const;
  // The site a name searches ("github.com"), for the token in the field; empty when there is none.
  [[nodiscard]] std::string site(std::string_view name) const;

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::vector<LauncherResult> queryPrefixed(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  // The address a result opens; empty for a name that still waits for its value.
  [[nodiscard]] std::string url(const std::string& resultId) const;

  void setQueryRequestedCallback(std::function<void(std::string)> callback) override { m_setQuery = std::move(callback); }
  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  // Name and address, the user's first; their empty address turns off a built-in name.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> links() const;
  [[nodiscard]] std::string address(std::string_view name) const;

  ConfigService* m_config = nullptr;
  CompositorPlatform* m_platform = nullptr;
  ClipboardService* m_clipboard = nullptr;
  std::function<void(std::string)> m_setQuery;
};
