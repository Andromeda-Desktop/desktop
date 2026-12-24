#pragma once

#include "shell/bar/widget.h"

#include <array>

class Flex;
class Glyph;
class Label;
class ShellWaylandConnection;

// The modifiers Sticky Keys holds. A latched one (for the next key) shows its name; a locked one adds a lock. The bar
// mounts it only while a modifier sticks.
class StickyKeysWidget : public Widget {
public:
  explicit StickyKeysWidget(const ShellWaylandConnection& wayland) : m_wayland(wayland) {}

  void create() override;
  [[nodiscard]] bool isBarClickThrough() const noexcept override { return true; }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }

private:
  static constexpr std::size_t kModifiers = 5;

  struct Item {
    Flex* box = nullptr;
    Label* name = nullptr;
    Glyph* lock = nullptr;
  };

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;

  const ShellWaylandConnection& m_wayland;
  Flex* m_row = nullptr;
  std::array<Item, kModifiers> m_items{};
};
