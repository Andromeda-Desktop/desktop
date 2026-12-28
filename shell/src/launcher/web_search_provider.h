#pragma once

#include "launcher/launcher_provider.h"

class ClipboardService;
class CompositorPlatform;

// "Search the web for '…'": the launcher's row when nothing else matches (docs/search.md §1).
class WebSearchProvider : public LauncherProvider {
public:
  // `activationToken` is asked only with a platform.
  explicit WebSearchProvider(ActivationTokenRequest activationToken, CompositorPlatform* platform = nullptr,
                             ClipboardService* clipboard = nullptr)
      : m_activationToken(std::move(activationToken)), m_platform(platform), m_clipboard(clipboard) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "web"; }
  [[nodiscard]] std::string_view id() const override { return "Web"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "world"; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;

  bool activate(const LauncherResult& result) override;
  // Searches for `query` in the browser. `activationToken` brings it to the front; empty: the shell asks for one.
  bool search(const std::string& query, const std::string& activationToken);
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  ActivationTokenRequest m_activationToken;
  CompositorPlatform* m_platform = nullptr;
  ClipboardService* m_clipboard = nullptr;
};
