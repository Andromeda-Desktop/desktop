#pragma once

#include "core/timer_manager.h"
#include "launcher/launcher_provider.h"

#include <filesystem>
#include <memory>
#include <unordered_set>

class ClipboardService;
class HttpClient;

// Stickers from the Fluent 3D emoji pack (MIT). The index and images download on demand
// into $XDG_CACHE_HOME/andromeda/stickers.
class StickerProvider : public LauncherProvider {
public:
  StickerProvider(HttpClient* http, ClipboardService* clipboard);
  ~StickerProvider() override { *m_alive = false; }
  StickerProvider(const StickerProvider&) = delete;
  StickerProvider& operator=(const StickerProvider&) = delete;

  [[nodiscard]] std::string_view defaultPrefix() const override { return "sticker"; }
  [[nodiscard]] std::string_view id() const override { return "Stickers"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "sticker"; }
  [[nodiscard]] bool supportsAutoPaste() const override { return true; }

  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }

  void initialize() override;
  void reset() override { m_refresh.stop(); }
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  bool activate(const LauncherResult& result) override;

private:
  struct Sticker {
    std::string name; // the repository folder, e.g. "Grinning face"
    std::string path; // repository path of the 3D PNG
  };

  void loadIndex() const;
  void scheduleRefresh() const;

  HttpClient* m_http = nullptr;
  ClipboardService* m_clipboard = nullptr;
  std::filesystem::path m_cacheDir;
  std::function<void()> m_onResultsChanged;
  // False once the provider is destroyed, so pending HTTP callbacks can bail out.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  mutable Timer m_refresh;
  mutable bool m_indexRequested = false;
  mutable std::vector<Sticker> m_stickers;
  mutable std::unordered_set<std::string> m_downloads;
  mutable std::unordered_set<std::string> m_local; // files known on disk: no stat per keystroke
};
