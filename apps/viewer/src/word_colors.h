#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

class Node;

// The panel that a color of the words in a Word file is taken from.
namespace viewer {

  struct ColorChoice {
    std::string title;
    std::string none; // what takes the color away
    std::span<const std::uint32_t> colors;
    std::size_t across = 8;
    std::optional<std::uint32_t> now;
    bool known = true; // whether `now` says how the words look
    std::function<void(std::optional<std::uint32_t>)> pick;
    std::function<void()> more; // empty: these are all there are
  };
  // One choice, or two that lie under each other.
  struct PanelSize {
    float width = 0.0F;
    float height = 0.0F;
  };
  [[nodiscard]] PanelSize colorPanelSize(std::span<const ColorChoice> choices);
  [[nodiscard]] std::unique_ptr<Node> colorPanel(std::span<const ColorChoice> choices, float scale);

  // Any color at all, by eye or by its number.
  [[nodiscard]] PanelSize anyColorSize();
  [[nodiscard]] std::unique_ptr<Node> anyColor(std::uint32_t from, float scale, std::function<void(std::uint32_t)> pick);

} // namespace viewer
