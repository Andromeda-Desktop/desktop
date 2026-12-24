#pragma once

#include "shell/bar/widget.h"

#include <cstddef>
#include <string>

class Box;
class Glyph;
class InputArea;
class Label;
namespace shelf {
  class Store;
}

// The Files Shelf in the bar: how many files it holds, a click opens it, and files dropped on it are held (the bar's
// surface takes the drop, Bar::attachShelfDrop).
class ShelfWidget : public Widget {
public:
  struct Options {
    std::string glyph = "stack-2";
  };

  ShelfWidget(const shelf::Store* store, Options options);

  void create() override;

  // Files are held over the symbol: it takes the accent, so the drop has a place to aim at.
  void setDropHover(bool hover);

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  [[nodiscard]] ColorSpec glyphColor() const;
  void syncCount(Renderer& renderer);

  const shelf::Store* m_store = nullptr;
  std::string m_glyphName;
  InputArea* m_area = nullptr;
  Glyph* m_glyph = nullptr;
  Box* m_badge = nullptr;
  Label* m_count = nullptr;
  std::size_t m_held = 0;
  bool m_dropHover = false;
};
