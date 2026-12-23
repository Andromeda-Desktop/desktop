#pragma once

#include "scene/text_buffer.h"

#include <array>
#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

struct wlr_buffer;
struct wlr_scene_buffer;
struct wlr_scene_tree;

namespace andromeda {

  // What a tab title renders from.
  struct TabLabelRequest {
    std::string_view text;
    std::array<float, 4> color{};
    std::string_view font;
    // Logical width the title is cut to with an ellipsis.
    int maxWidth = 0;
    // The output's scale, and the factor on the font's own size (TextBufferParams).
    double scale = 1.0;
    double fontScale = 1.0;
  };

  struct TabLabel {
    wlr_buffer* buffer = nullptr;
    int width = 0;
    int height = 0;
  };

  // Rendered tab titles, kept by what they render from and dropped least recently used first. Every tab bar shares
  // one, so a title renders once however many bars show it and however often focus moves the bar between windows.
  // Labels a scene buffer still shows stay; the ones nothing shows are kept only up to kUnusedBudgetBytes, because
  // titles that change often (browsers, terminals) and widths that animate otherwise fill it with stale bitmaps.
  class TabLabelCache {
  public:
    explicit TabLabelCache(size_t capacity = kDefaultCapacity);
    ~TabLabelCache();
    TabLabelCache(const TabLabelCache&) = delete;
    TabLabelCache& operator=(const TabLabelCache&) = delete;

    // The label for `request`, rendering it on a miss; null when there is nothing to draw. The buffer stays valid until
    // the cache drops it, so a scene buffer showing it takes its own lock.
    [[nodiscard]] const TabLabel* label(const TabLabelRequest& request);
    [[nodiscard]] size_t size() const { return m_entries.size(); }

    // The cache every live tab bar shares. It lives as long as one of them holds it.
    [[nodiscard]] static std::shared_ptr<TabLabelCache> shared();

    static constexpr size_t kDefaultCapacity = 256;
    static constexpr size_t kUnusedBudgetBytes = 2 * 1024 * 1024;

  private:
    struct Entry {
      std::string key;
      TabLabel label;
    };

    size_t m_capacity;
    // Most recently used first.
    std::list<Entry> m_entries;
    std::unordered_map<std::string, std::list<Entry>::iterator> m_index;

    // Drops least recently used labels nothing shows until those fit the budget and the count fits the capacity.
    // The most recent entry stays, since its caller has not locked it yet.
    void trim();
  };

  // One text in two inks, crossing by a level: 0 shows `off`, 1 shows `on`. The scene owns the nodes; a holder that
  // outlives its text calls drop().
  class InkLabel {
  public:
    // Shows `request` (its colour is ignored) under `parent`, a new node on top. False, and nothing shown, without text.
    bool show(
        wlr_scene_tree* parent, TabLabelCache& labels, TabLabelRequest request, const std::array<float, 4>& off,
        const std::array<float, 4>& on, float level
    );
    void drop();
    [[nodiscard]] int width() const { return m_width; }
    [[nodiscard]] int height() const { return m_height; }
    // `width` and `height` are the drawn size, which a scaled preview makes smaller than the text's own.
    void place(int x, int y, int width, int height);
    // Between show() calls only the level may move, and not onto or off 0 and 1 (crosses()).
    void setLevel(float level, float alpha);
    [[nodiscard]] static bool crosses(float level) { return level > 0.0F && level < 1.0F; }
    [[nodiscard]] const std::array<wlr_scene_buffer*, 2>& nodes() const { return m_nodes; }

  private:
    std::array<wlr_scene_buffer*, 2> m_nodes{}; // off, on
    std::array<ShownImage, 2> m_images;
    float m_onAlpha = 1.0F;
    int m_width = 0;
    int m_height = 0;
  };

} // namespace andromeda
