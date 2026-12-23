#pragma once

#include <memory>

class Box;
class Flex;
class Label;
class Renderer;
struct ColorSpec;
struct WindowSwitcherEntry;

// A window's title over its app name, on a plate.
class WindowSwitcherCaption {
public:
  [[nodiscard]] std::unique_ptr<Box> build(float contentScale);
  void setEntry(const WindowSwitcherEntry& entry);
  void setFill(const ColorSpec& fill);
  void setVisible(bool visible);
  void place(Renderer& renderer, float x, float y, float width, float height);
  // The built plate; null before build().
  [[nodiscard]] Box* plate() const noexcept { return m_plate; }

private:
  float m_contentScale = 1.0F;
  Box* m_plate = nullptr;
  Flex* m_lines = nullptr;
  Label* m_title = nullptr;
  Label* m_subtitle = nullptr;
};
