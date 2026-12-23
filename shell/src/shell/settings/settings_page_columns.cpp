#include "shell/settings/settings_page_columns.h"

#include "render/core/renderer.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace settings {
  namespace {

    // A kept split may leave the taller column this much taller than the most even split does.
    constexpr float kKeepSplitSlack = 1.35F;

    struct Block {
      std::vector<Node*> nodes;
      std::vector<float> heights;
      float height = 0.0F;
      bool spans = false;
    };

    bool isCard(const Node* node) {
      const auto* flex = dynamic_cast<const Flex*>(node);
      return flex != nullptr && flex->direction() == FlexDirection::Vertical;
    }

  } // namespace

  std::size_t splitIntoColumns(std::span<const float> heights, float gap, std::optional<std::size_t> previous) {
    if (heights.size() < 2) {
      return heights.size();
    }
    const float total = std::accumulate(heights.begin(), heights.end(), 0.0F) + gap * static_cast<float>(heights.size());
    const auto taller = [&](std::size_t split) {
      const float left = std::accumulate(heights.begin(), heights.begin() + static_cast<std::ptrdiff_t>(split), 0.0F)
          + gap * static_cast<float>(split);
      return std::max(left, total - left);
    };
    std::size_t best = 1;
    for (std::size_t split = 2; split < heights.size(); ++split) {
      if (taller(split) <= taller(best)) {
        best = split;
      }
    }
    if (previous.has_value() && *previous > 0 && *previous < heights.size()
        && taller(*previous) <= taller(best) * kKeepSplitSlack) {
      return *previous;
    }
    return best;
  }

  void PageColumns::setColumns(bool two, float columnGap, float singleWidth) {
    if (m_two == two && m_columnGap == columnGap && m_singleWidth == singleWidth) {
      return;
    }
    m_two = two;
    m_columnGap = columnGap;
    m_singleWidth = singleWidth;
    markLayoutDirty();
  }

  void PageColumns::beginPage(std::string page) {
    if (m_state->page != page) {
      m_state->page = std::move(page);
      m_state->splits.clear();
    }
  }

  void PageColumns::spanLast() {
    if (!children().empty()) {
      m_spanning.insert(children().back().get());
      markLayoutDirty();
    }
  }

  std::unique_ptr<Node> PageColumns::removeChild(Node* child) {
    m_spanning.erase(child);
    return Flex::removeChild(child);
  }

  void PageColumns::doLayout(Renderer& renderer) {
    if (!m_two ||width() <= 0.0F) {
      Flex::doLayout(renderer);
      return;
    }
    setSizeFromLayout(width(), place(renderer, width(), true));
  }

  LayoutSize PageColumns::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
    if (!m_two || !constraints.hasMaxWidth) {
      return Flex::doMeasure(renderer, constraints);
    }
    return constraints.constrain(
        LayoutSize{.width = constraints.maxWidth, .height = place(renderer, constraints.maxWidth, false)}
    );
  }

  void PageColumns::doArrange(Renderer& renderer, const LayoutRect& rect) {
    if (!m_two) {
      Flex::doArrange(renderer, rect);
      return;
    }
    setPosition(rect.x, rect.y);
    setSizeFromLayout(rect.width, rect.height);
    place(renderer, rect.width, true);
  }

  float PageColumns::place(Renderer& renderer, float width, bool arrangeChildren) {
    std::vector<Block> blocks;
    bool cardSeen = false;
    for (const auto& child : children()) {
      if (!child->visible() || !child->participatesInLayout()) {
        continue;
      }
      const bool spans = m_spanning.contains(child.get());
      const bool card = spans || isCard(child.get());
      if (card || !cardSeen) {
        blocks.push_back({.nodes = {}, .heights = {}, .spans = spans || !card});
      }
      cardSeen = cardSeen || card;
      blocks.back().nodes.push_back(child.get());
    }

    // Runs of cards between the blocks that span: only a run of two or more fills both columns.
    std::vector<std::pair<std::size_t, std::size_t>> runs;
    bool paired = false;
    for (std::size_t i = 0; i < blocks.size();) {
      std::size_t end = i + 1;
      while (!blocks[i].spans && end < blocks.size() && !blocks[end].spans) {
        ++end;
      }
      paired = paired || (!blocks[i].spans && end - i > 1);
      runs.emplace_back(i, end);
      i = end;
    }
    const float page = paired ? width : std::min(width, m_singleWidth);
    const float pageX = std::round((width - page) * 0.5F);
    const float column = paired ? std::floor((page - m_columnGap) * 0.5F) : page;

    const auto measureBlock = [&](Block& block, float blockWidth) {
      LayoutConstraints constraints;
      constraints.setExactWidth(blockWidth);
      block.heights.clear();
      block.height = gap() * static_cast<float>(block.nodes.size() - 1);
      for (Node* node : block.nodes) {
        block.heights.push_back(node->measure(renderer, constraints).height);
        block.height += block.heights.back();
      }
    };
    const auto arrangeBlock = [&](const Block& block, float x, float y, float blockWidth) {
      if (!arrangeChildren) {
        return;
      }
      const float left = mirrorInRtl() && Style::rtl() ? width - x - blockWidth : x;
      for (std::size_t i = 0; i < block.nodes.size(); ++i) {
        block.nodes[i]->arrange(renderer, LayoutRect{.x = left, .y = y, .width = blockWidth, .height = block.heights[i]});
        y += block.heights[i] + gap();
      }
    };

    float y = 0.0F;
    std::size_t splitIndex = 0;
    std::vector<PageColumnsState::Split> splits;
    for (const auto& [begin, end] : runs) {
      if (y > 0.0F) {
        y += gap();
      }
      if (blocks[begin].spans || end - begin == 1) {
        Block& block = blocks[begin];
        const float blockWidth = block.spans ? page : column;
        measureBlock(block, blockWidth);
        arrangeBlock(block, pageX, y, blockWidth);
        y += block.height;
        continue;
      }
      std::vector<float> heights;
      for (std::size_t i = begin; i < end; ++i) {
        measureBlock(blocks[i], column);
        heights.push_back(blocks[i].height);
      }
      const std::optional<std::size_t> previous =
          splitIndex < m_state->splits.size() && m_state->splits[splitIndex].cards == heights.size()
          ? std::optional(m_state->splits[splitIndex].first)
          : std::nullopt;
      const std::size_t split = splitIntoColumns(heights, gap(), previous);
      splits.push_back({.cards = heights.size(), .first = split});
      ++splitIndex;
      float columnY[2] = {y, y};
      for (std::size_t i = begin; i < end; ++i) {
        const std::size_t side = i - begin < split ? 0 : 1;
        arrangeBlock(blocks[i], pageX + static_cast<float>(side) * (column + m_columnGap), columnY[side], column);
        columnY[side] += blocks[i].height + gap();
      }
      y = std::max(columnY[0], columnY[1]) - gap();
    }
    if (arrangeChildren) {
      m_state->splits = std::move(splits);
    }
    return y;
  }

  void spanPageColumns(Flex& content) {
    if (auto* columns = dynamic_cast<PageColumns*>(&content)) {
      columns->spanLast();
    }
  }

} // namespace settings
