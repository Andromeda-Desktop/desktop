#include "scene/tab_label_cache.h"

#include "scene/color.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

namespace andromeda {

  TabLabelCache::TabLabelCache(size_t capacity) : m_capacity(std::max<size_t>(1, capacity)) {}

  TabLabelCache::~TabLabelCache() {
    for (Entry& entry : m_entries) {
      wlr_buffer_drop(entry.label.buffer);
    }
  }

  const TabLabel* TabLabelCache::label(const TabLabelRequest& request) {
    if (request.text.empty() || request.maxWidth <= 0) {
      return nullptr;
    }
    const std::string markup =
        std::format("<span foreground='{}'>{}</span>", rgbaHex(request.color), escapeMarkup(request.text));
    std::string key = std::format(
        "{}\x1f{}\x1f{}\x1f{}\x1f{}", markup, request.font, request.maxWidth, request.scale, request.fontScale
    );
    if (const auto found = m_index.find(key); found != m_index.end()) {
      m_entries.splice(m_entries.begin(), m_entries, found->second);
      return &found->second->label;
    }

    const TextBufferResult rendered = renderTextBuffer({
        .markup = markup,
        .font = std::string(request.font),
        .maxWidth = request.maxWidth,
        .padding = 0,
        .scale = request.scale,
        .fontScale = request.fontScale,
        .ellipsize = true,
    });
    if (rendered.buffer == nullptr) {
      return nullptr;
    }
    m_entries.push_front({
        .key = key,
        .label = {.buffer = rendered.buffer, .width = rendered.logicalWidth, .height = rendered.logicalHeight},
    });
    m_index.emplace(std::move(key), m_entries.begin());
    trim();
    return &m_entries.front().label;
  }

  void TabLabelCache::trim() {
    const auto bytes = [](const Entry& entry) {
      return static_cast<size_t>(entry.label.buffer->width) * static_cast<size_t>(entry.label.buffer->height) * 4;
    };
    size_t unusedBytes = 0;
    for (auto it = std::next(m_entries.begin()); it != m_entries.end(); ++it) {
      if (it->label.buffer->n_locks == 0) {
        unusedBytes += bytes(*it);
      }
    }
    for (auto it = m_entries.end();
         it != std::next(m_entries.begin()) && (unusedBytes > kUnusedBudgetBytes || m_entries.size() > m_capacity);) {
      --it;
      if (it->label.buffer->n_locks != 0) {
        continue;
      }
      unusedBytes -= bytes(*it);
      wlr_buffer_drop(it->label.buffer);
      m_index.erase(it->key);
      it = m_entries.erase(it);
    }
  }

  std::shared_ptr<TabLabelCache> TabLabelCache::shared() {
    static std::weak_ptr<TabLabelCache> instance;
    std::shared_ptr<TabLabelCache> cache = instance.lock();
    if (cache == nullptr) {
      cache = std::make_shared<TabLabelCache>();
      instance = cache;
    }
    return cache;
  }

  bool InkLabel::show(
      wlr_scene_tree* parent, TabLabelCache& labels, TabLabelRequest request, const std::array<float, 4>& off,
      const std::array<float, 4>& on, float level
  ) {
    const bool crossing = crosses(level) && off != on;
    m_onAlpha = on[3];
    m_width = m_height = 0;
    for (size_t side = 0; side < m_nodes.size(); ++side) {
      wlr_scene_buffer*& node = m_nodes[side];
      const bool wanted = crossing || (off == on ? side == 1 : side == (level >= 1.0F ? 1U : 0U));
      request.color = side == 1 ? on : off;
      const TabLabel* label = wanted ? labels.label(request) : nullptr;
      if (label == nullptr) {
        if (node != nullptr) {
          wlr_scene_node_destroy(&node->node);
          node = nullptr;
        }
        m_images[side].reset();
        continue;
      }
      if (node == nullptr) {
        node = wlr_scene_buffer_create(parent, nullptr);
        if (node == nullptr) {
          continue;
        }
        // Clicks belong to the chrome under the text.
        node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
        if (side == 0 && m_nodes[1] != nullptr) {
          wlr_scene_node_place_below(&node->node, &m_nodes[1]->node);
        }
      }
      m_images[side].show(node, label->buffer);
      m_width = label->width;
      m_height = label->height;
    }
    return m_width > 0;
  }

  void InkLabel::drop() {
    for (size_t side = 0; side < m_nodes.size(); ++side) {
      wlr_scene_buffer*& node = m_nodes[side];
      if (node != nullptr) {
        wlr_scene_node_destroy(&node->node);
        node = nullptr;
      }
      m_images[side].reset();
    }
    m_width = m_height = 0;
  }

  void InkLabel::place(int x, int y, int width, int height) {
    for (wlr_scene_buffer* node : m_nodes) {
      if (node != nullptr) {
        wlr_scene_buffer_set_dest_size(node, std::max(1, width), std::max(1, height));
        wlr_scene_node_set_position(&node->node, x, y);
      }
    }
  }

  void InkLabel::setLevel(float level, float alpha) {
    auto& [off, on] = m_nodes;
    if (off == nullptr || on == nullptr) {
      for (wlr_scene_buffer* node : m_nodes) {
        if (node != nullptr) {
          wlr_scene_buffer_set_opacity(node, alpha);
        }
      }
      return;
    }
    // `on` over `off` with these weights is exactly the mix of the two inks by `level`.
    const float rest = 1.0F - level * m_onAlpha;
    wlr_scene_buffer_set_opacity(on, alpha * level);
    wlr_scene_buffer_set_opacity(off, rest > 0.0F ? alpha * std::min(1.0F, (1.0F - level) / rest) : 0.0F);
  }

} // namespace andromeda
