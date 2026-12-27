#pragma once

#include "launcher/launcher_provider.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ClipboardService;
class ConfigService;

class EmojiProvider : public LauncherProvider {
public:
  EmojiProvider(ClipboardService* clipboard, const ConfigService* config) : m_clipboard(clipboard), m_config(config) {}

  [[nodiscard]] std::string_view defaultPrefix() const override { return "emo"; }
  [[nodiscard]] std::string_view id() const override { return "Emoji"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "mood-smile-beam"; }
  [[nodiscard]] bool supportsGrid() const override { return true; }
  [[nodiscard]] bool supportsAutoPaste() const override { return true; }
  [[nodiscard]] bool trackUsage() const override { return true; }

  void setResultsChangedCallback(std::function<void()> callback) override { m_onResultsChanged = std::move(callback); }
  [[nodiscard]] bool isLoading() const override { return m_load != nullptr; }
  void reset() override;
  // For a launcher that opens on emoji: the first grid of a session draws its glyphs for about 100 ms, so its list is
  // read here, before the launcher's first frame. Read on the worker, the grid would stop the opening halfway.
  void loadBeforeFirstResults() override;

  [[nodiscard]] std::vector<LauncherCategory> categories() const override;
  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;

  bool activate(const LauncherResult& result) override;
  [[nodiscard]] std::vector<LauncherAction> actions(const LauncherResult& result) const override;
  LauncherActionOutcome runAction(const LauncherResult& result, std::string_view actionId) override;

private:
  struct EmojiEntry {
    std::string emoji;
    std::string name;
    std::string nameLower;
    std::vector<std::string> keywords;
    std::string category;
    std::vector<std::string> tones;
    // 0 for emoji entries: only unicode.json entries match a codepoint query.
    std::uint32_t codepoint = 0;
    // "U+2014" for unicode.json entries; empty for emoji.
    std::string codepointLabel;
  };

  struct EmojiList {
    std::vector<EmojiEntry> entries;
    std::vector<std::string> categoryIds;
  };

  void load() const;
  [[nodiscard]] static std::function<EmojiList()> listReader();
  static void loadEntries(EmojiList& list, const std::filesystem::path& path, bool unicode);

  // Category labels resolved once per query: i18n lookups per entry dominated the full-grid listing.
  using CategoryLabels = std::vector<std::pair<std::string, std::string>>;
  [[nodiscard]] CategoryLabels categoryLabels() const;
  [[nodiscard]] LauncherResult resultFor(const EmojiEntry& entry, double score, const CategoryLabels& labels) const;

  // Read on the SharedWorker at the first query after the launcher opens, and kept until it closes.
  mutable std::optional<EmojiList> m_list;
  // Lives while a load runs; reset() drops it, and the load's answer with it.
  mutable std::shared_ptr<bool> m_load;
  mutable bool m_loadedOnce = false;
  std::function<void()> m_onResultsChanged;
  ClipboardService* m_clipboard = nullptr;
  const ConfigService* m_config = nullptr;
};
