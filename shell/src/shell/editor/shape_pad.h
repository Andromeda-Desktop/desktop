#pragma once

#include "render/scene/input_area.h"

#include <functional>

class Box;
class Label;
class Renderer;

namespace editor {

  // Two axes of a font on one pad: heavy at the top and light at the bottom, narrow at the left and wide at the right.
  class ShapePad final : public InputArea {
  public:
    ShapePad();

    // 0 to 1 each. An axis the font has not got stays in its middle.
    void setValue(float x, float y);
    void setAxes(bool x, bool y);
    void setNames(const std::string& top, const std::string& bottom);
    void setOnChange(std::function<void(float x, float y)> change) { m_change = std::move(change); }
    void setOnSettled(std::function<void()> settled) { m_settled = std::move(settled); }
    void arrange(Renderer& renderer, float width, float height, float scale);
    [[nodiscard]] bool held() const noexcept { return m_held; }

  private:
    void follow(float localX, float localY);
    void step(float dx, float dy);
    void placeKnob();

    static constexpr int kColumns = 8;
    static constexpr int kRows = 6;

    std::function<void(float, float)> m_change;
    std::function<void()> m_settled;
    Box* m_ground = nullptr;
    std::array<Box*, static_cast<std::size_t>(kColumns) * kRows> m_dots{};
    Label* m_top = nullptr;
    Label* m_bottom = nullptr;
    Box* m_across = nullptr;
    Box* m_down = nullptr;
    Box* m_knob = nullptr;
    float m_x = 0.5F;
    float m_y = 0.5F;
    bool m_hasX = true;
    bool m_hasY = true;
    bool m_held = false;
    float m_scale = 1.0F;
  };

} // namespace editor
